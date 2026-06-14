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

#include <wtf/StdLibExtras.h>

#include "WebColorPickerHaiku.h"
#include <WebCore/Color.h>
#include <WebCore/IntRect.h>

#include <GroupLayoutBuilder.h>
#include <utility>

namespace WebKit {

class ColorSwatch : public BButton {
public:
    ColorSwatch(const WebCore::Color& color)
        : BButton("swatch", "", nullptr)
    {
        rgb_color rgb = color;
        SetHighColor(rgb);
        SetExplicitSize(BSize(16, 16));

        BMessage* message = new BMessage('pick');
        message->AddData("RGBColor", B_RGB_COLOR_TYPE, &rgb, sizeof(rgb));
        SetMessage(message);
    }

    void Draw(BRect updateRect) override
    {
        FillRect(updateRect);
    }
};

class ColorPreview : public BView {
public:
    ColorPreview()
        : BView("preview", B_WILL_DRAW)
    {
        SetExplicitSize(BSize(16, 16));
    }

    void Draw(BRect) override
    {
        FillRect(Bounds());
    }
};

ColorPickerWindow::ColorPickerWindow(WebColorPickerHaiku& picker,
    const WebCore::Color& initialColor,
    Vector<WebCore::Color>&& suggestions)
    : BWindow(BRect(0, 0, 100, 100), "Color Picker",
        B_FLOATING_WINDOW, B_NOT_CLOSABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE
        | B_AUTO_UPDATE_SIZE_LIMITS)
    , m_picker(&picker)
{
    SetLayout(new BGroupLayout(B_VERTICAL));
    BGroupView* group = new BGroupView(B_VERTICAL);
    group->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));

    if (!suggestions.isEmpty()) {
        BGroupView* swatches = new BGroupView(B_HORIZONTAL);
        for (auto& c : suggestions)
            swatches->AddChild(new ColorSwatch(c));
        group->AddChild(swatches);
    }

    rgb_color initial = initialColor;
    m_control = new BColorControl(B_ORIGIN, B_CELLS_32x8, 8, "picker",
        new BMessage('chng'));
    m_control->SetValue(initial);

    m_preview = new ColorPreview();
    m_preview->SetHighColor(initial);

    BButton* ok     = new BButton("ok",     "Done",   new BMessage('done'));
    BButton* cancel = new BButton("cancel", "Cancel", new BMessage('canc'));

    BGroupLayoutBuilder(group)
        .SetInsets(5, 5, 5, 5)
        .Add(m_control)
        .AddGroup(B_HORIZONTAL)
            .Add(m_preview)
            .AddGlue()
            .Add(cancel)
            .Add(ok)
        .End()
    .End();

    AddChild(group);
}

void ColorPickerWindow::detachPicker()
{
    if (LockLooper()) {
        m_picker = nullptr;
        UnlockLooper();
    }
}

bool ColorPickerWindow::QuitRequested()
{
	if (m_picker)
	    m_picker->pickerClosed();
	detachPicker();
    return true;
}

void ColorPickerWindow::MessageReceived(BMessage* message)
{
    switch (message->what) {
    case 'pick': {
        rgb_color* c = nullptr;
        ssize_t size = 0;
        if (message->FindData("RGBColor", B_RGB_COLOR_TYPE,
                (const void**)&c, &size) == B_OK && c) {
            m_control->SetValue(*c);
        }
        [[fallthrough]];
    }
    case 'chng':
        m_preview->SetHighColor(m_control->ValueAsColor());
        m_preview->Invalidate();
        return;
    case 'done':
        if (m_picker)
            m_picker->colorChosen(m_control->ValueAsColor());
        [[fallthrough]];
    case 'canc':
        PostMessage(B_QUIT_REQUESTED);
        return;
    default:
        BWindow::MessageReceived(message);
    }
}

WebColorPickerHaiku::WebColorPickerHaiku(Client* client,
    const WebCore::Color& initialColor,
    const WebCore::IntRect& /*rect*/,
    Vector<WebCore::Color>&& suggestions,
    WebViewBase* webView)
    : WebColorPicker(client)
    , m_webView(webView)
    , m_initialColor(initialColor)
    , m_initialSuggestions(std::move(suggestions))
{
}

void WebColorPickerHaiku::closeWindow()
{
    if (m_window) {
        m_window->PostMessage(B_QUIT_REQUESTED);
        m_window = nullptr;
    }
}

WebColorPickerHaiku::~WebColorPickerHaiku()
{
    if (m_window) {
        m_window->detachPicker();
        closeWindow();
    }
}

void WebColorPickerHaiku::endPicker()
{
    closeWindow();
}

void WebColorPickerHaiku::setSelectedColor(const WebCore::Color& color)
{
    if (client())
        client()->didChooseColor(color);
}

void WebColorPickerHaiku::showColorPicker(const WebCore::Color& color,
    const WebCore::IntRect& rect)
{
    if (!m_window) {
        m_window = new ColorPickerWindow(*this, color,
            Vector<WebCore::Color>(m_initialSuggestions));
    }

    if (m_webView && !rect.isEmpty()) {
        BPoint topLeft(rect.x(), rect.y() + rect.height());
        if (m_webView->LockLooper()) {
            m_webView->ConvertToScreen(&topLeft);
            m_webView->UnlockLooper();
        }
        m_window->MoveTo(topLeft.x + 4, topLeft.y + 4);
    }

    if (m_window->IsHidden())
        m_window->Show();
    m_window->Activate();
}

void WebColorPickerHaiku::colorChosen(const WebCore::Color& color)
{
    if (client())
        client()->didChooseColor(color);
}

void WebColorPickerHaiku::pickerClosed()
{
    m_window = nullptr;
    if (client())
        client()->didEndColorPicker();
}

} // namespace WebKit
