/*
 * Copyright (C) 2010 Ryan Leavengood <leavengood@gmail.com>
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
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

#include "APIProcessPoolConfiguration.h"
#include "CacheModel.h"
#include "DownloadClientHaiku.h"
#include "PageLoadState.h"
#include "ProcessTerminationReason.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebView.h"
#include "WebViewConstants.h"
#include "WebsiteDataStore.h"
#include <wtf/MainThread.h>
#include <wtf/RefPtr.h>
#include <wtf/RunLoop.h>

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
        sharedProcessPool().terminateAllWebContentProcesses(ProcessTerminationReason::RequestedByClient);
        WebsiteDataStore::forEachWebsiteDataStore([](WebsiteDataStore& dataStore) {
            dataStore.terminateNetworkProcess();
        });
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

status_t BWebPage::GetContentsAsMHTML(BDataIO&)
{
    return B_NOT_SUPPORTED;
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

void BWebPage::SendEditingCapabilities()
{
}

void BWebPage::SendPageSource()
{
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
