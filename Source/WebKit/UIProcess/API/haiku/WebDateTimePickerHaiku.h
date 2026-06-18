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

#include "WebDateTimePicker.h"
#include "WebViewBase.h"

#include <WebCore/DateTimeChooserParameters.h>
#include <wtf/text/WTFString.h>

#include <Button.h>
#include <GroupView.h>
#include <Menu.h>
#include <TextControl.h>
#include <Window.h>

namespace BPrivate {
class BCalendarView;
}

namespace WebKit {

class WebDateTimePickerHaiku;

class DateTimePickerWindow : public BWindow {
public:
    DateTimePickerWindow(WebDateTimePickerHaiku& picker);
    void Configure(const WebCore::DateTimeChooserParameters& params);
    void MessageReceived(BMessage*) override;
    bool QuitRequested() override;
    void detachPicker();

private:
    WebDateTimePickerHaiku* m_picker;
    BPrivate::BCalendarView* m_calendar { nullptr };
    BTextControl* m_yearControl { nullptr };
    BButton* m_okButton { nullptr };
    BMenu* m_hourMenu { nullptr };
    BMenu* m_minuteMenu { nullptr };
    BString m_format;
    BGroupView* m_mainGroup { nullptr };
    bool m_hasTime { false };
    bool m_hasDate { false };
};

class WebDateTimePickerHaiku final : public WebDateTimePicker {
public:
    static Ref<WebDateTimePickerHaiku> create(WebPageProxy& page, WebViewBase* webView)
    {
        return adoptRef(*new WebDateTimePickerHaiku(page, webView));
    }

    ~WebDateTimePickerHaiku();

    void endPicker() override;

    void dateChosen(const String&);
    void pickerClosed();

private:
    WebDateTimePickerHaiku(WebPageProxy&, WebViewBase*);
    void platformShowDateTimePicker(WebCore::DateTimeChooserParameters&&) override;
    void closeWindow();

    DateTimePickerWindow* m_window { nullptr };
    WebViewBase* m_webView { nullptr };
};

} // namespace WebKit
