/*
 * Copyright (C) 2019 Haiku, Inc. All rights reserved.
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
 * SUBSTITUTE GOODS OR SERVICES{} LOSS OF USE, DATA, OR PROFITS{} OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */
#pragma once

#include "PageLoadState.h"
#include "WebView.h"
#include "WebViewConstants.h"

#include <Message.h>

namespace WebKit {

// Turns PageLoadState changes into the WebKitLegacy notifications
// TITLE_CHANGED, LOAD_PROGRESS and UPDATE_NAVIGATION_INTERFACE.
class PageLoadStateObserver final: public RefCounted<PageLoadStateObserver>, public PageLoadState::Observer {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(PageLoadStateObserver);
public:
    explicit PageLoadStateObserver(BWebView* webView)
        : m_webView(webView)
    {
    }

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    void willChangeIsLoading() override { }
    void didChangeIsLoading() override { m_webView->_SendNavigationCapabilities(); }

    void willChangeTitle() override { }
    void didChangeTitle() override
    {
        m_webView->_UpdateCachedState();
        BMessage message(TITLE_CHANGED);
        message.AddString("title", m_webView->MainFrameTitle());
        m_webView->_Notify(message);
    }

    void willChangeActiveURL() override { }
    void didChangeActiveURL() override { m_webView->_UpdateCachedState(); }

    void willChangeHasOnlySecureContent() override { }
    void didChangeHasOnlySecureContent() override { }

    void willChangeEstimatedProgress() override { }
    void didChangeEstimatedProgress() override
    {
        // PageLoadState drops the progress back to 0 after a load finished;
        // WebKitLegacy never reported that, and it would show the progress bar.
        auto& state = m_webView->page()->pageLoadState();
        double progress = state.estimatedProgress();
        if (!state.isLoading() && progress < 1)
            return;
        BMessage message(LOAD_PROGRESS);
        message.AddFloat("progress", progress * 100);
        m_webView->_Notify(message);
    }

    void willChangeCanGoBack() override { }
    void didChangeCanGoBack() override { m_webView->_SendNavigationCapabilities(); }

    void willChangeCanGoForward() override { }
    void didChangeCanGoForward() override { m_webView->_SendNavigationCapabilities(); }

    void willChangeNetworkRequestsInProgress() override { }
    void didChangeNetworkRequestsInProgress() override { }

    void willChangeCertificateInfo() override { }
    void didChangeCertificateInfo() override { }

    void willChangeWebProcessIsResponsive() override { }
    void didChangeWebProcessIsResponsive() override { }

    void didSwapWebProcesses() override { }

private:
    BWebView* m_webView;
};

}
