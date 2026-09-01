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
#include "WebViewBase.h"

#include <Menu.h>
#include <MenuItem.h>
#include <PopUpMenu.h>

#if ENABLE(CONTEXT_MENUS)

namespace WebKit {
using namespace WebCore;

WebContextMenuProxyHaiku::WebContextMenuProxyHaiku(WebViewBase& view, WebPageProxy& page, FrameInfoData&& frameInfo, ContextMenuContextData&& context, const UserData& userData)
    : WebContextMenuProxy(page, WTF::move(frameInfo), WTF::move(context), userData)
    , m_view(view)
{
}

// Appends itemData (and, for submenus, its children) to menu
static void appendItemToMenu(BMenu* menu, const WebContextMenuItemData& itemData, HashMap<BMenuItem*, const WebContextMenuItemData*>& menuItemToData)
{
    switch (itemData.type()) {
    case ContextMenuItemType::Separator:
        // Don't add consecutive separators or a separator at the start
        if (menu->CountItems() > 0 && !dynamic_cast<BSeparatorItem*>(menu->ItemAt(menu->CountItems() - 1)))
            menu->AddSeparatorItem();
        break;
    case ContextMenuItemType::Submenu: {
        BMenu* submenu = new BMenu(itemData.title().utf8().data());
        for (const auto& childData : itemData.submenu())
            appendItemToMenu(submenu, childData, menuItemToData);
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
        BMenuItem* menuItem = new BMenuItem(itemData.title().utf8().data(), nullptr);
        menuItem->SetEnabled(itemData.enabled());
        if (itemData.type() == ContextMenuItemType::CheckableAction)
            menuItem->SetMarked(itemData.checked());
        menu->AddItem(menuItem);
        menuItemToData.set(menuItem, &itemData);
        break;
    }
    }
}

void WebContextMenuProxyHaiku::showContextMenuWithItems(Vector<Ref<WebContextMenuItem>>&& items)
{
    if (items.isEmpty())
        return;

    BPopUpMenu* menu = new BPopUpMenu("contextmenu", false, false);
    HashMap<BMenuItem*, const WebContextMenuItemData*> menuItemToData;

    for (const auto& item : items)
        appendItemToMenu(menu, item->data(), menuItemToData);

    // If no menu items were added, clean up and return
    if (menu->CountItems() == 0) {
        delete menu;
        return;
    }

    // Show menu at right-click position
    BPoint location(m_context.menuLocation().x(), m_context.menuLocation().y());
    if (m_view.LockLooper()) {
        m_view.ConvertToScreen(&location);
        m_view.UnlockLooper();
    }

    BMenuItem* selected = menu->Go(location);
    if (selected) {
        // Find the corresponding WebContextMenuItem and notify WebKit
        auto it = menuItemToData.find(selected);
        if (it != menuItemToData.end())
            page()->contextMenuItemSelected(*it->value, frameInfo());
    }

    delete menu;
}

} // namespace WebKit
#endif // ENABLE(CONTEXT_MENUS)
