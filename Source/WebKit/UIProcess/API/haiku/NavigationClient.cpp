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
#include "NavigationClient.h"

#include "APIError.h"
#include "APIFrameInfo.h"
#include "APINavigation.h"
#include "APINavigationAction.h"
#include "APINavigationResponse.h"
#include "APIObject.h"
#include "DownloadClientHaiku.h"
#include "DownloadProxy.h"
#include "PageLoadState.h"
#include "WebFramePolicyListenerProxy.h"
#include "WebPageProxy.h"
#include "WebView.h"
#include "WebViewConstants.h"

#include <WebCore/ResourceError.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/ResourceResponse.h>

#include <Autolock.h>
#include <Looper.h>
#include <Message.h>
#include <String.h>

using namespace WebKit;

// Notifications use the WebKitLegacy message ids and keys (WebViewConstants.h)
// so BWebWindow dispatches them to the same hooks.

static BString toBString(const WTF::String& string)
{
    return BString(string.utf8().data());
}

void NavigationClient::didStartProvisionalNavigation(WebPageProxy&, const WebCore::ResourceRequest& request, API::Navigation*, API::Object*)
{
    BString url = toBString(request.url().string());
    {
        BAutolock lock(m_webView->fStateLock);
        m_webView->fRequestedURL = url;
    }

    BMessage message(LOAD_NEGOTIATING);
    message.AddString("url", url);
    m_webView->_Notify(message);
}

void NavigationClient::didReceiveServerRedirectForProvisionalNavigation(WebPageProxy& page, API::Navigation*, API::Object*)
{
    // WebKitLegacy only reported the final URL at commit; report the redirect
    // target right away so the URL bar follows it.
    BMessage message(LOAD_NEGOTIATING);
    message.AddString("url", toBString(page.pageLoadState().provisionalURL().string()));
    m_webView->_Notify(message);
}

void NavigationClient::didCommitNavigation(WebPageProxy& page, API::Navigation* navigation, API::Object*)
{
    m_webView->_UpdateCachedState();
    BString url = toBString(page.pageLoadState().url().string());

    BMessage message(LOAD_COMMITTED);
    message.AddString("url", url);
    m_webView->_Notify(message);

    // Like WebKitLegacy, only new loads go into the history, not reloads or
    // back/forward.
    if (navigation && (navigation->reloadItem() || navigation->backForwardFrameLoadType()))
        return;
    BMessage history(UPDATE_HISTORY);
    history.AddString("url", url);
    m_webView->_Notify(history);
}

void NavigationClient::didFinishNavigation(WebPageProxy& page, API::Navigation*, API::Object*)
{
    // WebKitLegacy reported "finished" with LOAD_DOC_COMPLETED (DOM ready);
    // BWebWindow maps it to LoadFinished().
    BMessage message(LOAD_DOC_COMPLETED);
    message.AddString("url", toBString(page.pageLoadState().url().string()));
    m_webView->_Notify(message);
}

void NavigationClient::didFailProvisionalNavigationWithError(WebPageProxy& page, FrameInfoData&& frameInfo, API::Navigation*, const WTF::URL& url, const WebCore::ResourceError& error, API::Object*)
{
    if (frameInfo.isMainFrame)
        notifyLoadError(page, url, error);
}

void NavigationClient::didFailNavigationWithError(WebPageProxy& page, const WebKit::FrameInfoData& frameInfo, API::Navigation*, const WTF::URL& url, const WebCore::ResourceError& error, API::Object*)
{
    if (frameInfo.isMainFrame)
        notifyLoadError(page, url, error);
}

void NavigationClient::notifyLoadError(WebPageProxy& page, const WTF::URL& url, const WebCore::ResourceError& error)
{
    // Not errors for the user, as in WebKitLegacy: cancellations (Stop, or a
    // new navigation replacing this one; BWebView::StopLoading() reports the
    // former) and navigations that became downloads.
    if (error.isCancellation()
        || (error.domain() == API::Error::webKitPolicyErrorDomain()
            && error.errorCode() == API::Error::Policy::FrameLoadInterruptedByPolicyChange))
        return;

    WTF::URL failedURL = error.failingURL().isEmpty() ? url : error.failingURL();
    if (failedURL.isEmpty())
        failedURL = page.pageLoadState().activeURL();
    BString failingURL = toBString(failedURL.string());

    BMessage failed(LOAD_FAILED);
    failed.AddString("url", failingURL);
    m_webView->_Notify(failed);

    BString description = toBString(error.localizedDescription());
    if (description.IsEmpty())
        description.SetToFormat("%s error %d", toBString(error.domain()).String(), error.errorCode());

    BMessage documentError(MAIN_DOCUMENT_ERROR);
    documentError.AddString("url", failingURL);
    documentError.AddString("error", description);
    m_webView->_Notify(documentError);
}

void NavigationClient::decidePolicyForNavigationAction(WebPageProxy&, Ref<API::NavigationAction>&& action, Ref<WebFramePolicyListenerProxy>&& listener)
{
    BString url = toBString(action->request().url().string());

    // As in WebKitLegacy, a middle click on a link asks for a new window or
    // tab instead of navigating; so does a Command click (B_COMMAND_KEY
    // arrives as AltKey, see WebEventFactory). Shift selects the new tab
    // ("primary").
    auto modifiers = action->modifiers();
    if (action->navigationType() == WebCore::NavigationType::LinkClicked
        && (action->mouseButton() == WebMouseEventButton::Middle
            || (action->mouseButton() == WebMouseEventButton::Left
                && modifiers.contains(WebEventModifier::AltKey)))) {
        BMessage message(NEW_WINDOW_REQUESTED);
        message.AddString("url", url);
        message.AddBool("primary", modifiers.contains(WebEventModifier::ShiftKey));
        m_webView->_Notify(message);
        listener->ignore();
        return;
    }

    if (action->targetFrame() && action->targetFrame()->isMainFrame()) {
        BMessage message(NAVIGATION_REQUESTED);
        message.AddString("url", url);
        m_webView->_Notify(message);
    }
    listener->use();
}

void NavigationClient::decidePolicyForNavigationResponse(WebPageProxy&, Ref<API::NavigationResponse>&& navigationResponse, Ref<WebFramePolicyListenerProxy>&& listener)
{
    if (navigationResponse->response().isAttachment()) {
        listener->download();
        return;
    }

    if (navigationResponse->canShowMIMEType())
        listener->use();
    else
        listener->download();
}

void NavigationClient::navigationActionDidBecomeDownload(WebPageProxy&, API::NavigationAction&, DownloadProxy& download)
{
    download.setClient(DownloadClientHaiku::create());
}

void NavigationClient::navigationResponseDidBecomeDownload(WebPageProxy&, API::NavigationResponse&, DownloadProxy& download)
{
    download.setClient(DownloadClientHaiku::create());
}

void NavigationClient::contextMenuDidCreateDownload(WebPageProxy&, DownloadProxy& download)
{
    download.setClient(DownloadClientHaiku::create());
}
