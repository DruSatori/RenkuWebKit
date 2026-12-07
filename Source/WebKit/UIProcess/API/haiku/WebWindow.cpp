/*
 * Copyright (C) 2007 Andrea Anzani <andrea.anzani@gmail.com>
 * Copyright (C) 2007 Ryan Leavengood <leavengood@gmail.com>
 * Copyright (C) 2009 Maxime Simon <simon.maxime@gmail.com>
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
 * Copyright (C) 2026 Dru Satori @ Druware Software Designs
 *
 * All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE COMPUTER, INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE COMPUTER, INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebWindow.h"

#include "WebView.h"
#include "WebViewConstants.h"

#include <Alert.h>
#include <Application.h>
#include <interface/Bitmap.h>
#include <Button.h>
#include <GridLayoutBuilder.h>
#include <GroupLayout.h>
#include <GroupLayoutBuilder.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>

#include <stdio.h>

namespace {

static constexpr uint32 kMsgPromptOK = 'jpok';

// The page's dialogs block only the page's window, not the whole application
// (BAlert's default feel). \a parent is the calling window.
int32 goModalTo(BAlert* alert, BWindow* parent)
{
    alert->SetFeel(B_MODAL_SUBSET_WINDOW_FEEL);
    alert->AddToSubset(parent);
    return alert->Go();
}

// window.prompt(): the page's text, a text field and Cancel/OK, modal to the
// page's window. Go() blocks that window's thread like BAlert::Go(), and
// keeps the window drawn meanwhile.
class PromptPanel : public BWindow {
public:
    PromptPanel(BWindow* parent, const BString& text, const BString& defaultValue)
        : BWindow(BRect(0, 0, 10, 10), "JavaScript", B_MODAL_WINDOW_LOOK, B_MODAL_SUBSET_WINDOW_FEEL,
            B_ASYNCHRONOUS_CONTROLS | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_CLOSE_ON_ESCAPE | B_AUTO_UPDATE_SIZE_LIMITS)
        , fParent(parent)
        , fDone(create_sem(0, "prompt panel"))
        , fAccepted(false)
    {
        float width = be_plain_font->StringWidth("M") * 30;
        BTextView* label = new BTextView("text");
        label->SetText(text.String());
        label->MakeEditable(false);
        label->MakeSelectable(false);
        label->SetWordWrap(true);
        label->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
        label->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));

        fTextControl = new BTextControl("value", nullptr, defaultValue.String(), nullptr);
        BButton* okButton = new BButton("OK", new BMessage(kMsgPromptOK));
        BButton* cancelButton = new BButton("Cancel", new BMessage(B_QUIT_REQUESTED));

        BLayoutBuilder::Group<>(this, B_VERTICAL)
            .SetInsets(B_USE_WINDOW_SPACING)
            .Add(label)
            .Add(fTextControl)
            .AddGroup(B_HORIZONTAL)
                .AddGlue()
                .Add(cancelButton)
                .Add(okButton)
            .End();

        SetDefaultButton(okButton);
        fTextControl->MakeFocus(true);
        fTextControl->TextView()->SelectAll();
    }

    ~PromptPanel()
    {
        delete_sem(fDone);
    }

    // Shows the panel until OK or Cancel, then quits it. Returns false for
    // Cancel, else the text in \a result.
    bool Go(BString& result)
    {
        AddToSubset(fParent);
        CenterIn(fParent->Frame());
        Show();
        status_t status;
        do {
            status = acquire_sem_etc(fDone, 1, B_RELATIVE_TIMEOUT, 50000);
            if (status == B_TIMED_OUT)
                fParent->UpdateIfNeeded();
        } while (status == B_TIMED_OUT || status == B_INTERRUPTED);

        Lock();
        bool accepted = fAccepted;
        result = fTextControl->Text();
        Quit();
        return accepted;
    }

    void MessageReceived(BMessage* message) override
    {
        if (message->what == kMsgPromptOK) {
            fAccepted = true;
            release_sem(fDone);
            return;
        }
        BWindow::MessageReceived(message);
    }

    // Cancel, Escape and the close button.
    bool QuitRequested() override
    {
        release_sem(fDone);
        return false;
    }

private:
    BWindow* fParent;
    BTextControl* fTextControl;
    sem_id fDone;
    bool fAccepted;
};

} // namespace

BWebWindow::BWebWindow(BRect frame, const char* title, window_look look,
        window_feel feel, uint32 flags, uint32 workspace)
    : BWindow(frame, title, look, feel, flags, workspace)
    , fWebView(0)
{
    SetLayout(new BGroupLayout(B_HORIZONTAL));

    // NOTE: Do NOT change these because you think Redo should be on Cmd-Y!
    AddShortcut('Z', B_COMMAND_KEY, new BMessage(B_UNDO), NULL);
    AddShortcut('Y', B_COMMAND_KEY, new BMessage(B_UNDO), NULL);
    AddShortcut('Z', B_COMMAND_KEY | B_SHIFT_KEY, new BMessage(B_REDO), NULL);
    AddShortcut('Y', B_COMMAND_KEY | B_SHIFT_KEY, new BMessage(B_REDO), NULL);
}

BWebWindow::~BWebWindow()
{
}

void BWebWindow::MessageReceived(BMessage* message)
{
    switch (message->what) {
    case LOAD_ONLOAD_HANDLE:
        // NOTE: Supposedly this notification is sent when the so-called
        // "onload" event has been passed and executed to scripts in the
        // site.
        break;
    case LOAD_DL_COMPLETED:
        // NOTE: All loading has finished. We currently handle this via
        // the progress notification. But it doesn't hurt to call the hook
        // one more time.
        LoadProgress(100, _WebViewForMessage(message));
        break;
    case LOAD_DOC_COMPLETED: {
        // NOTE: This events means the DOM document is ready.
        BString url;
        if (message->FindString("url", &url) == B_OK)
            LoadFinished(url, _WebViewForMessage(message));
        break;
    }
    case JAVASCRIPT_WINDOW_OBJECT_CLEARED:
        // NOTE: No idea what this event actually means.
        break;
    case NAVIGATION_REQUESTED: {
        BString url;
        if (message->FindString("url", &url) == B_OK) {
            NavigationRequested(url, _WebViewForMessage(message));
        }
        break;
    }
    case UPDATE_HISTORY: {
        BString url;
        if (message->FindString("url", &url) == B_OK)
            UpdateGlobalHistory(url);
        break;
    }
    case NEW_WINDOW_REQUESTED: {
        bool primaryAction = false;
        message->FindBool("primary", &primaryAction);
        BString url;
        if (message->FindString("url", &url) == B_OK)
            NewWindowRequested(url, primaryAction);
        break;
    }
    case NEW_PAGE_CREATED: {
        // The new view is not deleted before this message has been handled
        // (BWebView::_SendNewPage() waits for the reply).
        BWebView* view;
        if (message->FindPointer("view", reinterpret_cast<void**>(&view)) != B_OK)
        	break;
        BRect windowFrame;
        if (message->FindRect("frame", &windowFrame) != B_OK)
            windowFrame = _FrameForFeatures(message);
        bool modalDialog;
        if (message->FindBool("modal", &modalDialog) != B_OK)
        	modalDialog = false;
        bool resizable;
        if (message->FindBool("resizable", &resizable) != B_OK)
        	resizable = true;
        bool activate;
        if (message->FindBool("activate", &activate) != B_OK)
        	activate = true;

        NewPageCreated(view, windowFrame, modalDialog, resizable, activate);
        break;
    }
    case CLOSE_WINDOW_REQUESTED:
        CloseWindowRequested(_WebViewForMessage(message));
        break;
    case LOAD_NEGOTIATING: {
        BString url;
        if (message->FindString("url", &url) == B_OK) {
            LoadNegotiating(url, _WebViewForMessage(message));
        }
        break;
    }
    case LOAD_COMMITTED: {
        BString url;
        if (message->FindString("url", &url) == B_OK)
            LoadCommitted(url, _WebViewForMessage(message));
        break;
    }
    case LOAD_PROGRESS: {
        float progress;
        if (message->FindFloat("progress", &progress) == B_OK)
            LoadProgress(progress, _WebViewForMessage(message));
        break;
    }
    case LOAD_FAILED: {
        BString url;
        if (message->FindString("url", &url) == B_OK)
            LoadFailed(url, _WebViewForMessage(message));
        break;
    }
    case LOAD_FINISHED: {
        break;
    }
    case MAIN_DOCUMENT_ERROR: { 
        BString failingURL;
        BString localizedErrorString;
        if (message->FindString("url", &failingURL) == B_OK
        	&& message->FindString("error", &localizedErrorString) == B_OK) {
            MainDocumentError(failingURL, localizedErrorString,
                _WebViewForMessage(message));
        }
        break;
    }
    case TITLE_CHANGED: {
        BString title;
        if (message->FindString("title", &title) == B_OK)
            TitleChanged(title, _WebViewForMessage(message));
        break;
    }
    case ICON_RECEIVED: {
        // "icon" is the page's favicon at 16x16; none means it has none.
        BMessage archive;
        if (message->FindMessage("icon", &archive) == B_OK) {
            BBitmap icon(&archive);
            if (icon.InitCheck() == B_OK) {
                IconReceived(&icon, _WebViewForMessage(message));
                break;
            }
        }
        IconReceived(NULL, _WebViewForMessage(message));
        break;
    }
    case RESIZING_REQUESTED: {
        BRect rect;
        if (message->FindRect("rect", &rect) == B_OK)
            ResizeRequested(rect.Width(), rect.Height(), _WebViewForMessage(message));
        break;
    }
    case SET_STATUS_TEXT: {
        BString text;
        if (message->FindString("text", &text) == B_OK)
            StatusChanged(text, _WebViewForMessage(message));
        break;
    }
    case ADD_CONSOLE_MESSAGE: {
        BString source = message->FindString("source");
        int32 lineNumber = message->FindInt32("line");
        int32 columnNumber = message->FindInt32("column");
        BString text = message->FindString("string");
        printf("MESSAGE %s:%" B_PRId32 ":%" B_PRId32 ": %s\n", source.String(), lineNumber,
            columnNumber, text.String());

        break;
    }
    case SHOW_JS_ALERT: {
        // The engine waits for the reply, which BMessage sends when the
        // message is deleted, after the alert.
        BString text = message->FindString("text");
        BAlert* alert = new BAlert("JavaScript", text, "OK");
        alert->SetShortcut(0, B_ESCAPE);
        goModalTo(alert, this);
        break;
    }
    case SHOW_JS_CONFIRM: {
        BString text = message->FindString("text");
        BAlert* alert = new BAlert("JavaScript", text, "Cancel", "OK");
        alert->SetShortcut(0, B_ESCAPE);
        BMessage reply;
        reply.AddBool("result", goModalTo(alert, this) == 1);
        message->SendReply(&reply);
        break;
    }
    case SHOW_JS_PROMPT: {
        // No "result" in the reply is Cancel (prompt() returns null).
        BString result;
        PromptPanel* panel = new PromptPanel(this, message->FindString("text"),
            message->FindString("default"));
        BMessage reply;
        if (panel->Go(result))
            reply.AddString("result", result);
        message->SendReply(&reply);
        break;
    }
    case SHOW_BEFORE_UNLOAD_CONFIRM: {
        // The page asks before it is left (beforeunload). Its own text is
        // not shown: it could pretend to come from the browser.
        BAlert* alert = new BAlert("Leave page?",
            "This page is asking you to confirm that you want to leave. "
            "Changes you made may not be saved.",
            "Stay on page", "Leave page", NULL, B_WIDTH_AS_USUAL,
            B_WARNING_ALERT);
        alert->SetShortcut(0, B_ESCAPE);
        BMessage reply;
        reply.AddBool("result", goModalTo(alert, this) == 1);
        message->SendReply(&reply);
        break;
    }
    case UPDATE_NAVIGATION_INTERFACE: {
        bool canGoBackward = false;
        bool canGoForward = false;
        bool canStop = false;
        message->FindBool("can go backward", &canGoBackward);
        message->FindBool("can go forward", &canGoForward);
        message->FindBool("can stop", &canStop);
        NavigationCapabilitiesChanged(canGoBackward, canGoForward, canStop, _WebViewForMessage(message));
        break;
    }
    case AUTHENTICATION_CHALLENGE: {
        BString text;
        bool rememberCredentials = false;
        uint32 failureCount = 0;
        BString user;
        BString password;

        message->FindString("text", &text);
        message->FindString("user", &user);
        message->FindString("password", &password);
        message->FindUInt32("failureCount", &failureCount);

        if (!AuthenticationChallenge(text, user, password, rememberCredentials,
                failureCount, _WebViewForMessage(message))) {
            message->SendReply((uint32)0);
            break;
        }

        BMessage reply;
        reply.AddString("user", user);
        reply.AddString("password", password);
        reply.AddBool("rememberCredentials", rememberCredentials);
        message->SendReply(&reply);
        break;
    }
    case SSL_CERT_ERROR: {
        BString text;

        message->FindString("text", &text);

        BAlert* alert = new BAlert("Unsecure SSL certificate", text,
            "Continue", "Stop", NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
        // The text includes what the certificate says about itself.
        // Continue accepts this certificate for the host until quit.

        int button = alert->Go();
        BMessage reply;
        reply.AddBool("continue", button == 0);
        message->SendReply(&reply);
        break;
    }


    case TOOLBARS_VISIBILITY: {
        bool flag;
        if (message->FindBool("flag", &flag) == B_OK)
            SetToolBarsVisible(flag, _WebViewForMessage(message));
        break;
    }
    case STATUSBAR_VISIBILITY: {
        bool flag;
        if (message->FindBool("flag", &flag) == B_OK)
            SetStatusBarVisible(flag, _WebViewForMessage(message));
        break;
    }
    case MENUBAR_VISIBILITY: {
        bool flag;
        if (message->FindBool("flag", &flag) == B_OK)
            SetMenuBarVisible(flag, _WebViewForMessage(message));
        break;
    }
    case SET_RESIZABLE: {
        bool flag;
        if (message->FindBool("flag", &flag) == B_OK)
            SetResizable(flag, _WebViewForMessage(message));
        break;
    }

    case B_MOUSE_WHEEL_CHANGED:
    	if (fWebView)
        	fWebView->MessageReceived(message);
        break;

    default:
        BWindow::MessageReceived(message);
        break;
    }
}

bool BWebWindow::QuitRequested()
{
    // Do this here, so WebKit tear down happens earlier.
    if (fWebView)
        fWebView->Shutdown();

    return true;
}

// #pragma mark -

void BWebWindow::SetCurrentWebView(BWebView* view)
{
	fWebView = view;
}

BWebView* BWebWindow::CurrentWebView() const
{
	return fWebView;
}

// #pragma mark - Notification API

void BWebWindow::NavigationRequested(const BString& /*url*/, BWebView* /*view*/)
{
}

