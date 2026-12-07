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
#include "WebContextMenuProxyHaiku.h"

#include "WebContextMenuItem.h"
#include "WebContextMenuItemData.h"
#include "WebPageProxy.h"
#include "WebViewBase.h"
#include "WebViewConstants.h"

#include <WebCore/ContextMenuItem.h>

#include <Handler.h>
#include <Looper.h>
#include <Menu.h>
#include <MenuItem.h>
#include <Message.h>
#include <Messenger.h>
#include <PopUpMenu.h>
#include <SeparatorItem.h>
#include <Window.h>

#include <wtf/MainThread.h>

#if ENABLE(CONTEXT_MENUS)

namespace WebKit {
using namespace WebCore;

namespace {

constexpr uint32 kMsgContextMenuItemSelected = 'CtMs';
constexpr uint32 kMsgContextMenuTrackingDone = 'CtMd';
constexpr const char* kFieldItemDataPointer = "item_data";

// Custom action tag for the embedder-injected "Open Link in New Tab" item.
const auto kActionOpenLinkInNewTab =
    static_cast<WebCore::ContextMenuAction>(WebCore::ContextMenuItemBaseApplicationTag + 1);

class ContextPopUpMenu : public BPopUpMenu {
public:
    explicit ContextPopUpMenu(const BMessenger& doneMessenger)
        : BPopUpMenu("contextmenu", false, false)
        , m_doneMessenger(doneMessenger)
    {
        // Let the menu delete itself when async tracking ends.
        SetAsyncAutoDestruct(true);
    }

    void DetachedFromWindow() override
    {
        BMessage done(kMsgContextMenuTrackingDone);
        m_doneMessenger.SendMessage(&done);
        BPopUpMenu::DetachedFromWindow();
    }

private:
    BMessenger m_doneMessenger;
};

} // namespace

class WebContextMenuProxyHaiku::MenuHandler final : public BHandler {
public:
    explicit MenuHandler(WebContextMenuProxyHaiku& owner)
        : BHandler("WebContextMenuHandler")
        , m_owner(owner)
    {
    }

