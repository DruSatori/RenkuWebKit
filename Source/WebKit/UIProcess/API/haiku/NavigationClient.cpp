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

#include "WebFrameProxy.h"

#include "APIError.h"
#include "APIFrameInfo.h"
#include "APINavigation.h"
#include "APINavigationAction.h"
#include "APINavigationResponse.h"
#include "APIObject.h"
#include "APIWebsitePolicies.h"
#include "AuthenticationChallengeDisposition.h"
#include "AuthenticationChallengeProxy.h"
#include "AuthenticationDecisionListener.h"
#include "DownloadClientHaiku.h"
#include "DownloadProxy.h"
#include "PageLoadState.h"
#include "WebBackForwardList.h"
#include "WebBackForwardListItem.h"
#include "WebFramePolicyListenerProxy.h"
#include "WebPageProxy.h"
#include "WebView.h"
#include "WebViewConstants.h"
#include "public/WebPage.h"

#include <WebCore/AuthenticationChallenge.h>
#include <WebCore/CertificateInfo.h>
#include <WebCore/ContentRuleListResults.h>
#include <WebCore/DocumentLoader.h>
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/ResourceResponse.h>
#include <wtf/HashMap.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Threading.h>
#include <wtf/text/StringBuilder.h>

#include <Autolock.h>
#include <Looper.h>
#include <Message.h>
#include <String.h>

#include <time.h>

using namespace WebKit;
using WebCore::Credential;
using WebCore::CredentialPersistence;
using WebCore::ProtectionSpace;

// Notifications use the WebKitLegacy message ids and keys (WebViewConstants.h)
// so BWebWindow dispatches them to the same hooks.

static BString toBString(const WTF::String& string)
{
    return BString(makeUTF8CString(string).legacyCStringPointer());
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
    if (RefPtr frame = WebFrameProxy::webFrame(frameInfo.frameID); frame && frame->isMainFrame())
        notifyLoadError(page, url, error);
}

void NavigationClient::didFailNavigationWithError(WebPageProxy& page, const WebKit::FrameInfoData& frameInfo, API::Navigation*, const WTF::URL& url, const WebCore::ResourceError& error, API::Object*)
{
    if (RefPtr frame = WebFrameProxy::webFrame(frameInfo.frameID); frame && frame->isMainFrame())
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

// Tells the window; returns false so WebKit's own reload policy still applies
// (see WEB_PROCESS_TERMINATED).
bool NavigationClient::processDidTerminate(WebPageProxy& page, ProcessTerminationReason reason)
{
    int32 code = WEB_PROCESS_TERMINATED_OTHER;
    switch (reason) {
    case ProcessTerminationReason::Crash:
    case ProcessTerminationReason::NonMainFrameWebContentProcessCrash:
        code = WEB_PROCESS_CRASHED;
        break;
    case ProcessTerminationReason::ExceededMemoryLimit:
        code = WEB_PROCESS_EXCEEDED_MEMORY_LIMIT;
        break;
    case ProcessTerminationReason::RequestedByClient:
        code = WEB_PROCESS_TERMINATED_BY_CLIENT;
        break;
    default:
        break;
    }

    // The page load state is already reset; the back/forward item is what
    // reload() brings back. Without one (the first load crashed), report the
    // URL that was requested.
    BMessage message(WEB_PROCESS_TERMINATED);
    message.AddInt32("reason", code);
    if (RefPtr item = page.backForwardList().currentItem()) {
        message.AddString("url", toBString(item->url()));
        message.AddString("title", toBString(item->title()));
        message.AddBool("reloadable", true);
    } else {
        BAutolock lock(m_webView->fStateLock);
        message.AddString("url", m_webView->fRequestedURL);
        message.AddBool("reloadable", false);
    }
    m_webView->_Notify(message);
    return false;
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

        // A page of a host BWebPage::SetContentBlockingExceptions() named
        // loads without content rule lists.
        if (BWebPage::_ContentBlockingDisabled(action->request().url())) {
            Ref<API::WebsitePolicies> policies = API::WebsitePolicies::create();
            policies->setContentExtensionEnablement({ WebCore::ContentExtensionDefaultEnablement::Disabled, { } });
            listener->use(policies.ptr());
            return;
        }
    }
    listener->use();
}

