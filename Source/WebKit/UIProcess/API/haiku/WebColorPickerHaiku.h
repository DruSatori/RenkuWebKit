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

#include <wtf/Vector.h>

#include <WebCore/Color.h>
#include "WebColorPicker.h"
#include "WebViewBase.h"

#include <Button.h>
#include <ColorControl.h>
#include <GroupLayout.h>
#include <GroupView.h>
#include <View.h>
#include <Window.h>

namespace WebKit {

class WebColorPickerHaiku;

class ColorPickerWindow : public BWindow {
public:
    ColorPickerWindow(WebColorPickerHaiku& picker, const WebCore::Color& initialColor,
        Vector<WebCore::Color>&& suggestions);
    void MessageReceived(BMessage*) override;
    bool QuitRequested() override;
    void detachPicker();

private:
    WebColorPickerHaiku* m_picker;
    BColorControl* m_control;
    BView* m_preview;
};

class WebColorPickerHaiku final : public WebColorPicker {
public:
    static Ref<WebColorPickerHaiku> create(Client* client,
        const WebCore::Color& initialColor,
        const WebCore::IntRect& rect,
        Vector<WebCore::Color>&& suggestions,
        WebViewBase* webView)
    {
        return adoptRef(*new WebColorPickerHaiku(client, initialColor,
            rect, WTF::move(suggestions), webView));
    }

    ~WebColorPickerHaiku();
    void endPicker() override;
    void setSelectedColor(const WebCore::Color&) override;
    void showColorPicker(const WebCore::Color&, const WebCore::IntRect&) override;

    // Called by ColorPickerWindow
    void colorChosen(const WebCore::Color&);
    void pickerClosed();

private:
    WebColorPickerHaiku(Client*, const WebCore::Color&,
        const WebCore::IntRect&, Vector<WebCore::Color>&&, WebViewBase* webView);
	void closeWindow();

    ColorPickerWindow* m_window { nullptr };
    WebViewBase* m_webView { nullptr };
    WebCore::Color m_initialColor;
    Vector<WebCore::Color> m_initialSuggestions;
};

} // namespace WebKit
