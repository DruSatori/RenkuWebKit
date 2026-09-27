/*
 * Copyright (C) 2019, 2024 Haiku, Inc. All rights reserved.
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

#include <cmath>

#include "APIContentWorld.h"
#include "APINavigation.h"
#include "APIPageConfiguration.h"
#include "APIProcessPoolConfiguration.h"
#include "APIUserStyleSheet.h"
#include "FindClientHaiku.h"
#include "NavigationClient.h"
#include "PageLoadStateObserver.h"
#include "WebFindOptions.h"
#include "WebInspectorUIProxy.h"
#include "WebPageProxy.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include "WebUserContentControllerProxy.h"
#include "WebViewBase.h"
#include <WebCore/ResourceRequest.h>
#include <WebCore/UserStyleSheet.h>
#include <WebCore/UserStyleSheetTypes.h>
#include <wtf/FastMalloc.h>
#include <wtf/RefPtr.h>
#include <wtf/RunLoop.h>
#include <wtf/text/WTFString.h>

#include <Looper.h>
#include <Message.h>
#include <Rect.h>
#include <View.h>
#include <Window.h>

using namespace WebKit;

BWebView::BWebView(BWindow* myWindow)
    : fAppLooper(myWindow->Looper())
{
    RefPtr<API::PageConfiguration> config = API::PageConfiguration::create();

    RefPtr<WebPreferences> prefs = WebPreferences::create(String(), "WebKit2."_s, "WebKit2."_s);
    prefs->setDeveloperExtrasEnabled(true);
    prefs->setAcceleratedCompositingEnabled(false);
    // Include links in the tab focus chain not just form controls.
    prefs->setTabsToLinks(true);
    config->setPreferences(std::move(prefs));

    config->setProcessPool(RefPtr<WebProcessPool> { &sharedProcessPool() });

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

    fWebViewBase = WebViewBase::create("Webkit", BRect(0, 0, 0, 0), myWindow, *config.get());

    // WTF::RunLoop::run() is called once by App::ReadyToRun()
    // after all views are initialized.
}

// Destructor required here because PageLoadStateObserver (member of BWebView)
// is completely known here and not elsewhere.
BWebView::~BWebView() = default;

void BWebView::navigationCallbacks()
{
    fWebViewBase->page()->setNavigationClient(makeUniqueRef<NavigationClient>(this));
    fWebViewBase->page()->setFindClient(makeUnique<FindClientHaiku>(this));

    fObserver = adoptRef(*new PageLoadStateObserver(this, fAppLooper));
    fWebViewBase->page()->pageLoadState().addObserver(*fObserver);
}

void BWebView::loadURIRequest(const char* uri)
{
    BMessage message(URL_LOAD_HANDLE);
    message.AddString("url", uri);
    be_app->PostMessage(&message);
}

void BWebView::paintContent()
{
    fWebViewBase->LockLooper();
    fWebViewBase->Invalidate();
    fWebViewBase->UnlockLooper();
}

WebViewBase* BWebView::getRenderView()
{
    return fWebViewBase.get();
}

const char* BWebView::getCurrentURL()
{
    return fWebViewBase->currentURL();
}

void BWebView::loadURI(BMessage* message)
{
    const char* uri;
    if (message->FindString("url", &uri) != B_OK)
        return;

    WebCore::ResourceRequest request { URL { WTF::String::fromUTF8(uri) } };
    fWebViewBase->page()->loadRequest(std::move(request));
}

void BWebView::goForward()
{
    fWebViewBase->page()->goForward();
}

void BWebView::goBackward()
{
    fWebViewBase->page()->goBack();
}

void BWebView::stop()
{
    fWebViewBase->page()->stopLoading();
}

double BWebView::progress()
{
    return fWebViewBase->page()->estimatedProgress();
}

bool BWebView::isLoading()
{
    return fWebViewBase->page()->pageLoadState().isLoading();
}

const char* BWebView::title()
{
    return fWebViewBase->page()->pageLoadState().title().utf8().data();
}

void BWebView::toggleInspector()
{
    if (!fWebViewBase)
        return;

    // show()/close() both RELEASE_ASSERT the main thread
    RunLoop::mainSingleton().dispatch([view = RefPtr { fWebViewBase }] {
        auto* page = view->page();
        if (!page)
            return;
        auto* inspector = page->inspector();
        if (!inspector)
            return;
        if (inspector->isVisible())
            inspector->close();
        else
            inspector->show();
    });
}

void BWebView::setInspectorHost(BView* host)
{
    fWebViewBase->setInspectorHostView(host);
}

// UI zoom bounds are ours to define — WebPageProxy::min/maxPageZoomFactor()
// bound plugin-specific zoom (PDF etc.), not general page zoom.
static const double kZoomStep = std::pow(2.0, 0.25);
static constexpr double kMinZoom = 0.5;
static constexpr double kMaxZoom = 3.0;

static double clampZoom(double z)
{
    if (z < kMinZoom)
        return kMinZoom;
    if (z > kMaxZoom)
        return kMaxZoom;
    return z;
}

void BWebView::zoomIn()
{
    if (!fWebViewBase)
        return;
    auto* page = fWebViewBase->page();
    if (!page)
        return;
    page->setPageZoomFactor(clampZoom(page->pageZoomFactor() * kZoomStep));
}

void BWebView::zoomOut()
{
    if (!fWebViewBase)
        return;
    auto* page = fWebViewBase->page();
    if (!page)
        return;
    page->setPageZoomFactor(clampZoom(page->pageZoomFactor() / kZoomStep));
}

void BWebView::resetZoom()
{
    if (!fWebViewBase)
        return;
    auto* page = fWebViewBase->page();
    if (!page)
        return;
    page->setPageZoomFactor(1.0);
}

void BWebView::detach()
{
    WebViewBase* renderView = getRenderView();
    if (!renderView)
        return;

    // Detach from view hierarchy before destruction:
    if (renderView->Parent())
        renderView->RemoveSelf();

    renderView->close();
}


void BWebView::shutdown()
{
    if (!fWebViewBase)
        return;

    // Close any open inspector first
    if (auto* page = fWebViewBase->page()) {
        if (auto* inspector = page->inspector())
            inspector->close();
    }

    detach();

    // Drop RefPtrs here on the main thread
    // so the destructor chain satisfies the main-thread RELEASE_ASSERT.
    fObserver = nullptr;
    fWebViewBase = nullptr;
}

WebProcessPool& BWebView::sharedProcessPool()
{
    // One pool shared by every BWebView so tabs use a common WebProcess
    // backing instead of one pool per view.
    static WebProcessPool& sPool = []() -> WebProcessPool& {
        RefPtr<API::ProcessPoolConfiguration> apiConfiguration = API::ProcessPoolConfiguration::create();
        return WebProcessPool::create(*apiConfiguration.get()).leakRef();
    }();
    return sPool;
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
    if (!fWebViewBase || !text)
        return;

    // DetermineMatchIndex makes FindController recompute the count/cursor;
    OptionSet<FindOptions> options {
        FindOptions::CaseInsensitive,
        FindOptions::WrapAround,
        FindOptions::DetermineMatchIndex,
    };
    if (backwards)
        options.add(FindOptions::Backwards);
    // Only rebuild the highlight overlay on a new query
    if (isNewSearch)
        options.add(FindOptions::ShowHighlight);

    WTF::String query = WTF::String::fromUTF8(text);
    RunLoop::mainSingleton().dispatch([view = RefPtr { fWebViewBase }, query, options, isNewSearch] {
        auto* page = view->page();
        if (!page)
            return;
        if (isNewSearch)
            resetFindState(*page);
        page->findString(query, options, std::numeric_limits<unsigned>::max());
    });
}

void BWebView::hideFindUI()
{
    if (!fWebViewBase)
        return;
    RunLoop::mainSingleton().dispatch([view = RefPtr { fWebViewBase }] {
        if (auto* page = view->page())
            page->hideFindUI();
    });
}