void BWebWindow::NewWindowRequested(const BString& /*url*/, bool /*primaryAction*/)
{
}

void BWebWindow::NewPageCreated(BWebView* view, BRect windowFrame,
    bool modalDialog, bool resizable, bool /*activate*/)
{
	if (!windowFrame.IsValid())
		windowFrame = Frame().OffsetByCopy(10, 10);

	uint32 flags = Flags();

	window_look look;
	window_feel feel;
	if (modalDialog) {
		feel = B_MODAL_APP_WINDOW_FEEL;
		look = B_BORDERED_WINDOW_LOOK;
	} else {
	    look = B_TITLED_WINDOW_LOOK;
	    feel = B_NORMAL_WINDOW_FEEL;
	}
	if (!resizable)
		flags |= B_NOT_RESIZABLE;

    BWebWindow* window = new BWebWindow(windowFrame, "WebKit window",
        look, feel, flags);

    window->AddChild(view);
    window->SetCurrentWebView(view);

    window->Show();
}

void BWebWindow::CloseWindowRequested(BWebView* /*view*/)
{
    PostMessage(B_QUIT_REQUESTED);
}

void BWebWindow::LoadNegotiating(const BString& /*url*/, BWebView* /*view*/)
{
}

void BWebWindow::LoadCommitted(const BString& /*url*/, BWebView* /*view*/)
{
}

