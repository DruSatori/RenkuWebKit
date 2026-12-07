/*
 * Copyright (C) 2026 Haiku, Inc. All rights reserved.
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
#include "WebInspectorUIProxy.h"

#include "APINavigationAction.h"
#include "APINavigationClient.h"
#include "APIPageConfiguration.h"
#include "PageClientImplHaiku.h"
#include "WebFramePolicyListenerProxy.h"
#include "WebFrameProxy.h"
#include "WebInspectorUtilities.h"
#include "WebInspectorResourcesHaiku.h"
#include "WebPageGroup.h"
#include "WebPageProxy.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "WebViewBase.h"
#include "WebViewConstants.h"
#include <WebCore/CertificateInfo.h>
#include <WebCore/FloatRect.h>
#include <WebCore/InspectorDebuggableType.h>
#include <WebCore/InspectorFrontendClient.h>
#include <WebCore/NotImplemented.h>

#include <GroupLayout.h>
#include <Message.h>
#include <View.h>
#include <Window.h>

#include <wtf/FileSystem.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Ref.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/WTFString.h>
#include <wtf/unicode/CharacterNames.h>

namespace WebKit {

namespace {

class InspectorWindow : public BWindow {
public:
    InspectorWindow(WebInspectorUIProxy& proxy, const BRect& frame)
        : BWindow(frame, "Web Inspector", B_TITLED_WINDOW,
            B_AUTO_UPDATE_SIZE_LIMITS | B_ASYNCHRONOUS_CONTROLS)
        , m_proxy(proxy)
    {
        SetLayout(new BGroupLayout(B_VERTICAL));
    }

    bool QuitRequested() override
    {
        if (m_closing)
            return true;
        m_closing = true;
        if (!IsHidden())
            Hide();
        RunLoop::mainSingleton().dispatch([proxy = Ref { m_proxy }] {
            proxy->close();
        });
        return false;
    }

    bool isClosing() const { return m_closing; }
    void setClosing() { m_closing = true; }

private:
    WebInspectorUIProxy& m_proxy;
    bool m_closing { false };
};

class HaikuInspectorNavigationClient final : public API::NavigationClient {
public:
    explicit HaikuInspectorNavigationClient(WebInspectorUIProxy& proxy)
        : m_proxy(proxy)
    {
    }

    void decidePolicyForNavigationAction(WebPageProxy&, Ref<API::NavigationAction>&& action,
        Ref<WebFramePolicyListenerProxy>&& listener) override
    {
        // Subframes inside the inspector frontend are allowed to navigate freely.
        if (action->targetFrame() && !action->targetFrame()->isMainFrame()) {
            listener->use({ });
            return;
        }

        // Allow loading the inspector frontend itself.
        if (WebInspectorUIProxy::isMainOrTestInspectorPage(action->request().url())) {
            listener->use({ });
            return;
        }

        // Anything else that tries to load in the inspector main frame is
        // redirected back to the inspected page (e.g. external link clicks).
        listener->ignore();
        if (RefPtr inspected = m_proxy.inspectedPage()) {
            auto request = action->request();
            inspected->loadRequest(std::move(request));
        }
    }

    bool processDidTerminate(WebPageProxy&, ProcessTerminationReason reason) override
    {
        if (reason == ProcessTerminationReason::Crash)
            m_proxy.closeForCrash();
        return true;
    }

private:
    WebInspectorUIProxy& m_proxy;
};

} // namespace

RefPtr<WebPageProxy> WebInspectorUIProxy::platformCreateFrontendPage()
{
    ASSERT(m_inspectedPage);
    ASSERT(!m_inspectorHaikuWindow);
    ASSERT(!m_inspectorHaikuHostView);
    ASSERT(!m_inspectorHaikuView);

    Ref preferences = WebPreferences::create(String(), "WebKit2."_s, "WebKit2."_s);
#if ENABLE(DEVELOPER_MODE)
    preferences->setDeveloperExtrasEnabled(true);
    preferences->setLogsPageMessagesToSystemConsoleEnabled(true);
#endif
    preferences->setAllowTopNavigationToDataURLs(true);
    preferences->setAllowFileAccessFromFileURLs(true);
    preferences->setAllowUniversalAccessFromFileURLs(true);
    preferences->setJavaScriptRuntimeFlags({ });
    if (m_underTest)
        preferences->setHiddenPageDOMTimerThrottlingEnabled(false);

    Ref inspectedPagePreferences = protect(inspectedPage())->preferences();
    preferences->setAcceleratedCompositingEnabled(inspectedPagePreferences->acceleratedCompositingEnabled());
    preferences->setForceCompositingMode(inspectedPagePreferences->forceCompositingMode());
    preferences->setThreadedScrollingEnabled(inspectedPagePreferences->threadedScrollingEnabled());

    auto pageGroup = WebPageGroup::create(WebKit::defaultInspectorPageGroupIdentifierForPage(protect(inspectedPage()).get()));
    auto& processPool = WebKit::defaultInspectorProcessPool(inspectionLevel());

    auto configuration = API::PageConfiguration::create();
    configuration->setProcessPool(&processPool);
    configuration->setPreferences(preferences.ptr());
    configuration->setPageGroup(pageGroup.ptr());
    // Without this the engine's default data store is created for the
    // inspector, a second store over the same per-app directories.
    configuration->setWebsiteDataStore(&protect(inspectedPage())->websiteDataStore());

    BView* hostView = nullptr;
    if (auto* client = protect(inspectedPage())->pageClient())
        hostView = static_cast<PageClientImpl*>(client)->inspectorHostView();

    RefPtr<WebViewBase> view;

    if (hostView) {
        BWindow* hostWindow = nullptr;
        if (hostView->LockLooper()) {
            hostWindow = hostView->Window();
            hostView->UnlockLooper();
        }
        if (!hostWindow) {
            // Host view not attached to a window yet — cannot dock.
            return nullptr;
        }

        view = adoptRef(new BWebView("WebInspector", configuration.get()));

        if (hostWindow->Lock()) {
            hostView->AddChild(view.get());
            hostWindow->Unlock();
        }

        m_inspectorHaikuHostView = hostView;
        m_inspectorHaikuView = view;
    }
    // Dedicated window for WebInspector 
    else {
        BRect frame(100, 100,
            100 + static_cast<float>(initialWindowWidth),
            100 + static_cast<float>(initialWindowHeight));
        auto* window = new InspectorWindow(*this, frame);

        view = adoptRef(new BWebView("WebInspector", configuration.get()));

        if (window->Lock()) {
            window->AddChild(view.get());
            window->Unlock();
        }

        m_inspectorHaikuWindow = window;
        m_inspectorHaikuView = view;
    }

    Ref page = *view->page();
    page->setNavigationClient(makeUniqueRef<HaikuInspectorNavigationClient>(*this));

    // The frontend loads from a file:// URL under inspectorBaseDirectory().
    auto baseURL = makeString("file://"_s, inspectorBaseDirectory(), "/"_s);
    page->legacyMainFrameProcess().assumeReadAccessToBaseURL(page.get(), baseURL, [] { });

    return page;
}

void WebInspectorUIProxy::platformCreateFrontendWindow()
{
    if (m_inspectorHaikuHostView) {
        // Embedded mode: ask the embedder BWindow to reveal its inspector pane.
        BWindow* hostWindow = nullptr;
        if (m_inspectorHaikuHostView->LockLooper()) {
            hostWindow = m_inspectorHaikuHostView->Window();
            m_inspectorHaikuHostView->UnlockLooper();
        }
        if (hostWindow)
            hostWindow->PostMessage(INSPECTOR_PANE_SHOW);
        return;
    }

    if (!m_inspectorHaikuWindow)
        return;
    if (m_inspectorHaikuWindow->Lock()) {
        if (m_inspectorHaikuWindow->IsHidden())
            m_inspectorHaikuWindow->Show();
        m_inspectorHaikuWindow->Activate(true);
        m_inspectorHaikuWindow->Unlock();
    }
}

void WebInspectorUIProxy::platformCloseFrontendPageAndWindow()
{
    if (m_inspectorHaikuHostView) {
        BWindow* hostWindow = nullptr;
        if (m_inspectorHaikuHostView->LockLooper()) {
            hostWindow = m_inspectorHaikuHostView->Window();
            m_inspectorHaikuHostView->UnlockLooper();
        }

        if (m_inspectorHaikuView) {
            if (hostWindow && hostWindow->Lock()) {
                if (m_inspectorHaikuView->Window())
                    m_inspectorHaikuView->RemoveSelf();
                hostWindow->Unlock();
            }
            m_inspectorHaikuView->close();
            m_inspectorHaikuView = nullptr;
        }

        if (hostWindow)
            hostWindow->PostMessage(INSPECTOR_PANE_HIDE);
        m_inspectorHaikuHostView = nullptr;
        return;
    }

    auto* window = static_cast<InspectorWindow*>(m_inspectorHaikuWindow);

    if (m_inspectorHaikuView) {
        if (window && window->Lock()) {
            if (m_inspectorHaikuView->Window())
                m_inspectorHaikuView->RemoveSelf();
            window->Unlock();
        }
        m_inspectorHaikuView->close();
        m_inspectorHaikuView = nullptr;
    }

    if (window && window->Lock()) {
        window->setClosing();
        window->Quit();
    }
    m_inspectorHaikuWindow = nullptr;
}

void WebInspectorUIProxy::platformDidCloseForCrash()
{
}

void WebInspectorUIProxy::platformInvalidate()
{
}

void WebInspectorUIProxy::platformResetState()
{
}

void WebInspectorUIProxy::platformBringToFront()
{
    if (!m_inspectorHaikuWindow)
        return;
    if (m_inspectorHaikuWindow->Lock()) {
        if (m_inspectorHaikuWindow->IsHidden())
            m_inspectorHaikuWindow->Show();
        m_inspectorHaikuWindow->Activate(true);
        m_inspectorHaikuWindow->Unlock();
    }
}

void WebInspectorUIProxy::platformBringInspectedPageToFront()
{
    notImplemented();
}

void WebInspectorUIProxy::platformHide()
{
    if (!m_inspectorHaikuWindow)
        return;
    if (m_inspectorHaikuWindow->Lock()) {
        if (!m_inspectorHaikuWindow->IsHidden())
            m_inspectorHaikuWindow->Hide();
        m_inspectorHaikuWindow->Unlock();
    }
}

bool WebInspectorUIProxy::platformIsFront()
{
    if (!m_inspectorHaikuWindow)
        return false;
    bool front = false;
    if (m_inspectorHaikuWindow->Lock()) {
        front = m_isVisible && m_inspectorHaikuWindow->IsActive();
        m_inspectorHaikuWindow->Unlock();
    }
    return front;
}

void WebInspectorUIProxy::platformSetForcedAppearance(WebCore::InspectorFrontendClient::Appearance)
{
    notImplemented();
}

void WebInspectorUIProxy::platformRevealFileExternally(const String&)
{
    notImplemented();
}

void WebInspectorUIProxy::platformInspectedURLChanged(const String& url)
{
    m_inspectedURLString = url;
    if (!m_inspectorHaikuWindow)
        return;
    auto title = makeString("Web Inspector "_s, emDash, ' ', url);
    if (m_inspectorHaikuWindow->Lock()) {
        m_inspectorHaikuWindow->SetTitle(makeUTF8CString(title).legacyCStringPointer());
        m_inspectorHaikuWindow->Unlock();
    }
}

void WebInspectorUIProxy::platformShowCertificate(const WebCore::CertificateInfo&)
{
    notImplemented();
}

void WebInspectorUIProxy::platformSave(WebCore::InspectorFrontendClient::SaveMode, Vector<WebCore::InspectorFrontendClient::SaveData>&&, bool)
{
    notImplemented();
}

void WebInspectorUIProxy::platformLoad(const String&, CompletionHandler<void(const String&)>&& completionHandler)
{
    notImplemented();
    completionHandler(nullString());
}

void WebInspectorUIProxy::platformPickColorFromScreen(CompletionHandler<void(const std::optional<WebCore::Color>&)>&& completionHandler)
{
    notImplemented();
    completionHandler({ });
}

bool WebInspectorUIProxy::platformCanAttach(bool)
{
    if (RefPtr inspectedPage = m_inspectedPage.get()) {
        if (auto* client = inspectedPage->pageClient())
            return !!static_cast<PageClientImpl*>(client)->inspectorHostView();
    }
    return false;
}

void WebInspectorUIProxy::platformAttach()
{
    if (!m_inspectorHaikuHostView)
        return;

    BWindow* hostWindow = nullptr;
    if (m_inspectorHaikuHostView->LockLooper()) {
        hostWindow = m_inspectorHaikuHostView->Window();
        m_inspectorHaikuHostView->UnlockLooper();
    }
    if (hostWindow)
        hostWindow->PostMessage(INSPECTOR_PANE_SHOW);
}

void WebInspectorUIProxy::platformDetach()
{
    if (!m_inspectorHaikuHostView)
        return;

    BWindow* hostWindow = nullptr;
    if (m_inspectorHaikuHostView->LockLooper()) {
        hostWindow = m_inspectorHaikuHostView->Window();
        m_inspectorHaikuHostView->UnlockLooper();
    }
    if (hostWindow)
        hostWindow->PostMessage(INSPECTOR_PANE_HIDE);
}

void WebInspectorUIProxy::platformSetAttachedWindowHeight(unsigned)
{
    // The embedder BSplitView drives the pane size; ignore frontend hints.
}

void WebInspectorUIProxy::platformSetAttachedWindowWidth(unsigned)
{
    // The embedder BSplitView drives the pane size; ignore frontend hints.
}

void WebInspectorUIProxy::platformSetSheetRect(const WebCore::FloatRect&)
{
    notImplemented();
}

void WebInspectorUIProxy::platformStartWindowDrag()
{
    notImplemented();
}

void WebInspectorUIProxy::platformAttachAvailabilityChanged(bool)
{
}

String WebInspectorUIProxy::inspectorPageURL()
{
    auto url = makeString("file://"_s, inspectorBaseDirectory(), "/Main.html"_s);
    return url;
}

String WebInspectorUIProxy::inspectorTestPageURL()
{
    return makeString("file://"_s, inspectorBaseDirectory(), "/Test.html"_s);
}

DebuggableInfoData WebInspectorUIProxy::infoForLocalDebuggable()
{
    auto data = DebuggableInfoData::empty();
    data.debuggableType = Inspector::DebuggableType::WebPage;
    return data;
}

// The frontend loads Main.html over file:// right after platformCreateFrontendPage().
// The access granted there by assumeReadAccessToBaseURL() completes asynchronously
// (a network process round trip), so the load could reach
// WebPageProxy::maybeInitializeSandboxExtensionHandle() first and hit its
// "inspector resources have assumed access" RELEASE_ASSERT. Make the access static.
const MemoryCompactLookupOnlyRobinHoodHashSet<String>& WebProcessProxy::platformPathsWithAssumedReadAccess()
{
    static NeverDestroyed<MemoryCompactLookupOnlyRobinHoodHashSet<String>> paths(std::initializer_list<String> {
        makeString(inspectorBaseDirectory(), '/')
    });
    return paths;
}

} // namespace WebKit