    void MessageReceived(BMessage* message) override
    {
        switch (message->what) {
        case kMsgContextMenuItemSelected: {
            void* ptr = nullptr;
            if (message->FindPointer(kFieldItemDataPointer, &ptr) == B_OK && ptr)
                m_owner.handleItemSelected(*static_cast<const WebContextMenuItemData*>(ptr));
            break;
        }
        case kMsgContextMenuTrackingDone:
            // Defer teardown so we don't destroy this handler from inside its
            // own MessageReceived callback.
            m_owner.handleTrackingDone();
            break;
        default:
            BHandler::MessageReceived(message);
            break;
        }
    }

private:
    WebContextMenuProxyHaiku& m_owner;
};

WebContextMenuProxyHaiku::WebContextMenuProxyHaiku(WebViewBase& view, WebPageProxy& page, FrameInfoData&& frameInfo, ContextMenuContextData&& context, const UserData& userData)
    : WebContextMenuProxy(page, WTF::move(frameInfo), WTF::move(context), userData)
    , m_view(view)
{
}

WebContextMenuProxyHaiku::~WebContextMenuProxyHaiku() = default;

// Recursively append itemData to menu, wiring each leaf item's BMessage to
// carry a pointer to its WebContextMenuItemData and setting target to handler
// so BMenuItem::Invoke() delivers the message.
static void appendItemToMenu(BMenu* menu, const WebContextMenuItemData& itemData, BHandler* target)
{
    switch (itemData.type()) {
    case ContextMenuItemType::Separator:
        // Don't add consecutive separators or a separator at the start
        if (menu->CountItems() > 0 && !dynamic_cast<BSeparatorItem*>(menu->ItemAt(menu->CountItems() - 1)))
            menu->AddSeparatorItem();
        break;
    case ContextMenuItemType::Submenu: {
        BMenu* submenu = new BMenu(makeUTF8CString(itemData.title()).legacyCStringPointer());
        for (const auto& childData : itemData.submenu())
            appendItemToMenu(submenu, childData, target);
        if (submenu->CountItems() == 0) {
            delete submenu;
            break;
        }
        BMenuItem* menuItem = new BMenuItem(submenu);
        menuItem->SetEnabled(itemData.enabled());
        menu->AddItem(menuItem);
        break;
    }
    case ContextMenuItemType::Action:
    case ContextMenuItemType::CheckableAction: {
        // Skip platform-specific items not supported on Haiku (ShareMenu)
        if (itemData.action() == ContextMenuAction::ContextMenuItemTagShareMenu)
            break;
        BMessage* itemDataMessage = new BMessage(kMsgContextMenuItemSelected);
        itemDataMessage->AddPointer(kFieldItemDataPointer, &itemData);
        BMenuItem* menuItem = new BMenuItem(makeUTF8CString(itemData.title()).legacyCStringPointer(), itemDataMessage);
        menuItem->SetEnabled(itemData.enabled());
        if (itemData.type() == ContextMenuItemType::CheckableAction)
            menuItem->SetMarked(itemData.checked());
        menuItem->SetTarget(target);
        menu->AddItem(menuItem);
        break;
    }
    }
}

void WebContextMenuProxyHaiku::showContextMenuWithItems(Vector<Ref<WebContextMenuItem>>&& items)
{
    if (items.isEmpty())
        return;

    // Move into member: the per-item WebContextMenuItemData pointers stashed in
    // BMessages must stay valid until the async selection/dismissal arrives.
    m_items = std::move(items);

    // Inject "Open Link in New Tab" right after WebCore's "Open Link in New Window"
    m_openInNewTabLinkURL = String();
    const auto& hitTest = m_context.webHitTestResultData();
    if (hitTest && !hitTest->absoluteLinkURL.isEmpty()) {
        m_openInNewTabLinkURL = hitTest->absoluteLinkURL;

        size_t insertAt = m_items.size();
        for (size_t i = 0; i < m_items.size(); ++i) {
            if (m_items[i]->data().action() == WebCore::ContextMenuItemTagOpenLinkInNewWindow) {
                insertAt = i + 1;
                break;
            }
        }
        WebContextMenuItemData newTabItemData(WebCore::ContextMenuItemType::Action,
            kActionOpenLinkInNewTab, "Open Link in New Tab"_s, /*enabled*/ true, /*checked*/ false);
        m_items.insert(insertAt, WebContextMenuItem::create(newTabItemData));
    }

    // Attach a BHandler to the WebView's window looper so BMenuItem::Invoke()
    // can deliver its message to us. AddHandler requires the looper lock.
    BWindow* window = nullptr;
    if (m_view.LockLooper()) {
        window = m_view.Window();
        if (window) {
            m_handler = std::make_unique<MenuHandler>(*this);
            window->AddHandler(m_handler.get());
        }
        m_view.UnlockLooper();
    }

    if (!window || !m_handler) {
        m_items.clear();
        return;
    }

    BMessenger handlerMessenger(m_handler.get(), window);
    ContextPopUpMenu* menu = new ContextPopUpMenu(handlerMessenger);

    for (const auto& item : m_items)
        appendItemToMenu(menu, item->data(), m_handler.get());

    if (menu->CountItems() == 0) {
        // Everything filtered out; tear down synchronously without going async.
        delete menu;
        if (m_view.LockLooper()) {
            if (m_handler->Looper())
                window->RemoveHandler(m_handler.get());
            m_view.UnlockLooper();
        }
        m_handler.reset();
        m_items.clear();
        return;
    }

    // Show menu at right-click position
    BPoint location(m_context.menuLocation().x(), m_context.menuLocation().y());
    if (m_view.LockLooper()) {
        m_view.ConvertToScreen(&location);
        m_view.UnlockLooper();
    }

    // Keep the proxy alive across async tracking. Cleared in finalCleanup().
    m_selfDuringMenu = this;

    // async=true: Go() returns immediately. autoInvoke=true is required for the
    // item's message to post — without it nothing is delivered; menu self-destructs via SetAsyncAutoDestruct(true).
    menu->Go(location, /*autoInvoke*/ true, /*keepOpen*/ false, /*async*/ true);
}

void WebContextMenuProxyHaiku::handleItemSelected(const WebContextMenuItemData& itemData)
{
    // Runs on the BWindow thread; WebKit API needs the main thread, hence the hop.
    // itemData is copied by value since m_items may be cleared before this runs.
    RefPtr<WebContextMenuProxyHaiku> protectedThis = this;

    if (itemData.action() == kActionOpenLinkInNewTab) {
        String url = m_openInNewTabLinkURL;
        callOnMainRunLoop([view = RefPtr { &m_view }, url = std::move(url)]() {
            if (url.isEmpty())
                return;
            // What a middle click on the link asks for (NavigationClient):
            // a new tab, opened in the background.
            BMessage message(NEW_WINDOW_REQUESTED);
            message.AddString("url", makeUTF8CString(url).legacyCStringPointer());
            message.AddBool("primary", false);
            view->_Notify(message);
        });
        return;
    }

    WebContextMenuItemData dataCopy = itemData;
    callOnMainRunLoop([protectedThis, dataCopy = std::move(dataCopy)]() {
        if (auto* proxyPage = protectedThis->page())
            proxyPage->contextMenuItemSelected(dataCopy, protectedThis->frameInfo());
    });
}

void WebContextMenuProxyHaiku::handleTrackingDone()
{
    // Runs on the BWindow thread; can't destroy the handler from its own call
    // stack, so defer to the main thread — any prior item-selected dispatch runs first.
    RefPtr<WebContextMenuProxyHaiku> protectedThis = this;
    callOnMainRunLoop([protectedThis]() {
        protectedThis->finalCleanup();
    });
}

void WebContextMenuProxyHaiku::finalCleanup()
{
    // On the WebKit main thread. Detach the handler from the WebView's window
    // looper (requires locking that looper), then drop the self-ref.
    if (m_handler) {
        BLooper* looper = m_handler->Looper();
        if (looper && looper->Lock()) {
            looper->RemoveHandler(m_handler.get());
            looper->Unlock();
        }
        m_handler.reset();
    }
    m_items.clear();
    m_selfDuringMenu = nullptr; // may drop last ref -> `this` destroyed
}

} // namespace WebKit
#endif // ENABLE(CONTEXT_MENUS)
