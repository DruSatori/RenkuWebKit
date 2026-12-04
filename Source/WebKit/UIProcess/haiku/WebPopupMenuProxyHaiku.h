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

#pragma once

#include "WebPopupMenuProxy.h"
#include "WebViewBase.h"

#include <Messenger.h>
#include <atomic>
#include <wtf/Lock.h>
#include <wtf/RefPtr.h>
#include <wtf/ThreadSafeRefCounted.h>

namespace WebKit {

/*!
 * \brief The drop-down list of a <select>, shown as an asynchronous
 *        BPopUpMenu under the control.
 *
 * WebPageProxy makes one proxy per showPopupMenu(). Everything here runs on
 * the main run loop; the menu tracks on its own thread and reports back
 * through callOnMainRunLoop(). The client hears exactly one
 * valueChangedForPopupMenu() (-1 when nothing was picked) unless the page
 * invalidated the proxy first.
 */
class WebPopupMenuProxyHaiku final : public WebPopupMenuProxy {
public:
    static Ref<WebPopupMenuProxyHaiku> create(WebViewBase& view, WebPopupMenuProxy::Client& client)
    {
        return adoptRef(*new WebPopupMenuProxyHaiku(view, client));
    }

    void showPopupMenu(const WebCore::IntRect&, WebCore::TextDirection, double pageScaleFactor, const Vector<WebPopupItem>&, const PlatformPopupMenuData&, int32_t selectedIndex) override;
    void hidePopupMenu() override;
    void cancelTracking() override;

    // Called on the main run loop by the menu.
    void itemChosen(int32_t index) { m_chosenIndex = index; }
    void trackingDone();

    // Shared by the proxy and the menu: the menu may outlive the proxy's
    // interest in it, and the proxy must not touch a menu that deleted itself.
    struct Tracking : ThreadSafeRefCounted<Tracking> {
        std::atomic<bool> cancelled { false };
        Lock lock;
        // The menu window, set once it is shown; hidePopupMenu() wakes it.
        BMessenger menuWindow WTF_GUARDED_BY_LOCK(lock);
    };

private:
    WebPopupMenuProxyHaiku(WebViewBase&, WebPopupMenuProxy::Client&);

    WebViewBase& m_view;
    // Shared with the menu's tracking thread; set to close the menu.
    RefPtr<Tracking> m_tracking;
    // Keeps this alive until the menu has closed and reported.
    RefPtr<WebPopupMenuProxyHaiku> m_selfWhileOpen;
    int32_t m_chosenIndex { -1 };
};

} // namespace WebKit