#if ENABLE(CONTENT_EXTENSIONS)
void NavigationClient::contentRuleListNotification(WebPageProxy&, URL&& url, WebCore::ContentRuleListResults&& results)
{
    // One message per blocked load, so the application can count them.
    if (!results.summary.blockedLoad)
        return;
    BMessage message(CONTENT_BLOCKED);
    message.AddString("url", toBString(url.string()));
    m_webView->_Notify(message);
}
#endif

void NavigationClient::decidePolicyForNavigationResponse(WebPageProxy&, Ref<API::NavigationResponse>&& navigationResponse, Ref<WebFramePolicyListenerProxy>&& listener)
{
    if (!navigationResponse->response().isAttachment() && navigationResponse->canShowMIMEType()) {
        listener->use();
        return;
    }

    // Only a main-frame navigation becomes a download: a hidden ad or
    // tracker frame's response is dropped, as in Safari and WebKitGTK. A
    // local file is never copied to the downloads folder (WebKitLegacy
    // did the same); a missing one arrives as application/octet-stream.
    if (navigationResponse->frame().isMainFrame() && !navigationResponse->response().url().protocolIsFile())
        listener->download();
    else
        listener->ignore();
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

// #pragma mark - Authentication

void NavigationClient::didReceiveAuthenticationChallenge(WebPageProxy&, AuthenticationChallengeProxy& challenge)
{
    const auto& space = challenge.core().protectionSpace();
    switch (space.authenticationScheme()) {
    case ProtectionSpace::AuthenticationScheme::ServerTrustEvaluationRequested:
        didReceiveServerTrustChallenge(challenge);
        return;
    case ProtectionSpace::AuthenticationScheme::ClientCertificateRequested:
        // Not supported, as in WebKitLegacy.
        challenge.listener().completeChallenge(AuthenticationChallengeDisposition::PerformDefaultHandling);
        return;
    default:
        break;
    }

    // Same text as WebKitLegacy: WebPositive uses it as the key of its
    // remembered credentials.
    StringBuilder text;
    text.append("Host \""_s, space.host(), "\" requests authentication for realm \""_s, space.realm(), "\"\nAuthentication Scheme: "_s);
    switch (space.authenticationScheme()) {
    case ProtectionSpace::AuthenticationScheme::HTTPBasic:
        text.append("Basic (data will be sent as plain text)"_s);
        break;
    case ProtectionSpace::AuthenticationScheme::HTTPDigest:
        text.append("Digest (data will not be sent plain text)"_s);
        break;
    default:
        text.append("Unknown (possibly plaintext)"_s);
        break;
    }

    const auto& proposed = challenge.core().proposedCredential();
    BMessage message(AUTHENTICATION_CHALLENGE);
    message.AddString("text", toBString(text.toString()));
    message.AddString("user", toBString(proposed.user()));
    message.AddString("password", toBString(proposed.password()));
    message.AddUInt32("failureCount", challenge.core().previousFailureCount());

    askWindow(m_webView, message, [challenge = Ref { challenge }](BMessage& reply) {
        // A cancelled panel, or an empty user and password, continue without
        // a credential: curl shows the server's own 401/407 page. (Cancel
        // would end in a "Load request cancelled" alert: Haiku's
        // cancelledError() is not marked as a cancellation.)
        BString user;
        BString password;
        reply.FindString("user", &user);
        reply.FindString("password", &password);
        bool remember = false;
        reply.FindBool("rememberCredentials", &remember);
        challenge->listener().completeChallenge(AuthenticationChallengeDisposition::UseCredential,
            Credential(String::fromUTF8(user.String()), String::fromUTF8(password.String()),
                remember ? CredentialPersistence::Permanent : CredentialPersistence::ForSession));
    });
}

// Main run loop only. The certificate the user accepted per host, for the
// life of the process (the curl NetworkProcess cannot remember it:
// allowSpecificHTTPSCertificateForHost is not implemented there).
static HashMap<String, WebCore::CertificateInfo>& acceptedCertificates()
{
    static NeverDestroyed<HashMap<String, WebCore::CertificateInfo>> certificates;
    return certificates;
}

// Main run loop only. Server-trust challenges per host waiting for the
// answer to the one alert shown for that host (curl does not coalesce them).
static HashMap<String, Vector<Ref<AuthenticationChallengeProxy>>>& pendingTrustChallenges()
{
    static NeverDestroyed<HashMap<String, Vector<Ref<AuthenticationChallengeProxy>>>> challenges;
    return challenges;
}

static void completeServerTrust(AuthenticationChallengeProxy& challenge, bool trust)
{
    if (!trust) {
        challenge.listener().completeChallenge(AuthenticationChallengeDisposition::Cancel);
        return;
    }
    // curl only continues with a non-empty credential; it does not use it
    // (it restarts the load without certificate checks).
    challenge.listener().completeChallenge(AuthenticationChallengeDisposition::UseCredential,
        Credential("trust"_s, emptyString(), CredentialPersistence::None));
}

static String formatTime(Seconds time)
{
    time_t seconds = time.seconds();
    struct tm parts;
    char buffer[32];
    if (!gmtime_r(&seconds, &parts) || !strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M UTC", &parts))
        return "?"_s;
    return String::fromLatin1(buffer);
}

void NavigationClient::didReceiveServerTrustChallenge(AuthenticationChallengeProxy& challenge)
{
    const auto& space = challenge.core().protectionSpace();
    const auto& certificate = space.certificateInfo();
    String host = space.host();

    auto accepted = acceptedCertificates().find(host);
    if (accepted != acceptedCertificates().end() && accepted->value == certificate) {
        completeServerTrust(challenge, true);
        return;
    }

    auto pending = pendingTrustChallenges().add(host, Vector<Ref<AuthenticationChallengeProxy>> { });
    pending.iterator->value.append(Ref { challenge });
    if (!pending.isNewEntry)
        return;

    // WebKitLegacy's text, plus what the certificate says about itself.
    WTF::URL url = challenge.core().error().failingURL();
    StringBuilder text;
    text.append("The SSL certificate received from "_s, url.isEmpty() ? host : url.string(),
        " could not be authenticated for the following reason: "_s, certificate.verificationErrorDescription(),
        ".\n\nThe secure connection to the website may be compromised, make sure to not send any sensitive information."_s);
    if (auto summary = certificate.summary()) {
        text.append("\n\nCertificate issued to: "_s, summary->subject);
        if (!summary->dnsNames.isEmpty() || !summary->ipAddresses.isEmpty()) {
            text.append("\nNames:"_s);
            for (const auto& name : summary->dnsNames)
                text.append(' ', name);
            for (const auto& address : summary->ipAddresses)
                text.append(' ', address);
        }
        text.append("\nValid from "_s, formatTime(summary->validFrom), " until "_s, formatTime(summary->validUntil));
    }

    BMessage message(SSL_CERT_ERROR);
    message.AddString("text", toBString(text.toString()));
    message.AddString("url", toBString(url.string()));

    askWindow(m_webView, message, [host, certificate](BMessage& reply) {
        bool trust = false;
        reply.FindBool("continue", &trust);
        if (trust)
            acceptedCertificates().set(host, certificate);
        for (auto& challenge : pendingTrustChallenges().take(host))
            completeServerTrust(challenge, trust);
    });
}

// Sends \a message to the window and calls \a handler with the reply on the
// main run loop. A helper thread waits for the reply, so the window's hook
// may run a modal panel while the engine goes on. Without a window the reply
// is empty (B_NO_REPLY), so the handler always runs.
void NavigationClient::askWindow(BWebView* webView, BMessage& message, Function<void(BMessage&)>&& handler)
{
    if (webView->fClosed || !webView->fHasListener) {
        BMessage noReply(B_NO_REPLY);
        handler(noReply);
        return;
    }
    message.AddPointer("view", webView);
    Thread::create("BWebView ask window"_s, [window = webView->fListener, message, view = RefPtr { webView }, handler = WTF::move(handler)]() mutable {
        BMessage reply;
        if (window.SendMessage(&message, &reply) != B_OK)
            reply.what = B_NO_REPLY;
        callOnMainRunLoop([reply = WTF::move(reply), view = WTF::move(view), handler = WTF::move(handler)]() mutable {
            handler(reply);
        });
    })->detach();
}
