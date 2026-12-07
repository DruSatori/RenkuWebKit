/*
 * Copyright (C) 2026 RenkuOS. All rights reserved.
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
#include "WebPopupMenuProxyHaiku.h"

#include "WebPopupItem.h"

#include <WebCore/IntRect.h>
#include <wtf/MainThread.h>

#include <InterfaceDefs.h>
#include <MenuItem.h>
#include <OS.h>
#include <PopUpMenu.h>
#include <Window.h>

namespace WebKit {

namespace {

using Tracking = WebPopupMenuProxyHaiku::Tracking;

// Lives on its own tracking thread and deletes itself when tracking ends.
// The proxy stays alive until trackingDone() has run (m_selfWhileOpen), and
// every call below reaches it through the main run loop in order, so the raw
// pointer is safe there.
class SelectPopUpMenu final : public BPopUpMenu {
public:
    SelectPopUpMenu(WebPopupMenuProxyHaiku& proxy, Ref<Tracking>&& tracking)
        : BPopUpMenu("select popup", true, false)
        , m_proxy(&proxy)
        , m_tracking(WTF::move(tracking))
    {
        SetAsyncAutoDestruct(true);
        SetTrackingHook(&wantsToQuit, m_tracking.ptr());
    }

    bool isCancelled() const { return m_tracking->cancelled; }
    WebPopupMenuProxyHaiku* proxy() const { return m_proxy; }

    void AttachedToWindow() override
    {
        BPopUpMenu::AttachedToWindow();
        Locker locker { m_tracking->lock };
        m_tracking->menuWindow = BMessenger(static_cast<BHandler*>(nullptr), Window());
    }

    // The tracking thread deletes the menu only after it has invoked the
    // chosen item (BPopUpMenu::_thread_entry), so trackingDone() is queued
    // after itemChosen(). DetachedFromWindow() is too early: keyboard picks
    // hide the menu window before the item is invoked.
    ~SelectPopUpMenu()
    {
        callOnMainRunLoop([proxy = m_proxy] {
            proxy->trackingDone();
        });
    }

private:
    static bool wantsToQuit(BMenu*, void* state)
    {
        return static_cast<Tracking*>(state)->cancelled;
    }

    WebPopupMenuProxyHaiku* m_proxy;
    Ref<Tracking> m_tracking;
};

class SelectMenuItem final : public BMenuItem {
public:
    SelectMenuItem(const char* label, int32_t index)
        : BMenuItem(label, nullptr)
        , m_index(index)
    {
    }

    // Runs on the tracking thread.
    status_t Invoke(BMessage* = nullptr) override
    {
        auto* menu = static_cast<SelectPopUpMenu*>(Menu());
        // A menu closed by hidePopupMenu() may still return the item under
        // the pointer; that is not a choice.
        if (menu->isCancelled())
            return B_OK;
        callOnMainRunLoop([proxy = menu->proxy(), index = m_index] {
            proxy->itemChosen(index);
        });
        return B_OK;
    }

private:
    int32_t m_index;
};

} // namespace

WebPopupMenuProxyHaiku::WebPopupMenuProxyHaiku(WebViewBase& view, WebPopupMenuProxy::Client& client)
    : WebPopupMenuProxy(client)
    , m_view(view)
{
}

void WebPopupMenuProxyHaiku::showPopupMenu(const WebCore::IntRect& rect, WebCore::TextDirection, double, const Vector<WebPopupItem>& items, const PlatformPopupMenuData&, int32_t selectedIndex)
{
    ASSERT(!m_selfWhileOpen);

    Ref tracking = adoptRef(*new Tracking);
    auto* menu = new SelectPopUpMenu(*this, tracking.copyRef());
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        if (item.m_type == WebPopupItem::Type::Separator) {
            menu->AddSeparatorItem();
            continue;
        }
        auto* menuItem = new SelectMenuItem(makeUTF8CString(item.m_text).legacyCStringPointer(), static_cast<int32_t>(i));
        // Group labels (<optgroup>) are shown but cannot be picked.
        menuItem->SetEnabled(item.m_isEnabled && !item.m_isLabel);
        menuItem->SetMarked(static_cast<int32_t>(i) == selectedIndex);
        menu->AddItem(menuItem);
    }

    // rect is in view coordinates; the menu opens just below the control,
    // and releasing the button over the control leaves it open.
    BRect control(rect.x(), rect.y(), rect.maxX() - 1, rect.maxY() - 1);
    bool inWindow = false;
    if (m_view.LockLooper()) {
        inWindow = m_view.Window() != nullptr;
        if (inWindow)
            control = m_view.ConvertToScreen(control);
        m_view.UnlockLooper();
    }

    m_tracking = WTF::move(tracking);
    m_chosenIndex = -1;
    m_selfWhileOpen = this;
    if (!inWindow) {
        // The destructor reports the cancel through trackingDone().
        delete menu;
        return;
    }
    menu->Go(BPoint(control.left, control.bottom + 1), true, true, control, true);
}

void WebPopupMenuProxyHaiku::hidePopupMenu()
{
    // The tracking thread sees the flag and closes the menu; trackingDone()
    // follows. WebPageProxy invalidates us right after, so nothing is reported.
    if (!m_tracking)
        return;
    m_tracking->cancelled = true;

    // BMenu checks the tracking hook only after the mouse moves, so also
    // press Esc in the menu window; a closed window just drops it.
    BMessenger menuWindow;
    {
        Locker locker { m_tracking->lock };
        menuWindow = m_tracking->menuWindow;
    }
    BMessage escape(B_KEY_DOWN);
    escape.AddInt64("when", system_time());
    escape.AddInt32("modifiers", 0);
    escape.AddInt32("key", 1);
    escape.AddInt32("raw_char", B_ESCAPE);
    escape.AddInt8("byte", B_ESCAPE);
    escape.AddString("bytes", "\x1b");
    menuWindow.SendMessage(&escape, static_cast<BHandler*>(nullptr), 0);
}

void WebPopupMenuProxyHaiku::cancelTracking()
{
    // The page is closing and drops us without invalidate(); the client must
    // not hear from us after this.
    invalidate();
    hidePopupMenu();
}

void WebPopupMenuProxyHaiku::trackingDone()
{
    ASSERT(isMainRunLoop());
    RefPtr protectedThis = std::exchange(m_selfWhileOpen, nullptr);
    if (!protectedThis)
        return;
    m_tracking = nullptr;
    if (CheckedPtr client = this->client())
        client->valueChangedForPopupMenu(this, m_chosenIndex);
}

} // namespace WebKit