void BWebWindow::LoadProgress(float /*progress*/, BWebView* /*view*/)
{
}

void BWebWindow::LoadFailed(const BString& /*url*/, BWebView* /*view*/)
{
}

void BWebWindow::LoadFinished(const BString& /*url*/, BWebView* /*view*/)
{
}

void BWebWindow::MainDocumentError(const BString& failingURL,
	const BString& localizedDescription, BWebView* /*view*/)
{
    BString errorString("Error loading ");
    errorString << failingURL;
    errorString << ":\n\n";
    errorString << localizedDescription;
    BAlert* alert = new BAlert("Main document error", errorString.String(),
        "OK");
    alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
    alert->Go(NULL);
}

void BWebWindow::TitleChanged(const BString& title, BWebView* /*view*/)
{
    SetTitle(title.String());
}

void BWebWindow::IconReceived(const BBitmap* /*icon*/, BWebView* /*view*/)
{
}

void BWebWindow::ResizeRequested(float width, float height, BWebView* /*view*/)
{
    ResizeTo(width, height);
}

void BWebWindow::SetToolBarsVisible(bool /*flag*/, BWebView* /*view*/)
{
}

void BWebWindow::SetStatusBarVisible(bool /*flag*/, BWebView* /*view*/)
{
}

void BWebWindow::SetMenuBarVisible(bool /*flag*/, BWebView* /*view*/)
{
}

