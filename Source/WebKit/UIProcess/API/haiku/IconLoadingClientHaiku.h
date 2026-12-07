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
