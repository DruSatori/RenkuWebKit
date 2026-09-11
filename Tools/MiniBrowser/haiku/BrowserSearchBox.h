/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 */

#ifndef BrowserSearchBox_H
#define BrowserSearchBox_H

#include <MessageFilter.h>
#include <View.h>

class BButton;
class BStringView;
class BTextControl;

class BrowserSearchBox : public BView {
public:
    BrowserSearchBox();

    void AttachedToWindow() override;

    void FocusEntry();
    void ClearEntry();
    const char* Query() const;

    void UpdateMatches(bool found, int32 count, int32 index);

    // After Enter in the entry, shift focus to the "Next" button
    void HandOffFocusAfterEnter();

private:
    static filter_result SearchEntryKeyFilter(BMessage*, BHandler**, BMessageFilter*);

    BTextControl* fEntry { nullptr };
    BStringView* fMatchLabel { nullptr };
    BButton* fPrevButton { nullptr };
    BButton* fNextButton { nullptr };
    BButton* fCloseButton { nullptr };
};

#endif // BrowserSearchBox_H
