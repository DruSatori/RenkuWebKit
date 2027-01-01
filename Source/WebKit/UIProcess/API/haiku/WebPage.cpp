/*
 * Copyright (C) 2010 Ryan Leavengood <leavengood@gmail.com>
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
 * Copyright (C) 2026 Dru Satori @ Druware Software Designs
 *
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE COMPUTER, INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE COMPUTER, INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "public/WebPage.h"

#include "APIContentRuleList.h"
#include "APIContentRuleListStore.h"
#include "APIContentWorld.h"
#include "APIData.h"
#include "APIProcessPoolConfiguration.h"
#include "APIUserScript.h"
#include "APIUserStyleSheet.h"
#include "CacheModel.h"
#include "DownloadClientHaiku.h"
#include "EditorState.h"
#include "InjectUserScriptImmediately.h"
#include "PageLoadState.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "WebUserContentControllerProxy.h"
#include "WebView.h"
#include "WebViewConstants.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataStoreConfiguration.h"
#include <WebCore/UserScript.h>
#include <WebCore/UserStyleSheet.h>
#include <WebCore/UserStyleSheetTypes.h>
#include <wtf/FileSystem.h>
#include <wtf/HashSet.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RefPtr.h>
#include <wtf/RunLoop.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/URL.h>
#include <wtf/Vector.h>
#include <wtf/WallTime.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringHash.h>
#include <wtf/threads/BinarySemaphore.h>

#include <Message.h>
#include <Looper.h>
#include <OS.h>
#include <signal.h>

#include <algorithm>
#include <array>
#include <stdio.h>

using namespace WebKit;

BWebPage::BWebPage(BWebView* webView)
    : fWebView(webView)
{
}

BWebPage::~BWebPage()
{
}

WebProcessPool& BWebPage::sharedProcessPool()
{
    // One pool shared by every BWebView so tabs use a common WebProcess
    // backing instead of one pool per view.
    static WebProcessPool& sPool = []() -> WebProcessPool& {
        Ref<API::ProcessPoolConfiguration> configuration = API::ProcessPoolConfiguration::create();
        return WebProcessPool::create(configuration.get()).leakRef();
    }();
    return sPool;
}

WebPreferences& BWebPage::sharedPreferences()
{
    // One instance for every view, so BWebSettings::Apply() reaches all of
    // them (WebPreferences pushes changes to each page using it).
    static WebPreferences& sPreferences = [] () -> WebPreferences& {
        Ref<WebPreferences> prefs = WebPreferences::create(String(), "WebKit2."_s, "WebKit2."_s);
        prefs->setDeveloperExtrasEnabled(true);
        prefs->setAcceleratedCompositingEnabled(false);
        // Composited overflow scrolling forces compositing mode on regardless of the setting above
        // (RenderLayerCompositor::layerGainedCompositedScrollableOverflow()), producing layers with no
        // compositor behind them. It needs accelerated compositing, so turn it off with it.
        prefs->setAsyncOverflowScrollingEnabled(false);
        // Include links in the tab focus chain not just form controls.
        prefs->setTabsToLinks(true);
        return prefs.leakRef();
    }();
    return sPreferences;
}

WebUserContentControllerProxy& BWebPage::sharedUserContentController()
{
    static WebUserContentControllerProxy& sController = [] () -> WebUserContentControllerProxy& {
        Ref<WebUserContentControllerProxy> controller = WebUserContentControllerProxy::create();
        // Force a visible focus ring on keyboard-focused elements even when
        // the page's CSS uses `outline: none` on :focus.
        WebCore::UserStyleSheet focusSheet {
            ":focus-visible { outline: 2px solid Highlight !important; outline-offset: 1px !important; }"_s,
            URL { }, { }, { },
            WebCore::UserContentInjectedFrames::InjectInAllFrames,
            WebCore::UserContentMatchParentFrame::Never,
            WebCore::UserStyleLevel::User
        };
        controller->addUserStyleSheet(
            API::UserStyleSheet::create(WTF::move(focusSheet), API::ContentWorld::pageContentWorldSingleton()).get());
        return controller.leakRef();
    }();
    return sController;
}

// The persistent storage path BWebSettings set, or empty.
static String& persistentStoragePath()
{
    static NeverDestroyed<String> sPath;
    return sPath.get();
}

static RefPtr<WebsiteDataStore>& sharedDataStoreSlot()
{
    static NeverDestroyed<RefPtr<WebsiteDataStore>> sDataStore;
    return sDataStore.get();
}

WebsiteDataStore& BWebPage::sharedDataStore()
{
    // Without SetPersistentStoragePath() the engine default is used.
    auto& dataStore = sharedDataStoreSlot();
    if (!dataStore)
        dataStore = &WebsiteDataStore::defaultDataStore();
    return *dataStore;
}

void BWebPage::_SetPersistentStoragePath(const BString& path)
{
    auto& dataStore = sharedDataStoreSlot();
    if (dataStore) {
        // The data store's paths are fixed once a page or a setting uses it.
        fprintf(stderr, "BWebSettings::SetPersistentStoragePath(): ignored, "
            "call it before creating the first BWebView\n");
        return;
    }

    String base = String::fromUTF8(path.String());
    persistentStoragePath() = base;
    Ref<WebsiteDataStoreConfiguration> configuration
        = WebsiteDataStoreConfiguration::createWithBaseDirectories(base, base);
    dataStore = WebsiteDataStore::create(WTF::move(configuration), PAL::SessionID::generatePersistentSessionID());
}

void BWebPage::InitializeOnce()
{
    // Creating the pool initializes WebKit and makes this thread its main
    // thread; RunLoop::run() then attaches the main run loop to the
    // BApplication looper and returns.
    sharedProcessPool();
    RunLoop::run();
}

void BWebPage::ShutdownOnce()
{
    ensureOnMainRunLoop([] {
        // Each ends by itself when its connection closes, even while a script runs, and gives back what it has of the media
        // servers before (see SoundPlayerHaiku). Killing it would leave that there. It takes some milliseconds. What is
        // still there after the limit does not answer, or has crashed, and is killed.
        Vector<team_id> teams;
        for (auto& process : Vector<Ref<WebProcessProxy>> { sharedProcessPool().processes() }) {
            if (auto team = process->processID())
                teams.append(team);
            process->shutDown();
        }
        auto isRunning = [](team_id team) {
            team_info info;
            return get_team_info(team, &info) == B_OK;
        };
        const bigtime_t limit = system_time() + 500000;
        for (auto team : teams) {
            while (isRunning(team) && system_time() < limit)
                snooze(2000);
        }
        for (auto team : teams) {
            if (isRunning(team))
                kill(team, SIGKILL);
        }

        // Not the NetworkProcess: that would kill it with what it has not written yet, e.g. the
        // localStorage of the last half second. It writes that and ends when our connection closes.
    });
}

void BWebPage::SetCacheModel(BWebKitCacheModel model)
{
    CacheModel cacheModel = model == B_WEBKIT_CACHE_MODEL_WEB_BROWSER
        ? CacheModel::PrimaryWebBrowser : CacheModel::DocumentViewer;
    ensureOnMainRunLoop([cacheModel] {
        sharedProcessPool().setCacheModel(cacheModel);
    });
}

void BWebPage::SetDownloadListener(const BMessenger& listener)
{
    ensureOnMainRunLoop([listener] {
        setWebDownloadListener(listener);
    });
}

#if ENABLE(CONTENT_EXTENSIONS)
// A list is compiled to a temporary file in the store, "ContentRuleList-" and
// six random characters, which stays there when the application ends first.
// Until the compiler is done, its header is all 0xFF (see compiledToFile() in
// APIContentRuleListStore.cpp), which no finished list has. Another running
// application can be writing one, so only those untouched for a day go: a
// compile takes minutes.
static void deleteAbandonedContentRuleLists(const String& storePath)
{
    WorkQueue::create("ContentRuleList cleanup"_s)->dispatch([storePath = storePath.isolatedCopy()] {
        for (auto& name : FileSystem::listDirectory(storePath)) {
            if (!name.startsWith("ContentRuleList-"_s))
                continue;
            String path = FileSystem::pathByAppendingComponent(storePath, name);
            auto modified = FileSystem::fileModificationTime(path);
            if (!modified || WallTime::now() - *modified < 24_h)
                continue;
            std::array<uint8_t, sizeof(uint32_t)> version { };
            auto file = FileSystem::openFile(path, FileSystem::FileOpenMode::Read);
            if (file.read(version) == version.size()
                && std::ranges::all_of(version, [](uint8_t byte) { return byte == 0xFF; }))
                FileSystem::deleteFile(path);
        }
    });
}

// Compiled lists go next to the cookies and caches, under the persistent
// storage path, so an application keeps its own.
static API::ContentRuleListStore& contentRuleListStore()
{
    static NeverDestroyed<RefPtr<API::ContentRuleListStore>> sStore;
    if (!sStore.get()) {
        const String& base = persistentStoragePath();
        if (base.isEmpty())
            sStore.get() = &API::ContentRuleListStore::defaultStoreSingleton();
        else {
            String path = makeString(base, "/ContentRuleLists"_s);
            FileSystem::makeAllDirectories(path);
            deleteAbandonedContentRuleLists(path);
            sStore.get() = API::ContentRuleListStore::storeWithPath(path);
        }
    }
    return *sStore.get();
}
#endif

void BWebPage::SetContentRuleList(const BString& identifier, const BString& json, const BMessenger& reply)
{
    ensureOnMainRunLoop([identifier, json, reply] {
        auto sendResult = [identifier, reply](status_t status, const char* error) {
            if (!reply.IsValid())
                return;
            BMessage message(B_CONTENT_RULE_LIST_RESULT);
            message.AddString("identifier", identifier);
            message.AddInt32("status", status);
            message.AddString("error", error);
            reply.SendMessage(&message);
        };
#if ENABLE(CONTENT_EXTENSIONS)
        auto done = [sendResult](RefPtr<API::ContentRuleList> list, std::error_code error) {
            if (!list) {
                sendResult(B_ERROR, error.message().c_str());
                return;
            }
            sharedUserContentController().addContentRuleList(*list);
            sendResult(B_OK, "");
        };
        String name = String::fromUTF8(identifier.String());
        if (json.IsEmpty())
            contentRuleListStore().lookupContentRuleList(WTF::move(name), WTF::move(done));
        else
            contentRuleListStore().compileContentRuleList(WTF::move(name), String::fromUTF8(json.String()), WTF::move(done));
#else
        sendResult(B_NOT_SUPPORTED, "WebKit was built without content extensions");
#endif
    });
}

void BWebPage::RemoveContentRuleList(const BString& identifier)
{
#if ENABLE(CONTENT_EXTENSIONS)
    ensureOnMainRunLoop([identifier] {
        sharedUserContentController().removeContentRuleList(String::fromUTF8(identifier.String()));
    });
#else
    UNUSED_PARAM(identifier);
#endif
}

// The hosts whose pages load without content rule lists (main thread only).
static HashSet<String>& contentBlockingExceptions()
{
    static NeverDestroyed<HashSet<String>> sHosts;
    return sHosts.get();
}

void BWebPage::SetContentBlockingExceptions(const BStringList& hosts)
{
    ensureOnMainRunLoop([hosts] {
        auto& set = contentBlockingExceptions();
        set.clear();
        for (int32 i = 0; i < hosts.CountStrings(); i++) {
            String host = String::fromUTF8(hosts.StringAt(i).String()).convertToASCIILowercase();
            if (!host.isEmpty())
                set.add(WTF::move(host));
        }
    });
}

bool BWebPage::_ContentBlockingDisabled(const URL& url)
{
    auto& set = contentBlockingExceptions();
    if (set.isEmpty())
        return false;
    // The host itself, then each parent domain: www.example.com,
    // example.com, com.
    String host = url.host().toString().convertToASCIILowercase();
    while (!host.isEmpty()) {
        if (set.contains(host))
            return true;
        size_t dot = host.find('.');
        if (dot == notFound)
            break;
        host = host.substring(dot + 1);
    }
    return false;
}

void BWebPage::AddUserScript(const BString& source, bool atDocumentStart, bool allFrames,
    const BStringList& includeURLs, const BStringList& excludeURLs)
{
    ensureOnMainRunLoop([source, atDocumentStart, allFrames, includeURLs, excludeURLs] {
        auto toVector = [](const BStringList& list) {
            Vector<String> patterns;
            for (int32 i = 0; i < list.CountStrings(); i++)
                patterns.append(String::fromUTF8(list.StringAt(i).String()));
            return patterns;
        };
        WebCore::UserScript script {
            String::fromUTF8(source.String()), URL { },
            toVector(includeURLs), toVector(excludeURLs),
            atDocumentStart ? WebCore::UserScriptInjectionTime::DocumentStart
                : WebCore::UserScriptInjectionTime::DocumentEnd,
            allFrames ? WebCore::UserContentInjectedFrames::InjectInAllFrames
                : WebCore::UserContentInjectedFrames::InjectInTopFrameOnly
        };
        sharedUserContentController().addUserScript(
            API::UserScript::create(WTF::move(script), API::ContentWorld::pageContentWorldSingleton()).get(),
            InjectUserScriptImmediately::No);
    });
}

void BWebPage::RemoveAllUserScripts()
{
    ensureOnMainRunLoop([] {
        sharedUserContentController().removeAllUserScripts(API::ContentWorld::pageContentWorldSingleton());
    });
}

namespace {
// Shared by GetContentsAsMHTML() and the engine's reply, which may come after
// the caller gave up waiting.
struct MHTMLResult : ThreadSafeRefCounted<MHTMLResult> {
    BinarySemaphore done;
    Vector<uint8_t> data;
};
}

// Stays synchronous like WebKitLegacy, so callers keep writing to a BFile in
// their window thread. While it waits, the caller's looper is unlocked: the
// engine locks the view's window to draw and set the cursor, and must keep
// running to produce the archive.
status_t BWebPage::GetContentsAsMHTML(BDataIO& output)
{
    // The engine runs on this thread; it could never answer.
    if (isMainRunLoop())
        return B_NOT_ALLOWED;

    Ref result = adoptRef(*new MHTMLResult);
    callOnMainRunLoop([view = RefPtr { fWebView }, result] {
        view->page()->getContentsAsMHTMLData([result](API::Data* data) {
            if (data)
                result->data = Vector<uint8_t>(data->span());
            result->done.signal();
        });
    });

    BLooper* looper = BLooper::LooperForThread(find_thread(nullptr));
    int32 locks = looper && looper->IsLocked() ? looper->CountLocks() : 0;
    for (int32 i = 0; i < locks; i++)
        looper->Unlock();
    bool finished = result->done.waitFor(60_s);
    for (int32 i = 0; i < locks; i++)
        looper->Lock();

    if (!finished)
        return B_TIMED_OUT;
    // An empty archive means the page has no WebProcess (closed or crashed).
    if (result->data.isEmpty())
        return B_ERROR;
    return output.WriteExactly(result->data.span().data(), result->data.size());
}

void BWebPage::SetStatusMessage(const BString& status)
{
    callOnMainRunLoop([view = RefPtr { fWebView }, status] {
        BWebPage* page = view->WebPage();
        if (page->fStatusMessage == status)
            return;
        page->fStatusMessage = status;
        page->_SetDisplayedStatusMessage(status);
    });
}

void BWebPage::ResendNotifications()
{
    callOnMainRunLoop([view = RefPtr { fWebView }] {
        view->_SendNavigationCapabilities();

        BMessage progress(LOAD_PROGRESS);
        progress.AddFloat("progress", view->page()->pageLoadState().isLoading()
            ? view->page()->pageLoadState().estimatedProgress() * 100 : 100);
        view->_Notify(progress);

        BWebPage* page = view->WebPage();
        page->_SetDisplayedStatusMessage(page->fStatusMessage, true);
    });
}

// From the editor state the WebProcess last pushed; WebKitLegacy asked the
// editor directly. Keys as in WebKitLegacy.
void BWebPage::SendEditingCapabilities()
{
    callOnMainRunLoop([view = RefPtr { fWebView }] {
        auto& page = *view->page();
        bool selected = page.hasSelectedRange() && !page.editorState().isInPasswordField;
        bool editable = page.isContentEditable();

        BMessage message(B_EDITING_CAPABILITIES_RESULT);
        message.AddBool("can cut", selected && editable);
        message.AddBool("can copy", selected);
        message.AddBool("can paste", editable);
        view->_Notify(message);
    });
}

void BWebPage::SendPageSource()
{
    callOnMainRunLoop([view = RefPtr { fWebView }] {
        RefPtr frame = view->page()->mainFrame();
        BString url = frame ? makeUTF8CString(frame->url().string()).legacyCStringPointer() : "";
        BString type = frame ? makeUTF8CString(frame->mimeType()).legacyCStringPointer() : "";
        view->page()->getSourceForFrame(frame.get(), [view, url, type](const String& source) {
            BMessage message(B_PAGE_SOURCE_RESULT);
            message.AddString("source", makeUTF8CString(source).legacyCStringPointer());
            message.AddString("url", url);
            message.AddString("type", type);
            view->_Notify(message);
        });
    });
}

// #pragma mark - private

// Same status multiplexing as WebKitLegacy: a hovered link's URL replaces the
// status text until the pointer leaves the link.
void BWebPage::_LinkHovered(const BString& url)
{
    _SetDisplayedStatusMessage(url.Length() ? url : fStatusMessage);
}

void BWebPage::_SetDisplayedStatusMessage(const BString& status, bool force)
{
    if (fDisplayedStatusMessage == status && !force)
        return;
    fDisplayedStatusMessage = status;

    BMessage message(SET_STATUS_TEXT);
    message.AddString("text", status);
    fWebView->_Notify(message);
}