void BWebWindow::SetResizable(bool flag, BWebView* /*view*/)
{
    if (flag)
        SetFlags(Flags() & ~B_NOT_RESIZABLE);
    else
        SetFlags(Flags() | B_NOT_RESIZABLE);
}

void BWebWindow::StatusChanged(const BString& /*statusText*/, BWebView* /*view*/)
{
}

void BWebWindow::NavigationCapabilitiesChanged(bool /*canGoBackward*/,
    bool /*canGoForward*/, bool /*canStop*/, BWebView* /*view*/)
{
}

void BWebWindow::UpdateGlobalHistory(const BString& /*url*/)
{
}

bool BWebWindow::AuthenticationChallenge(BString /*message*/,
    BString& /*inOutUser*/,	BString& /*inOutPassword*/,
    bool& /*inOutRememberCredentials*/, uint32 /*failureCount*/,
    BWebView* /*view*/)
{
	return false;
}

// #pragma mark - private

// window.open's left/top/width/height features, applied to a copy of this
// window's frame offset by 10, like WebKitLegacy's ChromeClient did. Invalid
// if the script gave none.
BRect BWebWindow::_FrameForFeatures(const BMessage* message) const
{
    float x, y, width, height;
    bool hasX = message->FindFloat("x", &x) == B_OK;
    bool hasY = message->FindFloat("y", &y) == B_OK;
    bool hasWidth = message->FindFloat("width", &width) == B_OK;
    bool hasHeight = message->FindFloat("height", &height) == B_OK;
    if (!hasX && !hasY && !hasWidth && !hasHeight)
        return BRect();

    BRect frame = Frame().OffsetByCopy(10, 10);
    if (hasX)
        frame.OffsetTo(x, frame.top);
    if (hasY)
        frame.OffsetTo(frame.left, y);
    if (hasWidth)
        frame.right = frame.left + width - 1;
    if (hasHeight)
        frame.bottom = frame.top + height - 1;
    return frame;
}

BWebView* BWebWindow::_WebViewForMessage(const BMessage* message) const
{
	// Default to the current BWebView, if there is none in the message.
	BWebView* view = fWebView;
	message->FindPointer("view", reinterpret_cast<void**>(&view));
	return view;
}

