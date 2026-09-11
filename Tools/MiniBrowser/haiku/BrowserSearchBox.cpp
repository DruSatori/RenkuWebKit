/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 */

#include "BrowserSearchBox.h"

#include "BrowserWindow.h"

#include <Button.h>
#include <GroupLayoutBuilder.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

// Intercept Escape (close) inside the entry's BTextView
filter_result BrowserSearchBox::SearchEntryKeyFilter(BMessage* message, BHandler**, BMessageFilter* filter)
{
    if (message->what != B_KEY_DOWN)
        return B_DISPATCH_MESSAGE;

    const char* bytes = nullptr;
    int32 modifiers = 0;
    if (message->FindString("bytes", &bytes) != B_OK || !bytes)
        return B_DISPATCH_MESSAGE;

    BLooper* looper = filter->Looper();
    if (!looper)
        return B_DISPATCH_MESSAGE;

    if (bytes[0] == B_ESCAPE) {
        looper->PostMessage(FIND_CLOSE);
        return B_SKIP_MESSAGE;
    }
    return B_DISPATCH_MESSAGE;
}

BrowserSearchBox::BrowserSearchBox()
    : BView("searchbox", B_WILL_DRAW)
{
    fEntry = new BTextControl("find_entry", "", "", new BMessage(FIND_NEXT));
    fEntry->SetModificationMessage(new BMessage(FIND_QUERY_CHANGED));

    fMatchLabel = new BStringView("find_count", "");
    fMatchLabel->SetExplicitMinSize(BSize(80, B_SIZE_UNSET));

    fPrevButton = new BButton("find_prev", "Previous", new BMessage(FIND_PREV));
    fNextButton = new BButton("find_next", "Next", new BMessage(FIND_NEXT));
    fCloseButton = new BButton("find_close", "Close", new BMessage(FIND_CLOSE));

    const float kSpacing = 5;
    SetLayout(new BGroupLayout(B_HORIZONTAL, kSpacing));
    AddChild(BGroupLayoutBuilder(B_HORIZONTAL, kSpacing)
        .Add(fEntry)
        .Add(fMatchLabel)
        .Add(fPrevButton)
        .Add(fNextButton)
        .Add(fCloseButton)
        .SetInsets(kSpacing, kSpacing, kSpacing, kSpacing)
    );
}

void BrowserSearchBox::AttachedToWindow()
{
    BView::AttachedToWindow();

    // Make sure entry-driven messages (Return, modification) reach the window not the app.
    fEntry->SetTarget(Window());
    fPrevButton->SetTarget(Window());
    fNextButton->SetTarget(Window());
    fCloseButton->SetTarget(Window());

    if (BTextView* tv = fEntry->TextView())
        tv->AddFilter(new BMessageFilter(B_KEY_DOWN, SearchEntryKeyFilter));
}

void BrowserSearchBox::FocusEntry()
{
    fEntry->MakeFocus(true);
    if (BTextView* tv = fEntry->TextView())
        tv->SelectAll();
}

void BrowserSearchBox::ClearEntry()
{
    fEntry->SetText("");
    fMatchLabel->SetText("");
}

const char* BrowserSearchBox::Query() const
{
    return fEntry->Text();
}

void BrowserSearchBox::HandOffFocusAfterEnter()
{
    if (BTextView* tv = fEntry->TextView(); tv && tv->IsFocus())
        fNextButton->MakeFocus(true);
}

void BrowserSearchBox::UpdateMatches(bool found, int32 count, int32 index)
{
    if (!found || count == 0) {
        fMatchLabel->SetText(fEntry->TextView()->TextLength() > 0 ? "No matches" : "");
        return;
    }
    BString label;
    // matchIndex is 0-based or -1 if the current position isn't on a match yet.
    if (index >= 0)
        label.SetToFormat("%d of %d", (int)(index + 1), (int)count);
    else
        label.SetToFormat("%d matches", (int)count);
    fMatchLabel->SetText(label.String());
}
