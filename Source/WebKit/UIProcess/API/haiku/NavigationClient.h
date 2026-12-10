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
#pragma once

#include "APINavigationClient.h"

#include <WebCore/ResourceError.h>
#include "FrameInfoData.h"

class BMessage;
class BWebView;

namespace API {
class Navigation;
};

namespace API {
class NavigationAction;
class NavigationResponse;
};

namespace WebKit {
class AuthenticationChallengeProxy;
class DownloadProxy;
class Object;
class WebFramePolicyListenerProxy;
class WebPageProxy;
};

class NavigationClient : public API::NavigationClient {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(NavigationClient);
public:
    explicit NavigationClient(BWebView* webView)
        : m_webView(webView)
    {
    }

    // Sends \a message to \a webView's window and calls the handler with the
    // reply on the main run loop, without blocking it. Also used by
    // UIClientHaiku for the JavaScript dialogs.
    static void askWindow(BWebView*, BMessage&, Function<void(BMessage&)>&&);

private:
    void didStartProvisionalNavigation(WebKit::WebPageProxy&, const WebCore::ResourceRequest&, API::Navigation*, API::Object*) override;
    void didFailProvisionalNavigationWithError(WebKit::WebPageProxy&, WebKit::FrameInfoData&&, API::Navigation*, const WTF::URL&, const WebCore::ResourceError&, API::Object*) override;
    void didCommitNavigation(WebKit::WebPageProxy& page, API::Navigation* navigation, API::Object* userData) override;
    void didReceiveServerRedirectForProvisionalNavigation(WebKit::WebPageProxy& page, API::Navigation* navigation, API::Object* userData) override;
    void didFinishNavigation(WebKit::WebPageProxy& page, API::Navigation* navigation, API::Object* userData) override;
    void didFailNavigationWithError(WebKit::WebPageProxy& page, const WebKit::FrameInfoData& frameInfo, API::Navigation* navigation, const WTF::URL& url, const WebCore::ResourceError& error, API::Object* userData) override;

    void decidePolicyForNavigationAction(WebKit::WebPageProxy&, Ref<API::NavigationAction>&&, Ref<WebKit::WebFramePolicyListenerProxy>&&) override;
    void decidePolicyForNavigationResponse(WebKit::WebPageProxy&, Ref<API::NavigationResponse>&&, Ref<WebKit::WebFramePolicyListenerProxy>&&) override;
#if ENABLE(CONTENT_EXTENSIONS)
    void contentRuleListNotification(WebKit::WebPageProxy&, WTF::URL&&, WebCore::ContentRuleListResults&&) override;
#endif

    void navigationActionDidBecomeDownload(WebKit::WebPageProxy&, API::NavigationAction&, WebKit::DownloadProxy&) override;
    void navigationResponseDidBecomeDownload(WebKit::WebPageProxy&, API::NavigationResponse&, WebKit::DownloadProxy&) override;
    void contextMenuDidCreateDownload(WebKit::WebPageProxy&, WebKit::DownloadProxy&) override;

    void didReceiveAuthenticationChallenge(WebKit::WebPageProxy&, WebKit::AuthenticationChallengeProxy&) override;

    bool processDidTerminate(WebKit::WebPageProxy&, WebKit::ProcessTerminationReason) override;

    void notifyLoadError(WebKit::WebPageProxy&, const WTF::URL&, const WebCore::ResourceError&);

    void didReceiveServerTrustChallenge(WebKit::AuthenticationChallengeProxy&);

    BWebView* m_webView;
};
