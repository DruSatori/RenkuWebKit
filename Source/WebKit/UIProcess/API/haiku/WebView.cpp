/*
 * Copyright (C) 2019, 2024, 2026 Haiku, Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebView.h"

#include "APIContentWorld.h"
#include "APINavigation.h"
#include "APIPageConfiguration.h"
#include "APIUserStyleSheet.h"
#include "DrawingAreaProxy.h"
#include "FindClientHaiku.h"
#include "IconLoadingClientHaiku.h"
#include "NativeWebKeyboardEvent.h"
#include "NativeWebMouseEvent.h"
#include "NativeWebWheelEvent.h"
#include "NavigationClient.h"
#include "PageClientImplHaiku.h"
#include "PageLoadState.h"
#include "PageLoadStateObserver.h"
#include "UIClientHaiku.h"
#include "WebFindOptions.h"
#include "WebInspectorUIProxy.h"
#include "WebPageProxy.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include "WebUserContentControllerProxy.h"
#include "WebViewConstants.h"
#include "public/WebPage.h"
#include <WebCore/ActivityState.h>
#include <WebCore/IntRect.h>
#include <WebCore/Region.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/UserStyleSheet.h>
#include <WebCore/UserStyleSheetTypes.h>
#include <wtf/FileSystem.h>
#include <wtf/MainThread.h>
#include <wtf/RefPtr.h>
#include <wtf/RunLoop.h>
#include <wtf/Threading.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/WTFString.h>

#include <Application.h>
#include <Autolock.h>
#include <Entry.h>
#include <LayoutUtils.h>
#include <Window.h>

#include <algorithm>
#include <cmath>

#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
#include "DrawingAreaProxyCoordinatedGraphics.h"
#endif

using namespace WebKit;
using namespace WebCore;

// Private messages. kMsgReleaseView is sent synchronously to the window after
// the last notification; the window does not understand it, and the automatic
// B_NO_REPLY tells us every earlier notification has been handled.
static constexpr uint32 kMsgReleaseView = 'wvrl';
static constexpr uint32 kMsgRepaint = 'wvrp';

BWebView::UserData::~UserData()
{
}

BWebView::BWebView(const char* name, BPrivate::Network::BUrlContext*)
    : BView(name, B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE | B_NAVIGABLE | B_PULSE_NEEDED)
    , fPage(nullptr)
    , fPageClient(nullptr)
    , fObserver(nullptr)
    , fWebPage(nullptr)
    , fUserData(nullptr)
    , fAutoHidePointer(false)
    , fLastMousePos(-1, -1)
    , fLastMouseMovedTime(0)
    , fRefCount(1)
    , fShutDown(false)
    , fClosed(false)
    , fHasListener(false)
    , fFlushScheduled(false)
    , fStateLock("BWebView state")
{
    Ref<API::PageConfiguration> config = API::PageConfiguration::create();

    config->setPreferences(&BWebPage::sharedPreferences());
    config->setProcessPool(&BWebPage::sharedProcessPool());
    config->setWebsiteDataStore(&BWebPage::sharedDataStore());

    // Force a visible focus ring on keyboard-focused elements even when the
    // page's CSS uses `outline: none` on :focus.
    WebCore::UserStyleSheet focusSheet {
        ":focus-visible { outline: 2px solid Highlight !important; outline-offset: 1px !important; }"_s,
        URL { }, { }, { },
        WebCore::UserContentInjectedFrames::InjectInAllFrames,
        WebCore::UserContentMatchParentFrame::Never,
        WebCore::UserStyleLevel::User
    };
    config->userContentController().addUserStyleSheet(
        API::UserStyleSheet::create(WTF::move(focusSheet), API::ContentWorld::pageContentWorldSingleton()).get());

    _Init(config.get());
    _InstallClients();
}

BWebView::BWebView(const char* name, const API::PageConfiguration& configuration)
    : BView(name, B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE | B_NAVIGABLE | B_PULSE_NEEDED)
    , fPage(nullptr)
    , fPageClient(nullptr)
    , fObserver(nullptr)
    , fWebPage(nullptr)
    , fUserData(nullptr)
    , fAutoHidePointer(false)
    , fLastMousePos(-1, -1)
    , fLastMouseMovedTime(0)
    , fRefCount(1)
    , fShutDown(false)
    , fClosed(false)
    , fHasListener(false)
    , fFlushScheduled(false)
    , fStateLock("BWebView state")
{
    _Init(configuration);
}

BWebView::~BWebView()
{
    if (fObserver) {
        fPage->pageLoadState().removeObserver(*fObserver);
        fObserver->deref();
    }
    close();
    fPage->deref();
    delete fPageClient;
    delete fWebPage;
    delete fUserData;
}

void BWebView::_Init(const API::PageConfiguration& pageConfig)
{
    fPageClient = new PageClientImpl(*this);
    fWebPage = new BWebPage(this);

    auto config = pageConfig.copy();
    WebProcessPool& processPool = config->processPool();
    fPage = &processPool.createWebPage(*fPageClient, WTF::move(config)).leakRef();
    // Pages opened by a script get their opener's site, sandbox flags and
    // referrer policy; other pages the defaults (about:blank).
    fPage->initializeWebPage(pageConfig.openedSite(), pageConfig.initialSandboxFlags(),
        pageConfig.initialReferrerPolicy());

    // The view starts empty; FrameResized() sets the real size once laid out.
    if (fPage->drawingArea())
        fPage->drawingArea()->setSize(IntSize(1, 1));

    SetViewColor(B_TRANSPARENT_COLOR);
}

void BWebView::_InstallClients()
{
    fPage->setNavigationClient(makeUniqueRef<NavigationClient>(this));
    fPage->setFindClient(makeUnique<FindClientHaiku>(this));
    fPage->setUIClient(makeUnique<UIClientHaiku>(this));
    fPage->setIconLoadingClient(makeUnique<IconLoadingClientHaiku>(this));

    fObserver = &adoptRef(*new PageLoadStateObserver(this)).leakRef();
    fPage->pageLoadState().addObserver(*fObserver);
}

void BWebView::ref() const
{
    atomic_add(&fRefCount, 1);
}

void BWebView::deref() const
{
    if (atomic_add(&fRefCount, -1) == 1)
        delete this;
}

void BWebView::Shutdown()
{
    if (fShutDown)
        return;
    fShutDown = true;

    // Same as WebKitLegacy: the caller holds the window lock.
    if (Window())
        RemoveSelf();

    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->_Close();
    });
}

void BWebView::RequestClose()
{
    if (fShutDown)
        return;

    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        auto& view = *protectedThis;
        if (view.fClosed)
            return;
        // tryClose() reports a page that may close through UIClient::close()
        // (CLOSE_WINDOW_REQUESTED), unless it can tell right away.
        if (view.fPage->tryClose()) {
            BMessage message(CLOSE_WINDOW_REQUESTED);
            view._Notify(message);
        }
    });
}

// Closes the page, then drops the application's reference once the window
// has handled every notification that points at this view. Queued engine
// work holds its own references.
void BWebView::_Close()
{
    ASSERT(isMainRunLoop());
    if (fClosed)
        return;

    if (fObserver) {
        fPage->pageLoadState().removeObserver(*fObserver);
        fObserver->deref();
        fObserver = nullptr;
    }
    if (auto* inspector = fPage->inspector())
        inspector->close();
    if (!fPage->isClosed())
        fPage->close();

    fClosed = true;
    BMessage release(kMsgReleaseView);
    _Send(release);
}

WebPageProxy* BWebView::page() const
{
    return fPage;
}

void BWebView::close()
{
    if (fPage->isClosed())
        return;

    // WebPageProxy::close() must run on the main run loop; hop over since we're
    // called from the BWindow looper thread.
    callOnMainRunLoop([page = Ref { *fPage }] {
        if (!page->isClosed())
            page->close();
    });
}

// #pragma mark - BView hooks

void BWebView::AttachedToWindow()
{
    BView::AttachedToWindow();
    // Sync WindowIsActive on attach, since WindowActivated() won't fire if the window was already active.
    BWindow* window = Window();
    bool active = window && window->IsActive();

    callOnMainRunLoop([protectedThis = RefPtr { this }, listener = BMessenger(window), active] {
        protectedThis->fListener = listener;
        // A view made by the engine (window.open) has notifications waiting.
        protectedThis->fHasListener = true;
        if (!protectedThis->fPendingNotifications.IsEmpty())
            protectedThis->_ScheduleFlush();
        protectedThis->fPageClient->setWindowActive(active);
        protectedThis->fPage->activityStateDidChange({ WebCore::ActivityState::WindowIsActive });
    });
}

void BWebView::DetachedFromWindow()
{
    // fListener is kept: Shutdown() needs it to know when the window is done
    // with this view. AttachedToWindow() replaces it.
    BView::DetachedFromWindow();
}

void BWebView::MouseDown(BPoint where)
{
    MakeFocus(true);
    BView::MouseDown(where);
}

// Same rule as WebKitLegacy: hide the pointer after 0.8 s at rest.
void BWebView::Pulse()
{
    if (!fAutoHidePointer || !IsFocus() || !Window()->IsActive())
        return;

    if (Bounds().Contains(fLastMousePos) && system_time() - fLastMouseMovedTime > 800000)
        be_app->ObscureCursor();
}

void BWebView::FrameResized(float newWidth, float newHeight)
{
#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
    // FrameResized gets Bounds().Width()/Height(), one less than the pixel size.
    IntSize size(newWidth + 1, newHeight + 1);
    callOnMainRunLoop([protectedThis = RefPtr { this }, size] {
        if (auto* drawingArea = static_cast<DrawingAreaProxyCoordinatedGraphics*>(protectedThis->fPage->drawingArea()))
            drawingArea->setSize(size);
    });
#endif
}

static const char* editCommandForMessage(uint32 what)
{
    switch (what) {
    case B_CUT:
        return "Cut";
    case B_COPY:
        return "Copy";
    case B_PASTE:
        return "Paste";
    case B_SELECT_ALL:
        return "SelectAll";
    case B_UNDO:
        return "Undo";
    case B_REDO:
        return "Redo";
    }
    return nullptr;
}

void BWebView::MessageReceived(BMessage* message)
{
    switch (message->what) {
    case B_MOUSE_WHEEL_CHANGED: {
        // Cmd+wheel is a zoom gesture, not scroll — swallow it. B_MOUSE_WHEEL_CHANGED
        // doesn't populate "modifiers" on Haiku, so read current modifier state instead.
        float deltaY = 0.0f;
        message->FindFloat("be:wheel_delta_y", &deltaY);
        if ((::modifiers() & B_COMMAND_KEY) && deltaY != 0.0f) {
            if (BWindow* window = Window()) {
                BMessage zoom(ZOOM_REQUESTED);
                zoom.AddFloat("delta_y", deltaY);
                window->PostMessage(&zoom);
            }
            break;
        }

        // current cursor location so hit-testing targets the element under the pointer
        BPoint where;
        uint32 buttons;
        GetMouse(&where, &buttons, false);
        message->AddPoint("be:view_where", where);
        message->AddPoint("screen_where", ConvertToScreen(where));
        callOnMainRunLoop([protectedThis = RefPtr { this }, message = *message]() {
            protectedThis->fPage->handleNativeWheelEvent(NativeWebWheelEvent::create(&message));
        });
        break;
    }
    case B_MOUSE_DOWN:
        // Keep pointer events flowing for the duration of this drag,
        // even after the cursor leaves the view bounds
        SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
        [[fallthrough]];
    case B_MOUSE_UP:
        MakeFocus(true);
        [[fallthrough]];
    case B_MOUSE_MOVED: {
        message->FindPoint("be:view_where", &fLastMousePos);
        fLastMouseMovedTime = system_time();
        callOnMainRunLoop([protectedThis = RefPtr { this }, message = *message]() {
            protectedThis->fPage->handleMouseEvent(NativeWebMouseEvent::create(&message));
        });
        break;
    }
    case B_KEY_DOWN:
        // As WebKitLegacy: typing hides the pointer until it moves.
        if (Bounds().Contains(fLastMousePos))
            be_app->ObscureCursor();
        [[fallthrough]];
    case B_KEY_UP:
    case B_UNMAPPED_KEY_DOWN:
    case B_UNMAPPED_KEY_UP:
        callOnMainRunLoop([protectedThis = RefPtr { this }, message = *message]() {
            protectedThis->fPage->handleKeyboardEvent(NativeWebKeyboardEvent::create(&message));
        });
        break;
    case B_CUT:
    case B_COPY:
    case B_PASTE:
    case B_SELECT_ALL:
    case B_UNDO:
    case B_REDO: {
        String command = String::fromLatin1(editCommandForMessage(message->what));
        callOnMainRunLoop([protectedThis = RefPtr { this }, command] {
            protectedThis->fPage->executeEditCommand(command);
        });
        break;
    }
    case kMsgRepaint: {
        BRect rect;
        if (message->FindRect("rect", &rect) == B_OK)
            Invalidate(rect);
        break;
    }
    case WebKit::kMsgWebViewSetToolTip: {
        // As WebKitLegacy: BView ignores a new tip while one is shown, so
        // hide it first.
        HideToolTip();
        const char* text = message->GetString("text", "");
        if (*text)
            SetToolTip(text);
        else
            SetToolTip(static_cast<BToolTip*>(nullptr));
        break;
    }
    default:
        BView::MessageReceived(message);
        break;
    }
}

void BWebView::MakeFocus(bool focused)
{
    bool wasFocused = IsFocus();
    BView::MakeFocus(focused);

    // When focus enters the WebView because of Tab (or Shift+Tab), hand focus
    // to the first (or last) focusable element in the page
    bool tabbedIn = false;
    bool forward = true;
    if (focused && !wasFocused && Looper()) {
        BMessage* current = Looper()->CurrentMessage();
        if (current && (current->what == B_KEY_DOWN)) {
            const char* bytes = nullptr;
            if (current->FindString("bytes", &bytes) == B_OK && bytes && bytes[0] == B_TAB) {
                int32 modifiers = 0;
                current->FindInt32("modifiers", &modifiers);
                tabbedIn = true;
                forward = (modifiers & B_SHIFT_KEY) == 0;
            }
        }
    }

    callOnMainRunLoop([protectedThis = RefPtr { this }, focused, tabbedIn, forward] {
        auto& page = *protectedThis->fPage;
        protectedThis->fPageClient->setViewFocused(focused);
        page.setFocus(focused);
        page.activityStateDidChange({ WebCore::ActivityState::IsFocused,
            WebCore::ActivityState::WindowIsActive });
        if (tabbedIn)
            page.setInitialFocus(forward, false, nullptr, [] { });
    });
}

void BWebView::Draw(BRect update)
{
#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
    if (!fPage->drawingArea()) {
        // No DrawingArea yet: paint solid white so we don't show stale screen content.
        PushState();
        SetHighColor(255, 255, 255);
        FillRect(update);
        PopState();
        return;
    }

    IntRect updateArea(update);
    BMessenger self(this);

    callOnMainRunLoop([protectedThis = RefPtr { this }, updateArea, update, self]() {
        // The drawing area goes away when the page closes.
        auto drawingArea = static_cast<DrawingAreaProxyCoordinatedGraphics*>(protectedThis->fPage->drawingArea());
        if (!drawingArea)
            return;
        // Never block the engine on a busy window (e.g. one in BAlert::Go()):
        // ask the window to draw again once it is free. Fails harmlessly if
        // the view was detached meanwhile.
        if (protectedThis->LockLooperWithTimeout(10000) != B_OK) {
            BMessage repaint(kMsgRepaint);
            repaint.AddRect("rect", update);
            self.SendMessage(&repaint, (BHandler*)nullptr, 0);
            return;
        }
        WebCore::Region unpainted;

        // TODO: Is it possible to make this not require being called from the
        // main thread?
        drawingArea->paint(protectedThis.get(), updateArea, unpainted);

        protectedThis->UnlockLooper();
    });
#endif
}

void BWebView::WindowActivated(bool active)
{
    // Called when window becomes active/inactive
    callOnMainRunLoop([protectedThis = RefPtr { this }, active] {
        protectedThis->fPageClient->setWindowActive(active);
        protectedThis->fPage->activityStateDidChange({ WebCore::ActivityState::WindowIsActive });
    });
}

// A tab hidden by the browser (BCardLayout) must suspend painting, and resume
// it when shown again: WebKit only learns of visibility through IsVisible.
void BWebView::Show()
{
    BView::Show();
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->activityStateDidChange({ WebCore::ActivityState::IsVisible });
    });
}

void BWebView::Hide()
{
    BView::Hide();
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->activityStateDidChange({ WebCore::ActivityState::IsVisible });
    });
}

BSize BWebView::MinSize()
{
    return BLayoutUtils::ComposeSize(ExplicitMinSize(), BSize(100, 100));
}

BSize BWebView::MaxSize()
{
    return BLayoutUtils::ComposeSize(ExplicitMaxSize(),
        BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
}

BSize BWebView::PreferredSize()
{
    return BLayoutUtils::ComposeSize(ExplicitPreferredSize(), BSize(640, 480));
}

// #pragma mark - WebKitLegacy API

BString BWebView::MainFrameTitle() const
{
    BAutolock lock(fStateLock);
    return fTitle;
}

BString BWebView::MainFrameRequestedURL() const
{
    BAutolock lock(fStateLock);
    return fRequestedURL;
}

BString BWebView::MainFrameURL() const
{
    BAutolock lock(fStateLock);
    return fURL;
}

// Same fix-ups as WebKitLegacy's BWebFrame::LoadURL: local paths become file
// URLs, strings that do not parse as a URL get "http://".
static URL urlFromUserString(BString string)
{
    string.Trim();
    if (BEntry(string.String()).Exists())
        return URL::fileURLWithFileSystemPath(String::fromUTF8(string.String()));

    URL url { String::fromUTF8(string.String()) };
    if (!url.isValid())
        url = URL { makeString("http://"_s, String::fromUTF8(string.String())) };
    return url;
}

void BWebView::LoadURL(const char* urlString, bool aquireFocus)
{
    URL url = urlFromUserString(urlString);
    if (url.isEmpty())
        return;

    {
        BAutolock lock(fStateLock);
        fRequestedURL = makeUTF8CString(url.string()).legacyCStringPointer();
    }

    callOnMainRunLoop([protectedThis = RefPtr { this }, url = url.isolatedCopy()]() mutable {
        protectedThis->fPage->loadRequest(ResourceRequest { WTF::move(url) });
    });

    // Always focus the web view after firing off a load request.
    // This behavior is also observed in Firefox.
    if (aquireFocus && LockLooper()) {
        if (!IsFocus())
            MakeFocus(true);
        UnlockLooper();
    }
}

void BWebView::Reload()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->reload({ });
    });
}

void BWebView::GoBack()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->goBack();
    });
}

void BWebView::GoForward()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->goForward();
    });
}

void BWebView::StopLoading()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        auto& page = *protectedThis->fPage;
        bool wasLoading = page.pageLoadState().isLoading();
        page.stopLoading();
        // WebKitLegacy reported a stopped load as finished; the engine itself
        // reports it as a cancellation, which is not passed on.
        if (wasLoading) {
            BMessage message(LOAD_DOC_COMPLETED);
            message.AddString("url", makeUTF8CString(page.pageLoadState().url().string()).legacyCStringPointer());
            protectedThis->_Notify(message);
        }
    });
}

// UI zoom bounds are ours to define — WebPageProxy::min/maxPageZoomFactor()
// bound plugin-specific zoom (PDF etc.), not general page zoom.
static const double kZoomStep = std::pow(2.0, 0.25);
static constexpr double kMinZoom = 0.5;
static constexpr double kMaxZoom = 3.0;

// direction: 1 zooms in, -1 out, 0 resets text and page zoom.
static void changeZoom(WebPageProxy& page, int direction, bool textOnly)
{
    if (!direction) {
        page.setPageAndTextZoomFactors(1.0, 1.0);
        return;
    }
    double factor = textOnly ? page.textZoomFactor() : page.pageZoomFactor();
    factor = std::clamp(direction > 0 ? factor * kZoomStep : factor / kZoomStep, kMinZoom, kMaxZoom);
    if (textOnly)
        page.setTextZoomFactor(factor);
    else
        page.setPageZoomFactor(factor);
}

void BWebView::IncreaseZoomFactor(bool textOnly)
{
    callOnMainRunLoop([protectedThis = RefPtr { this }, textOnly] {
        changeZoom(*protectedThis->fPage, 1, textOnly);
    });
}

void BWebView::DecreaseZoomFactor(bool textOnly)
{
    callOnMainRunLoop([protectedThis = RefPtr { this }, textOnly] {
        changeZoom(*protectedThis->fPage, -1, textOnly);
    });
}

void BWebView::ResetZoomFactor()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        changeZoom(*protectedThis->fPage, 0, false);
    });
}

void BWebView::FindString(const char* string, bool forward, bool caseSensitive,
    bool wrapSelection, bool)
{
    if (!string)
        return;

    OptionSet<WebKit::FindOptions> options;
    if (!caseSensitive)
        options.add(WebKit::FindOptions::CaseInsensitive);
    if (wrapSelection)
        options.add(WebKit::FindOptions::WrapAround);
    if (!forward)
        options.add(WebKit::FindOptions::Backwards);

    callOnMainRunLoop([protectedThis = RefPtr { this }, query = String::fromUTF8(string), options] {
        protectedThis->fPage->findString(query, options, 1);
    });
}

void BWebView::SetAutoHidePointer(bool doIt)
{
    fAutoHidePointer = doIt;
}

void BWebView::SetUserData(UserData* userData)
{
    if (fUserData == userData)
        return;

    delete fUserData;
    fUserData = userData;
}

BWebView::UserData* BWebView::GetUserData() const
{
    return fUserData;
}

// #pragma mark - WebKit2 extensions

void BWebView::cut()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->executeEditCommand("Cut"_s);
    });
}

void BWebView::copy()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->executeEditCommand("Copy"_s);
    });
}

void BWebView::paste()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->executeEditCommand("Paste"_s);
    });
}

void BWebView::setInspectorHostView(BView* host)
{
    fPageClient->setInspectorHostView(host);
}

void BWebView::toggleInspector()
{
    // show()/close() both RELEASE_ASSERT the main thread
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        auto* inspector = protectedThis->fPage->inspector();
        if (!inspector)
            return;
        if (inspector->isVisible())
            inspector->close();
        else
            inspector->show();
    });
}

// Reset WebKit's find state before a fresh query: hideFindUI() clears the stale match index,
// clearSelection() clears the DOM selection findString() uses as its search anchor.
static void resetFindState(WebPageProxy& page)
{
    page.hideFindUI();
    page.clearSelection({ });
}

void BWebView::findString(const char* text, bool backwards, bool isNewSearch)
{
    if (!text)
        return;

    // DetermineMatchIndex makes FindController recompute the count/cursor;
    OptionSet<WebKit::FindOptions> options {
        WebKit::FindOptions::CaseInsensitive,
        WebKit::FindOptions::WrapAround,
        WebKit::FindOptions::DetermineMatchIndex,
    };
    if (backwards)
        options.add(WebKit::FindOptions::Backwards);
    // Only rebuild the highlight overlay on a new query
    if (isNewSearch)
        options.add(WebKit::FindOptions::ShowHighlight);

    callOnMainRunLoop([protectedThis = RefPtr { this }, query = String::fromUTF8(text), options, isNewSearch] {
        auto& page = *protectedThis->fPage;
        if (isNewSearch)
            resetFindState(page);
        page.findString(query, options, std::numeric_limits<unsigned>::max());
    });
}

void BWebView::hideFindUI()
{
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        protectedThis->fPage->hideFindUI();
    });
}

void BWebView::exitFullScreen()
{
#if ENABLE(FULLSCREEN_API)
    callOnMainRunLoop([protectedThis = RefPtr { this }] {
        if (auto* manager = protectedThis->fPage->fullScreenManager())
            manager->requestExitFullScreen();
    });
#endif
}

// #pragma mark - Notifications (main run loop)

void BWebView::_Notify(BMessage& message)
{
    ASSERT(isMainRunLoop());
    if (fClosed)
        return;
    message.AddPointer("view", this);
    _Send(message);
}

// Hands a view made by the engine to this view's window (NEW_PAGE_CREATED).
// The window embeds it while handling the message, as in WebKitLegacy, but
// the engine does not wait for that: a helper thread waits for the reply
// instead. If by then the view has no window, the window is gone or did not
// take it, and the view is closed (a no-op if it was shut down meanwhile).
void BWebView::_SendNewPage(BMessage& message, BWebView* view)
{
    Thread::create("BWebView new page"_s, [window = fListener, message, view = RefPtr { view }]() mutable {
        BMessage reply;
        window.SendMessage(&message, &reply);
        callOnMainRunLoop([view = WTF::move(view)] {
            if (!view->fHasListener)
                view->_Close();
        });
    })->detach();
}

// Notifications are never dropped while the window exists and never block
// the engine: when the window's port is full they wait in
// fPendingNotifications, in order, and are retried shortly. Before the view
// has a window they wait as well; if it never gets one, they go with the
// view.
void BWebView::_Send(BMessage& message)
{
    if (!fHasListener && message.what == kMsgReleaseView) {
        deref();
        return;
    }

    if (fPendingNotifications.IsEmpty() && _TrySend(message))
        return;

    fPendingNotifications.AddMessage(new BMessage(message));
    // Without a window yet, AttachedToWindow() flushes.
    if (fHasListener)
        _ScheduleFlush();
}

bool BWebView::_TrySend(BMessage& message)
{
    if (message.what == kMsgReleaseView) {
        if (!fListener.IsValid()) {
            deref();
            return true;
        }
        // Blocks a helper thread, not the engine, until the window has
        // handled everything sent before (its port is FIFO), or is gone.
        Thread::create("BWebView release"_s, [this, window = fListener] {
            BMessage release(kMsgReleaseView);
            BMessage reply;
            window.SendMessage(&release, &reply);
            callOnMainRunLoop([this] { deref(); });
        })->detach();
        return true;
    }

    if (!fHasListener)
        return false;

    status_t status = fListener.SendMessage(&message, (BHandler*)nullptr, 0);
    // Any other error means the window is gone; nobody is left to tell.
    return status != B_WOULD_BLOCK && status != B_TIMED_OUT;
}

void BWebView::_ScheduleFlush()
{
    if (fFlushScheduled)
        return;
    fFlushScheduled = true;
    RunLoop::mainSingleton().dispatchAfter(50_ms, [protectedThis = RefPtr { this }] {
        auto& view = *protectedThis;
        view.fFlushScheduled = false;
        while (BMessage* message = view.fPendingNotifications.FindMessage((int32)0)) {
            if (!view._TrySend(*message)) {
                view._ScheduleFlush();
                return;
            }
            view.fPendingNotifications.RemoveMessage(message);
            delete message;
        }
    });
}

void BWebView::_UpdateCachedState()
{
    ASSERT(isMainRunLoop());
    auto& state = fPage->pageLoadState();
    BAutolock lock(fStateLock);
    fTitle = makeUTF8CString(state.title()).legacyCStringPointer();
    fURL = makeUTF8CString(state.url().string()).legacyCStringPointer();
}

void BWebView::_SendNavigationCapabilities()
{
    auto& state = fPage->pageLoadState();
    BMessage message(UPDATE_NAVIGATION_INTERFACE);
    message.AddBool("can go backward", state.canGoBack());
    message.AddBool("can go forward", state.canGoForward());
    message.AddBool("can stop", state.isLoading());
    _Notify(message);
}
