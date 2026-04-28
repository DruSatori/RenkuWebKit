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

void WebContextMenuProxyHaiku::showContextMenuWithItems(Vector<Ref<WebContextMenuItem>>&& items)
{
    if (items.isEmpty())
        return;

    BPopUpMenu* menu = new BPopUpMenu("contextmenu", false, false);
    // Map BMenuItem pointers to their indices in the items vector, since separators
    // and filtered items cause menu item positions to differ from the vector indices.
    HashMap<BMenuItem*, size_t> menuItemToIndex;

    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        switch (item->data().type()) {
            case ContextMenuItemType::Separator:
                // Don't add consecutive separators or a separator at the start
                if (menu->CountItems() > 0 && !dynamic_cast<BSeparatorItem*>(menu->ItemAt(menu->CountItems() - 1)))
                    menu->AddSeparatorItem();
                break;
            case ContextMenuItemType::Submenu: {
                // TODO: Implement submenu support
                break;
            }
            case ContextMenuItemType::Action:
            case ContextMenuItemType::CheckableAction: {
                // Skip platform-specific items not supported on Haiku (ShareMenu)
                if (item->data().action() == ContextMenuAction::ContextMenuItemTagShareMenu)
                    break;
                BMenuItem* menuItem = new BMenuItem(
                    item->data().title().utf8().data(), nullptr);
                menuItem->SetEnabled(item->data().enabled());
                if (item->data().type() == ContextMenuItemType::CheckableAction)
                    menuItem->SetMarked(item->data().checked());
                menu->AddItem(menuItem);
                menuItemToIndex.set(menuItem, i);
                break;
            }
        }
    }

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
        auto it = menuItemToIndex.find(selected);
        if (it != menuItemToIndex.end())
            page()->contextMenuItemSelected(items[it->value]->data(), frameInfo());
    }

    delete menu;
}

} // namespace WebKit
#endif // ENABLE(CONTEXT_MENUS)
