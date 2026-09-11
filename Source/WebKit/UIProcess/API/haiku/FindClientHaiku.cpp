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
#include "FindClientHaiku.h"

#include "WebView.h"
#include "WebViewBase.h"
#include "WebViewConstants.h"

#include <Looper.h>
#include <Message.h>
#include <String.h>

namespace WebKit {

void FindClientHaiku::postFindResult(BWebView* webView, bool found, uint32_t matchCount, int32_t matchIndex)
{
    if (!webView || !webView->getRenderView())
        return;
    BLooper* looper = webView->getRenderView()->Looper();
    if (!looper)
        return;

    BMessage msg(DID_UPDATE_FIND_MATCHES);
    msg.AddPointer("webview", webView);
    msg.AddBool("found", found);
    msg.AddInt32("match_count", static_cast<int32>(matchCount));
    msg.AddInt32("match_index", matchIndex);
    looper->PostMessage(&msg);
}

void FindClientHaiku::didFindString(WebPageProxy*, const WTF::String& string, const Vector<WebCore::IntRect>&,
    uint32_t matchCount, int32_t matchIndex, bool)
{
    postFindResult(m_webView, true, matchCount, matchIndex);
}

void FindClientHaiku::didFailToFindString(WebPageProxy*, const WTF::String& string)
{
    postFindResult(m_webView, false, 0, -1);
}

} // namespace WebKit
