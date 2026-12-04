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
#include "UIClientHaiku.h"

#include "APIPageConfiguration.h"
#include "WebHitTestResultData.h"
#include "WebPageProxy.h"
#include "WebView.h"
#include "WebViewConstants.h"
#include "public/WebPage.h"
#include <WebCore/FloatRect.h>
#include <WebCore/WindowFeatures.h>

#include <Message.h>
#include <String.h>
#include <Window.h>

using namespace WebKit;

void UIClientHaiku::createNewPage(WebPageProxy&, Ref<API::PageConfiguration>&& configuration, Ref<API::NavigationAction>&&, CompletionHandler<void(RefPtr<WebPageProxy>&&)>&& completionHandler)
{
    // The opener's WebProcess waits for the new page, so the view is made
    // here, on the main run loop, as WebKitLegacy made it on the application
    // thread. The window embeds it later, while handling NEW_PAGE_CREATED;
    // the view keeps its notifications until then.
    BWebView* view = new BWebView("web view", configuration.get());
    view->_InstallClients();

    BMessage message(NEW_PAGE_CREATED);
    message.AddPointer("view", view);
    bool modal = false;
    bool resizable = true;
    if (const auto& features = configuration->windowFeatures()) {
        // BWebWindow turns these into the window frame, relative to its own
        // frame, the way WebKitLegacy's ChromeClient did.
        if (features->x)
            message.AddFloat("x", *features->x);
        if (features->y)
            message.AddFloat("y", *features->y);
        if (features->width)
            message.AddFloat("width", *features->width);
        if (features->height)
            message.AddFloat("height", *features->height);
        modal = features->dialog.value_or(false);
        resizable = features->resizable.value_or(true);
        static_cast<UIClientHaiku&>(view->page()->uiClient()).applyWindowFeatures(*features);
    }
    message.AddBool("modal", modal);
    message.AddBool("resizable", resizable);
    message.AddBool("activate", true);
    m_webView->_SendNewPage(message, view);

    completionHandler(RefPtr { view->page() });
}

void UIClientHaiku::applyWindowFeatures(const WebCore::WindowFeatures& features)
{
    // Unset features keep the default (visible). The location bar is part of
    // the tool bars, as in WebKitLegacy.
    if (features.toolBarVisible || features.locationBarVisible) {
        m_toolbarsVisible = features.toolBarVisible.value_or(false) || features.locationBarVisible.value_or(false);
        notifyFlag(TOOLBARS_VISIBILITY, m_toolbarsVisible);
    }
    if (features.menuBarVisible) {
        m_menuBarVisible = *features.menuBarVisible;
        notifyFlag(MENUBAR_VISIBILITY, m_menuBarVisible);
    }
    if (features.statusBarVisible) {
        m_statusBarVisible = *features.statusBarVisible;
        notifyFlag(STATUSBAR_VISIBILITY, m_statusBarVisible);
    }
}

void UIClientHaiku::close(WebPageProxy*)
{
    BMessage message(CLOSE_WINDOW_REQUESTED);
    m_webView->_Notify(message);
}

void UIClientHaiku::mouseDidMoveOverElement(WebPageProxy&, const WebHitTestResultData& data, OptionSet<WebEventModifier>)
{
    m_webView->WebPage()->_LinkHovered(BString(data.absoluteLinkURL.utf8().data()));
}

void UIClientHaiku::toolbarsAreVisible(WebPageProxy&, Function<void(bool)>&& completionHandler)
{
    completionHandler(m_toolbarsVisible);
}

void UIClientHaiku::setToolbarsAreVisible(WebPageProxy&, bool visible)
{
    m_toolbarsVisible = visible;
    notifyFlag(TOOLBARS_VISIBILITY, visible);
}

void UIClientHaiku::menuBarIsVisible(WebPageProxy&, Function<void(bool)>&& completionHandler)
{
    completionHandler(m_menuBarVisible);
}

void UIClientHaiku::setMenuBarIsVisible(WebPageProxy&, bool visible)
{
    m_menuBarVisible = visible;
    notifyFlag(MENUBAR_VISIBILITY, visible);
}

void UIClientHaiku::statusBarIsVisible(WebPageProxy&, Function<void(bool)>&& completionHandler)
{
    completionHandler(m_statusBarVisible);
}

void UIClientHaiku::setStatusBarIsVisible(WebPageProxy&, bool visible)
{
    m_statusBarVisible = visible;
    notifyFlag(STATUSBAR_VISIBILITY, visible);
}

void UIClientHaiku::setIsResizable(WebPageProxy&, bool resizable)
{
    notifyFlag(SET_RESIZABLE, resizable);
}

void UIClientHaiku::setWindowFrame(WebPageProxy&, const WebCore::FloatRect& frame)
{
    BMessage message(RESIZING_REQUESTED);
    message.AddRect("rect", BRect(frame));
    m_webView->_Notify(message);
}

void UIClientHaiku::windowFrame(WebPageProxy&, Function<void(WebCore::FloatRect)>&& completionHandler)
{
    // Never wait for a busy window (the WebProcess is waiting for us);
    // answer with the last frame read instead.
    if (m_webView->LockLooperWithTimeout(0) == B_OK) {
        if (BWindow* window = m_webView->Window())
            m_windowFrame = window->Frame();
        m_webView->UnlockLooper();
    }
    completionHandler(WebCore::FloatRect(m_windowFrame));
}

void UIClientHaiku::notifyFlag(uint32 what, bool flag)
{
    BMessage message(what);
    message.AddBool("flag", flag);
    m_webView->_Notify(message);
}
