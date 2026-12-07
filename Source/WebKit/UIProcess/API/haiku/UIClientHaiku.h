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
#pragma once

#include "APIUIClient.h"

#include <Rect.h>

class BWebView;

namespace WebCore {
struct WindowFeatures;
}

// Window requests of a page (window.open, window.close, resizeTo, bars,
// link hover) as the WebKitLegacy notifications NEW_PAGE_CREATED,
// CLOSE_WINDOW_REQUESTED, RESIZING_REQUESTED, *_VISIBILITY, SET_RESIZABLE
// and SET_STATUS_TEXT; JavaScript dialogs and the beforeunload prompt as
// SHOW_JS_ALERT, SHOW_JS_CONFIRM, SHOW_JS_PROMPT and
// SHOW_BEFORE_UNLOAD_CONFIRM, answered by the window; console messages as
// ADD_CONSOLE_MESSAGE. Runs on the main run loop.
class UIClientHaiku final : public API::UIClient {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(UIClientHaiku);
public:
    explicit UIClientHaiku(BWebView* webView)
        : m_webView(webView)
    {
    }

    // Reports the bars a script asked for in window.open's features.
    void applyWindowFeatures(const WebCore::WindowFeatures&);

private:
    void createNewPage(WebKit::WebPageProxy&, Ref<API::PageConfiguration>&&, Ref<API::NavigationAction>&&, CompletionHandler<void(RefPtr<WebKit::WebPageProxy>&&)>&&) override;
    void close(WebKit::WebPageProxy*) override;

    void mouseDidMoveOverElement(WebKit::WebPageProxy&, const WebKit::WebHitTestResultData&, OptionSet<WebKit::WebEventModifier>) override;

    void toolbarsAreVisible(WebKit::WebPageProxy&, Function<void(bool)>&&) override;
    void setToolbarsAreVisible(WebKit::WebPageProxy&, bool) override;
    void menuBarIsVisible(WebKit::WebPageProxy&, Function<void(bool)>&&) override;
    void setMenuBarIsVisible(WebKit::WebPageProxy&, bool) override;
    void statusBarIsVisible(WebKit::WebPageProxy&, Function<void(bool)>&&) override;
    void setStatusBarIsVisible(WebKit::WebPageProxy&, bool) override;
    void setIsResizable(WebKit::WebPageProxy&, bool) override;

    void setWindowFrame(WebKit::WebPageProxy&, const WebCore::FloatRect&) override;
    void windowFrame(WebKit::WebPageProxy&, Function<void(std::optional<WebCore::FloatRect>)>&&) override;

    void runJavaScriptAlert(WebKit::WebPageProxy&, const WTF::String&, WebKit::WebFrameProxy*, WebKit::FrameInfoData&&, Function<void()>&&) override;
    void runJavaScriptConfirm(WebKit::WebPageProxy&, const WTF::String&, WebKit::WebFrameProxy*, WebKit::FrameInfoData&&, Function<void(bool)>&&) override;
    void runJavaScriptPrompt(WebKit::WebPageProxy&, const WTF::String&, const WTF::String&, WebKit::WebFrameProxy*, WebKit::FrameInfoData&&, Function<void(const WTF::String&)>&&) override;
    bool canRunBeforeUnloadConfirmPanel() const override { return true; }
    void runBeforeUnloadConfirmPanel(WebKit::WebPageProxy&, WTF::String&&, WebKit::WebFrameProxy*, WebKit::FrameInfoData&&, Function<void(bool)>&&) override;

    void addMessageToConsole(WebKit::WebPageProxy&, WTF::String&& message, unsigned lineNumber, unsigned columnNumber, WTF::String&& sourceID) override;

    void notifyFlag(uint32 what, bool flag);

    BWebView* m_webView;
    bool m_toolbarsVisible { true };
    bool m_menuBarVisible { true };
    bool m_statusBarVisible { true };
    // Last window frame read; used while the window is busy.
    BRect m_windowFrame;
};
