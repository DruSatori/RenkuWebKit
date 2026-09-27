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
#include "WebContextMenuProxy.h"
#if ENABLE(CONTEXT_MENUS)

#include "WebContextMenuItem.h"
#include "WebViewBase.h"
#include <memory>
#include <wtf/Vector.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class WebContextMenuItemData;

class WebContextMenuProxyHaiku final : public WebContextMenuProxy {
public:
    static auto create(WebViewBase& view, WebPageProxy& page, FrameInfoData&& frameInfo, ContextMenuContextData&& context, const UserData& userData)
    {
        return adoptRef(*new WebContextMenuProxyHaiku(view, page, WTF::move(frameInfo), WTF::move(context), userData));
    }
    ~WebContextMenuProxyHaiku();

private:
    WebContextMenuProxyHaiku(WebViewBase&, WebPageProxy&, FrameInfoData&&, ContextMenuContextData&&, const UserData&);
    void showContextMenuWithItems(Vector<Ref<WebContextMenuItem>>&&) override;

    class MenuHandler;
    friend class MenuHandler;

    // Called on the WebView's BWindow thread by MenuHandler::MessageReceived.
    void handleItemSelected(const WebContextMenuItemData&);
    void handleTrackingDone();
    // Runs on the WebKit main thread; safe to detach and destroy the handler.
    void finalCleanup();

    WebViewBase& m_view;
    // Items outlive the async menu — each BMenuItem's BMessage holds a raw pointer into one.
    Vector<Ref<WebContextMenuItem>> m_items;
    std::unique_ptr<MenuHandler> m_handler;
    // Keeps the proxy alive during async tracking; cleared in finalCleanup() when the menu closes.
    RefPtr<WebContextMenuProxyHaiku> m_selfDuringMenu;

    String m_openInNewTabLinkURL;
};
} // namespace WebKit
#endif // ENABLE(CONTEXT_MENUS)
