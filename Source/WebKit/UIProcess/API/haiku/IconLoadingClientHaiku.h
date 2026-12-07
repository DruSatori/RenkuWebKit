/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */
#pragma once

#include "APIIconLoadingClient.h"

class BMessage;
class BWebView;

// Favicons for BWebWindow::IconReceived(). Loads one favicon per page (the
// one closest to 16 pixels), decodes it with WebCore's image decoders and
// sends it, scaled to 16x16, to the window as ICON_RECEIVED with the
// archived BBitmap in "icon" (no "icon": the page has none). Decoded icons
// are kept per icon URL for the life of the process. Runs on the main run
// loop.
class IconLoadingClientHaiku final : public API::IconLoadingClient {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(IconLoadingClientHaiku);
public:
    explicit IconLoadingClientHaiku(BWebView* webView)
        : m_webView(webView)
    {
    }

private:
    void getLoadDecisionForIcons(const Vector<std::pair<WebKit::CallbackID, WebCore::LinkIcon>>&, CompletionHandler<void(HashSet<WebKit::CallbackID>&&)>&&) override;
    void iconLoaded(const WebKit::CallbackID&, const WebCore::LinkIcon&, API::Data*) override;

    void sendIcon(const BMessage* archive);

    BWebView* m_webView;
};
