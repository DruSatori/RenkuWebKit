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
#include "WebDateTimePickerHaiku.h"

#include "WebPageProxy.h"

#include <WebCore/InputTypeNames.h>

#include <DateFormat.h>
#include <GroupLayout.h>
#include <GroupLayoutBuilder.h>
#include <GroupView.h>
#include <LocaleRoster.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <SeparatorView.h>
#include <TimeFormat.h>
#include <private/shared/CalendarView.h>

#include <errno.h>
#include <stdlib.h>

namespace WebKit {

namespace InputTypeNames = WebCore::InputTypeNames;

DateTimePickerWindow::DateTimePickerWindow(WebDateTimePickerHaiku& picker)
    : BWindow(BRect(0, 0, 10, 10), "Date Picker", B_FLOATING_WINDOW,
        B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS)
    , m_picker(&picker)
{
    BGroupLayout* root = new BGroupLayout(B_VERTICAL);
    root->SetSpacing(0);
    SetLayout(root);

    m_mainGroup = new BGroupView(B_HORIZONTAL);
    m_mainGroup->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
    m_mainGroup->GroupLayout()->SetInsets(5, 5, 5, 5);
    AddChild(m_mainGroup);

    m_okButton = new BButton("ok", "Done", new BMessage('done'));
    BButton* cancel = new BButton("cancel", "Cancel", new BMessage('canc'));

    BGroupView* bottomGroup = new BGroupView(B_HORIZONTAL);
    bottomGroup->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
    BGroupLayoutBuilder(bottomGroup)
        .SetInsets(5, 5, 5, 5)
        .AddGlue()
        .Add(cancel)
        .Add(m_okButton);
    AddChild(bottomGroup);
}

static void splitDateTimeValue(const WTF::String& value, BString& datePart, BString& timePart)
{
    BString str(makeUTF8CString(value).legacyCStringPointer());
    int32 tPos = str.FindFirst('T');
    if (tPos >= 0) {
        datePart = str;
        datePart.Truncate(tPos);
        timePart = str.String() + tPos + 1;
    } else {
        datePart = str;
        timePart = str;
    }
}

void DateTimePickerWindow::Configure(const WebCore::DateTimeChooserParameters& params)
{
    BString dateValue, timeValue;
    splitDateTimeValue(params.currentValue, dateValue, timeValue);

    m_hasDate = params.type == InputTypeNames::datetimelocal()
        || params.type == InputTypeNames::date()
        || params.type == InputTypeNames::week()
        || params.type == InputTypeNames::month();
    m_hasTime = params.type == InputTypeNames::datetimelocal()
        || params.type == InputTypeNames::time();

    // Identify format — used for both parsing and formatting
    if (params.type == InputTypeNames::month())
        m_format = "yyyy'-'MM";
    else if (params.type == InputTypeNames::week())
        m_format = "YYYY'-W'ww";
    else if (params.type == InputTypeNames::date()
            || params.type == InputTypeNames::datetimelocal())
        m_format = "yyyy'-'MM'-'dd";
    else if (params.type == InputTypeNames::time())
        m_format = "HH':'mm";

    if (m_hasDate) {
        BDateFormat format;
        format.SetDateFormat(B_LONG_DATE_FORMAT, m_format);

        m_yearControl = new BTextControl("year", NULL, NULL, new BMessage('yech'));
        m_yearControl->SetModificationMessage(new BMessage('yech'));
        m_yearControl->TextView()->SetMaxBytes(6);

        BMenu* monthMenu = new BMenu("month");
        monthMenu->SetLabelFromMarked(true);

        for (int i = 1; i <= 12; i++) {
            BString out;
            format.GetMonthName(i, out);
            BMessage* message = new BMessage('moch');
            message->AddInt32("month", i);
            monthMenu->AddItem(new BMenuItem(out, message));
        }

        BGroupLayoutBuilder(m_mainGroup)
            .AddGroup(B_VERTICAL)
                .AddGroup(B_HORIZONTAL)
                    .Add(new BMenuField(NULL, monthMenu))
                    .Add(m_yearControl)
                .End()
                .Add(m_calendar = new BPrivate::BCalendarView("Date"))
            .End()
        .End();

        BDate initialDate;
        format.Parse(dateValue, B_LONG_DATE_FORMAT, initialDate);

        if (!initialDate.IsValid())
            initialDate.SetDate(BDate::CurrentDate(B_LOCAL_TIME));

        m_calendar->SetDate(initialDate);

        BString out;
        format.SetDateFormat(B_SHORT_DATE_FORMAT, "yyyy");
        format.Format(out, initialDate, B_SHORT_DATE_FORMAT);
        m_yearControl->SetText(out.String());

        monthMenu->ItemAt(initialDate.Month() - 1)->SetMarked(true);

        if (params.type == InputTypeNames::month())
            m_calendar->Hide();
    }

    if (params.type == InputTypeNames::datetimelocal())
        m_mainGroup->AddChild(new BSeparatorView(B_VERTICAL));

    if (m_hasTime) {
        m_hourMenu = new BMenu("hour");
        m_hourMenu->SetLabelFromMarked(true);
        m_minuteMenu = new BMenu("minute");
        m_minuteMenu->SetLabelFromMarked(true);

        BTimeFormat format;
        BTime initialTime;
        format.SetTimeFormat(B_SHORT_TIME_FORMAT, "HH':'mm");
        format.Parse(timeValue, B_SHORT_TIME_FORMAT, initialTime);
        if (!initialTime.IsValid())
            initialTime = BTime::CurrentTime(B_LOCAL_TIME);

        for (int i = 0; i < 24; i++) {
            BString label;
            label << i;
            m_hourMenu->AddItem(new BMenuItem(label, NULL));
        }
        m_hourMenu->ItemAt(initialTime.Hour())->SetMarked(true);

        for (int i = 0; i < 60; i++) {
            BString label;
            label << i;
            m_minuteMenu->AddItem(new BMenuItem(label, NULL));
        }
        m_minuteMenu->ItemAt(initialTime.Minute())->SetMarked(true);

        BGroupLayoutBuilder(m_mainGroup)
            .AddGroup(B_VERTICAL)
                .AddGroup(B_HORIZONTAL)
                    .Add(new BMenuField(NULL, m_hourMenu))
                    .Add(new BMenuField(NULL, m_minuteMenu))
                .End()
                .AddGlue()
            .End()
        .End();
    }
}

void DateTimePickerWindow::detachPicker()
{
    if (LockLooper()) {
        m_picker = nullptr;
        UnlockLooper();
    }
}

bool DateTimePickerWindow::QuitRequested()
{
    if (m_picker)
        m_picker->pickerClosed();
    m_picker = nullptr;
    return true;
}

void DateTimePickerWindow::MessageReceived(BMessage* message)
{
    switch (message->what) {
    case 'done':
    {
        BString str;
        // en_US output format expected by WebKit.
        BLanguage language("en");
        BFormattingConventions conventions("en_US");

        if (m_hasDate && m_calendar) {
            conventions.SetExplicitDateFormat(B_LONG_DATE_FORMAT, m_format);
            BDateFormat formatter(language, conventions);
            formatter.Format(str, m_calendar->Date(), B_LONG_DATE_FORMAT);
        }

        if (m_hasTime) {
            BString timeStr;
            BString hour = m_hourMenu->Superitem()->Label();
            if (hour.Length() < 2)
                hour.Prepend("0");
            BString minute = m_minuteMenu->Superitem()->Label();
            if (minute.Length() < 2)
                minute.Prepend("0");
            timeStr << hour << ':' << minute;

            if (m_hasDate)
                str << 'T' << timeStr;
            else
                str = timeStr;
        }

        if (m_picker)
            m_picker->dateChosen(String::fromUTF8(str.String()));
        PostMessage(B_QUIT_REQUESTED);
        return;
    }
    case 'canc':
        PostMessage(B_QUIT_REQUESTED);
        return;

    case 'moch':
        if (m_calendar)
            m_calendar->SetMonth(message->FindInt32("month"));
        return;

    case 'yech':
    {
        char* p;
        errno = 0;
        int year = strtol(m_yearControl->Text(), &p, 10);
        if (errno == ERANGE || year > 275759 || year <= 0
                || p == m_yearControl->Text() || *p != '\0') {
            m_yearControl->MarkAsInvalid(true);
            m_okButton->SetEnabled(false);
        } else {
            m_yearControl->MarkAsInvalid(false);
            m_okButton->SetEnabled(true);
            if (m_calendar)
                m_calendar->SetYear(year);
        }
        return;
    }
    default:
        BWindow::MessageReceived(message);
    }
}

WebDateTimePickerHaiku::WebDateTimePickerHaiku(WebPageProxy& page, WebViewBase* webView)
    : WebDateTimePicker(page)
    , m_webView(webView)
{
}

WebDateTimePickerHaiku::~WebDateTimePickerHaiku()
{
    if (m_window) {
        m_window->detachPicker();
        closeWindow();
    }
}

void WebDateTimePickerHaiku::closeWindow()
{
    if (m_window) {
        m_window->PostMessage(B_QUIT_REQUESTED);
        m_window = nullptr;
    }
}

void WebDateTimePickerHaiku::endPicker()
{
    if (m_window)
        m_window->detachPicker();
    closeWindow();
    WebDateTimePicker::endPicker();
}

void WebDateTimePickerHaiku::platformShowDateTimePicker(WebCore::DateTimeChooserParameters&& params)
{
    if (m_window) {
        m_window->detachPicker();
        closeWindow();
    }
    m_window = new DateTimePickerWindow(*this);
    m_window->Configure(params);

    const auto& rect = params.anchorRectInMainFrameView;
    if (m_webView && !rect.isEmpty()) {
        BPoint topLeft(rect.x(), rect.y() + rect.height());
        if (m_webView->LockLooper()) {
            m_webView->ConvertToScreen(&topLeft);
            m_webView->UnlockLooper();
        }
        m_window->MoveTo(topLeft.x + 4, topLeft.y + 4);
    }

    m_window->Show();
    m_window->Activate();
}

void WebDateTimePickerHaiku::dateChosen(const String& value)
{
    if (m_page)
        m_page->didChooseDate(value);
}

void WebDateTimePickerHaiku::pickerClosed()
{
    m_window = nullptr;
    WebDateTimePicker::endPicker();
}

} // namespace WebKit
