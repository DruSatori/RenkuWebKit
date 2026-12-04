/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "cmakeconfig.h"
#include "BrowserSearchBox.h"
#include "BrowserWindow.h"
#include "MiniBrowserIcons.h"

#include <interface/StringView.h>
#include <Bitmap.h>
#include <Button.h>
#include <CardLayout.h>
#include <Clipboard.h>
#include <ControlLook.h>
#include <Entry.h>
#include <GridLayoutBuilder.h>
#include <GridView.h>
#include <GroupLayout.h>
#include <GroupLayoutBuilder.h>
#include <IconUtils.h>
#include <InterfaceDefs.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <Path.h>
#include <GroupView.h>
#include <Screen.h>
#include <SeparatorView.h>
#include <SpaceLayoutItem.h>
#include <SplitView.h>
#include <StatusBar.h>
#include <StringView.h>
#include <TabView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Url.h>

#include "WebViewConstants.h"
#include "WebView.h"
#include "WebViewBase.h"
#include "public/WebPage.h"

#include <wtf/RunLoop.h>

namespace {

BBitmap* RenderVectorIcon(const uint8* data, size_t size)
{
    const BSize iconSize = BControlLook::ComposeIconSize(32);
    BBitmap* bitmap = new BBitmap(BRect(BPoint(0, 0), iconSize), 0, B_RGBA32);
    if (bitmap->InitCheck() != B_OK
        || BIconUtils::GetVectorIcon(data, size, bitmap) != B_OK) {
        delete bitmap;
        return nullptr;
    }
    return bitmap;
}

}  // namespace

// BrowserTabView

BrowserTabView::BrowserTabView(const char* name)
	: BTabView(name)
{
}

void BrowserTabView::Select(int32 index)
{
	BTabView::Select(index);
	if (Window())
		Window()->PostMessage(new BMessage(TAB_CHANGED));
}

// BrowserWindow

BrowserWindow::BrowserWindow()
	: BWindow(BRect(100,100,800,800),"MiniBrowser",
		B_DOCUMENT_WINDOW_LOOK,B_NORMAL_WINDOW_FEEL,
		B_AUTO_UPDATE_SIZE_LIMITS | B_ASYNCHRONOUS_CONTROLS
		| B_QUIT_ON_WINDOW_CLOSE ),
        fTabView(NULL),
        fSplitView(NULL),
        fInspectorHost(NULL),
        fClosing(false),
        m_searchBox(NULL)
{
	SetLayout(new BGroupLayout(B_HORIZONTAL));

	m_menuBar = new BMenuBar("Main menu");
	BMenu* menu = new BMenu("Window");
	BMessage* newWindowMessage = new BMessage(NEW_WINDOW);
	newWindowMessage->AddString("url", "");
	BMenuItem* newItem = new BMenuItem("New window", newWindowMessage, 'N');
	menu->AddItem(newItem);
	newItem->SetTarget(be_app);

	BMenuItem* newTabItem = new BMenuItem("New tab", new BMessage(NEW_TAB), 'T');
	menu->AddItem(newTabItem);
	newTabItem->SetTarget(be_app);
	menu->AddItem(new BMenuItem("Open location", new BMessage(OPEN_LOCATION), 'L'));

	menu->AddSeparatorItem();
	BMenuItem* closeWindowItem = new BMenuItem("Close window",
		new BMessage(B_QUIT_REQUESTED), 'W', B_COMMAND_KEY | B_SHIFT_KEY);
	menu->AddItem(closeWindowItem);
	BMenuItem* closeTabItem = new BMenuItem("Close tab", new BMessage(CLOSE_TAB), 'W');
	menu->AddItem(closeTabItem);

	menu->AddSeparatorItem();
	menu->AddItem(new BMenuItem("Inspect page", new BMessage(OPEN_INSPECTOR), 'I'));
	menu->AddItem(new BMenuItem("Save page", new BMessage(SAVE_PAGE), 'S'));
	menu->AddSeparatorItem();
	BMenuItem* quitItem = new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED), 'Q');
	menu->AddItem(quitItem);
	quitItem->SetTarget(be_app);
	m_menuBar->AddItem(menu);

	menu = new BMenu("Edit");
	menu->AddItem(new BMenuItem("Cut", new BMessage(EDIT_CUT), 'X'));
	menu->AddItem(new BMenuItem("Copy", new BMessage(EDIT_COPY), 'C'));
	menu->AddItem(new BMenuItem("Paste", new BMessage(EDIT_PASTE), 'V'));
	menu->AddSeparatorItem();
	menu->AddItem(new BMenuItem("Find in page", new BMessage(FIND_TOGGLE), 'F'));
	m_menuBar->AddItem(menu);

	menu = new BMenu("View");
	menu->AddItem(new BMenuItem("Zoom in", new BMessage(ZOOM_IN), '+'));
	menu->AddItem(new BMenuItem("Zoom out", new BMessage(ZOOM_OUT), '-'));
	menu->AddItem(new BMenuItem("Actual size", new BMessage(ZOOM_RESET), '0'));
	menu->AddSeparatorItem();
	fFullscreenItem = new BMenuItem("Full screen",
		new BMessage(TOGGLE_FULLSCREEN), B_RETURN, B_COMMAND_KEY | B_SHIFT_KEY);
	menu->AddItem(fFullscreenItem);
	m_menuBar->AddItem(menu);


	m_BackButton = new BButton("", "Back", new BMessage(GO_BACK));
	m_ForwardButton = new BButton("", "Forward", new BMessage(GO_FORWARD));
	m_StopButton = new BButton("", "Stop", new BMessage(STOP));

	// SetIcon() adopts the bitmap
	struct { BButton* button; const uint8* data; size_t size; const char* tooltip; }
		iconButtons[] = {
			{ m_BackButton,    kIconBack,    kIconBackSize,    "Back" },
			{ m_ForwardButton, kIconForward, kIconForwardSize, "Forward" },
			{ m_StopButton,    kIconStop,    kIconStopSize,    "Stop" },
		};
	for (auto& entry : iconButtons) {
		if (BBitmap* icon = RenderVectorIcon(entry.data, entry.size)) {
			entry.button->SetIcon(icon);
			entry.button->SetLabel("");
			delete icon;
		}
		entry.button->SetToolTip(entry.tooltip);
	}

	m_url = new BTextControl("url", "", "", new BMessage(GOTO_URL));

	m_goButton = new BButton("", "Go", new BMessage(GOTO_URL));

	m_goButton->SetTarget(this);
	m_BackButton->SetTarget(this);
	m_ForwardButton->SetTarget(this);
	m_StopButton->SetTarget(this);

	m_statusText = new BStringView("status", "");
	m_statusText->SetAlignment(B_ALIGN_LEFT);
	m_statusText->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	m_statusText->SetExplicitMinSize(BSize(150, 12));

	BFont font(be_plain_font);
	font.SetSize(ceilf(font.Size() * 0.8));
	m_statusText->SetFont(&font, B_FONT_SIZE);

	m_loadingProgressBar = new BStatusBar("progress");
	m_loadingProgressBar->SetMaxValue(100);
	m_loadingProgressBar->Hide();
	m_loadingProgressBar->SetBarHeight(12);

	m_url->MakeFocus(true);

	fNonFullscreenLook = Look();
	fNonFullscreenFlags = Flags();
}

BrowserWindow::~BrowserWindow()
{
}

void BrowserWindow::FrameResized(float width, float height)
{
	BWindow::FrameResized(width, height);
	UpdateTabWidths();
}

void BrowserWindow::UpdateTabWidths()
{
	if (!fTabView || fWebViews.empty())
		return;

	int32 tabCount = fTabView->CountTabs();
	if (tabCount == 0)
		return;

	float availableWidth = fTabView->Bounds().Width();
	float tabPadding = 30;
	float maxLabelWidth = (availableWidth / tabCount) - tabPadding;
	if (maxLabelWidth < 30)
		maxLabelWidth = 30;

	BFont font;
	fTabView->GetFont(&font);

	for (int32 i = 0; i < tabCount && i < (int32)fWebViews.size(); i++) {
		BTab* tab = fTabView->TabAt(i);
		if (!tab)
			continue;

		BString label = fWebViews[i]->MainFrameTitle();
		if (label.IsEmpty())
			label = "New Tab";

		font.TruncateString(&label, B_TRUNCATE_END, maxLabelWidth);
		tab->SetLabel(label.String());
	}

	fTabView->Invalidate();
}

bool BrowserWindow::QuitRequested()
{
    // Second entry: the main-thread teardown finished and re-posted B_QUIT_REQUESTED
	// so ~BWindow can now cascade safely.
    if (fClosing)
        return BWindow::QuitRequested();

    if (!BWindow::QuitRequested())
        return false;

    // WebKit teardown needs the main thread
    fClosing = true;
    if (!IsHidden())
        Hide();

    // Kill NetworkProcess once for the app; it is shared across all tabs.
    BWebPage::ShutdownOnce();

    // Remove tabs first
    while (fTabView->CountTabs() > 0)
        fTabView->RemoveTab(0);

    auto webViews = std::move(fWebViews);
    fWebViews.clear();

	// Shut down each view on the main thread, then ask to close again.
    BLooper* self = this;
    WTF::RunLoop::mainSingleton().dispatch([self, webViews = std::move(webViews)]() mutable {
        for (auto* webView : webViews)
            webView->Shutdown();
        // Enqueued after Shutdown()'s own dispatches — RunLoop drains its queue FIFO,
        // so the pages are closed and the views released before we re-post B_QUIT_REQUESTED.
        WTF::RunLoop::mainSingleton().dispatch([self] {
            self->PostMessage(B_QUIT_REQUESTED);
        });
    });

    return false;
}

void BrowserWindow::Construct(BWebView* webView)
{
	m_StopButton->SetEnabled(false);

	fTabView = new BrowserTabView("tabs");
	fTabView->SetBorder(B_NO_BORDER);

	fWebViews.push_back(webView);
	fTabView->AddTab(webView);
	BTab* tab = fTabView->TabAt(0);
	if (tab)
		tab->SetLabel("New Tab");

    // WebInspector frontend
    fInspectorHost = new BView("inspector_host", B_WILL_DRAW);
    fInspectorHost->SetLayout(new BCardLayout());

    BView* firstCard = new BView("inspector_card", B_WILL_DRAW);
    firstCard->SetLayout(new BGroupLayout(B_VERTICAL));
    fInspectorHost->AddChild(firstCard);
    fInspectorCards.push_back(firstCard);
    static_cast<BCardLayout*>(fInspectorHost->GetLayout())->SetVisibleItem(int32(0));

    fSplitView = new BSplitView(B_VERTICAL, 0);
    fSplitView->AddChild(fTabView);
    fSplitView->AddChild(fInspectorHost);
    fSplitView->SetCollapsible(1, true);
    fSplitView->SetItemCollapsed(1, true);

    webView->setInspectorHostView(firstCard);

    m_searchBox = new BrowserSearchBox();

	const float kInsetSpacing = 5;
	const float kElementSpacing = 7;

	// Wrap nav bar in a BGridView so we can Hide()/Show() it in fullscreen.
	BGridView* navBar = new BGridView(kElementSpacing, kElementSpacing);
	BGridLayoutBuilder(navBar->GridLayout())
		.Add(m_BackButton, 0, 0)
		.Add(m_ForwardButton, 1, 0)
		.Add(m_StopButton, 2, 0)
		.Add(m_url, 3, 0)
		.Add(m_goButton, 4, 0)
		.SetInsets(kInsetSpacing, kInsetSpacing, kInsetSpacing, kInsetSpacing);
	fNavBar = navBar;

	fSeparator = new BSeparatorView(B_HORIZONTAL, B_PLAIN_BORDER);

	BGroupView* statusBar = new BGroupView(B_HORIZONTAL, kElementSpacing);
	BGroupLayoutBuilder(statusBar->GroupLayout())
		.Add(m_statusText)
		.Add(m_loadingProgressBar, 0.2)
		.AddStrut(12 - kElementSpacing)
		.SetInsets(kInsetSpacing, 0, kInsetSpacing, 0);
	fStatusBar = statusBar;

	// No spacing between rows: the nav bar and status bar bring their own insets.
	AddChild(BGroupLayoutBuilder(B_VERTICAL, 0)
		.Add(m_menuBar)
		.Add(fNavBar)
		.Add(fSeparator)
		.Add(fSplitView)
		.Add(m_searchBox)
		.Add(fStatusBar)
	);

	// Hidden until Find is opened — must hide after AddChild so the layout
	// collapses the row (
	m_searchBox->Hide();
}

void BrowserWindow::AddTab(BWebView* webView)
{
	fWebViews.push_back(webView);
	fTabView->AddTab(webView);

    BView* card = nullptr;
    if (fInspectorHost) {
        card = new BView("inspector_card", B_WILL_DRAW);
        card->SetLayout(new BGroupLayout(B_VERTICAL));
        fInspectorHost->AddChild(card);
        webView->setInspectorHostView(card);
    }
    fInspectorCards.push_back(card);
        
	int32 newIndex = fTabView->CountTabs() - 1;
	BTab* tab = fTabView->TabAt(newIndex);
	if (tab)
		tab->SetLabel("New Tab");

	fTabView->Select(newIndex);
	UpdateTabWidths();

	m_url->MakeFocus(true);
	m_url->SetText("");
}

void BrowserWindow::CloseTab(int32 index)
{
	if (index < 0 || index >= (int32)fWebViews.size())
		return;

	if (fWebViews.size() <= 1) {
		PostMessage(B_QUIT_REQUESTED);
		return;
	}

	BWebView* webView = fWebViews[index];

    // Order matters: detaching first would desync BTabView's BCardLayout
    // index and evict the wrong tab's view
	fTabView->RemoveTab(index);
	if (webView->Parent())
		webView->RemoveSelf();
	webView->Shutdown();
	fWebViews.erase(fWebViews.begin() + index);

        if (index < (int32)fInspectorCards.size()) {
                BView* card = fInspectorCards[index];
                if (card && card->Parent() == fInspectorHost)
                        fInspectorHost->RemoveChild(card);
                fInspectorCards.erase(fInspectorCards.begin() + index);
        }
        
	UpdateUIForActiveTab();
	UpdateTabWidths();
}

BWebView* BrowserWindow::ActiveWebView()
{
	if (fTabView == NULL || fWebViews.empty())
		return NULL;

	int32 index = fTabView->Selection();
	if (index < 0 || index >= (int32)fWebViews.size())
		return NULL;

	return fWebViews[index];
}

int32 BrowserWindow::TabIndexForWebView(BWebView* webView)
{
	for (int32 i = 0; i < (int32)fWebViews.size(); i++) {
		if (fWebViews[i] == webView)
			return i;
	}
	return -1;
}

void BrowserWindow::UpdateUIForActiveTab()
{
	BWebView* webView = ActiveWebView();
	if (!webView)
		return;

	ChangeUrl(webView->MainFrameURL());

	BString title = webView->MainFrameTitle();
	if (!title.IsEmpty())
		ChangeTitle(title);
	else
		SetTitle("MiniBrowser");

	// Stop button and progress bar follow from the notifications this resends.
	SetStatus("");
	webView->WebPage()->ResendNotifications();
}

void BrowserWindow::MessageReceived(BMessage* message)
{
	switch(message->what) {
		case GOTO_URL:
		{
			const char* url;
			if (message->FindString("url", &url) == B_OK)
				ChangeUrl(url);
			BWebView* webView = ActiveWebView();
			if (webView) {
				SetStatus(m_url->Text());
				webView->LoadURL(m_url->Text(), false);
			}
			break;
		}

		case GO_BACK:
			if (BWebView* webView = ActiveWebView())
				webView->GoBack();
			break;

		case GO_FORWARD:
			if (BWebView* webView = ActiveWebView())
				webView->GoForward();
			break;

		case LOAD_COMMITTED:
		{
			BWebView* source;
			if (message->FindPointer("view", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				ChangeUrl(message->GetString("url", ""));
				SetStatus("loading");
				m_StopButton->SetEnabled(true);
			}
			break;
		}

		case LOAD_DOC_COMPLETED:
		case LOAD_FAILED:
		{
			BWebView* source;
			if (message->FindPointer("view", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				SetStatus(message->what == LOAD_FAILED ? "failed" : "finished");
				LoadingProgress(1);
				m_StopButton->SetEnabled(false);
			}
			break;
		}

		case LOAD_NEGOTIATING:
		{
			const char* url;
			BWebView* source;
			if (message->FindString("url", &url) == B_OK
				&& message->FindPointer("view", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				ChangeUrl(url);
			}
			break;
		}

		case LOAD_PROGRESS:
		{
			float progress;
			BWebView* source;
			if (message->FindFloat("progress", &progress) == B_OK
				&& message->FindPointer("view", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				LoadingProgress(progress / 100);
			}
			break;
		}

		case UPDATE_NAVIGATION_INTERFACE:
		{
			BWebView* source;
			if (message->FindPointer("view", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				m_StopButton->SetEnabled(message->GetBool("can stop", false));
			}
			break;
		}

		case TITLE_CHANGED:
		{
			BWebView* source;
			if (message->FindPointer("view", (void**)&source) == B_OK) {
				UpdateTabWidths();
				if (source == ActiveWebView()) {
					const char* title;
					message->FindString("title", &title);
					ChangeTitle(title);
				}
			}
			break;
		}

        case TAB_CHANGED:
        {
            UpdateUIForActiveTab();

            // Swap the visible inspector card to match the active tab, and
            // collapse the pane if the active tab has no inspector open.
            if (fInspectorHost && fSplitView) {
                int32 activeIdx = fTabView->Selection();
                if (activeIdx >= 0
                    && activeIdx < (int32)fInspectorCards.size()) {
                    if (auto* cards = dynamic_cast<BCardLayout*>(
                            fInspectorHost->GetLayout())) {
                        cards->SetVisibleItem(activeIdx);
                    }
                    BView* activeCard = fInspectorCards[activeIdx];
                    bool hasInspector = activeCard
                        && activeCard->CountChildren() > 0;
                    if (fSplitView->IsItemCollapsed(1) == hasInspector)
                        fSplitView->SetItemCollapsed(1, !hasInspector);
                }
            }
            break;
        }

		case NEW_TAB:
		{
			BWebView* newWebView;
			if (message->FindPointer("webview", (void**)&newWebView) == B_OK) {
				AddTab(newWebView);
				const char* url;
				if (message->FindString("url", &url) == B_OK && url != NULL
					&& url[0] != '\0') {
					newWebView->LoadURL(url, false);
				}
			}
			break;
		}

		case CLOSE_TAB:
		{
			int32 index = fTabView->Selection();
			CloseTab(index);
			break;
		}

        case OPEN_INSPECTOR:
        {
            BWebView* webView = ActiveWebView();
            if (webView)
                webView->toggleInspector();
            break;
        }

        case ZOOM_IN:
        {
            BWebView* webView = ActiveWebView();
            if (webView)
                webView->IncreaseZoomFactor(false);
            break;
        }

        case ZOOM_OUT:
        {
            BWebView* webView = ActiveWebView();
            if (webView)
                webView->DecreaseZoomFactor(false);
            break;
        }

        case ZOOM_RESET:
        {
            BWebView* webView = ActiveWebView();
            if (webView)
                webView->ResetZoomFactor();
            break;
        }

        case EDIT_CUT:
        case EDIT_COPY:
        case EDIT_PASTE:
        {
            // Route to the currently focused view so shortcuts work in the URL bar
            // (BTextView) and in any BWebView — including the inspector's, which
            // lives in a separate WebViewBase and is not returned by ActiveWebView().
            BView* focus = CurrentFocus();
            if (auto* webView = dynamic_cast<WebKit::WebViewBase*>(focus)) {
                if (message->what == EDIT_CUT)
                    webView->cut();
                else if (message->what == EDIT_COPY)
                    webView->copy();
                else
                    webView->paste();
            } else if (auto* textView = dynamic_cast<BTextView*>(focus)) {
                if (message->what == EDIT_CUT)
                    textView->Cut(be_clipboard);
                else if (message->what == EDIT_COPY)
                    textView->Copy(be_clipboard);
                else
                    textView->Paste(be_clipboard);
            }
            break;
        }

        case ZOOM_REQUESTED:
        {
            float deltaY = 0.0f;
            if (message->FindFloat("delta_y", &deltaY) != B_OK || deltaY == 0.0f)
                break;
            BWebView* webView = ActiveWebView();
            if (!webView)
                break;
            // Mouse wheel: positive delta_y = scroll down = zoom out.
            if (deltaY < 0)
                webView->IncreaseZoomFactor(false);
            else
                webView->DecreaseZoomFactor(false);
            break;
        }
        case FIND_TOGGLE:
        {
            if (!m_searchBox)
                break;
            // Toggle: open when hidden
            if (m_searchBox->IsHidden()) {
                m_searchBox->Show();
                m_searchBox->FocusEntry();
                // Re-issue query if there's already text (from a prior open).
                if (BWebView* webView = ActiveWebView()) {
                    const char* q = m_searchBox->Query();
                    if (q && q[0] != '\0')
                        webView->findString(q, false, true);
                }
            }
            // Close otherwise
            else {
                if (BWebView* webView = ActiveWebView())
                    webView->hideFindUI();
                m_searchBox->Hide();
                m_url->MakeFocus(true);
            }
            break;
        }

        case FIND_CLOSE:
        {
            if (BWebView* webView = ActiveWebView())
                webView->hideFindUI();
            if (m_searchBox && !m_searchBox->IsHidden())
                m_searchBox->Hide();
            m_url->MakeFocus(true);
            break;
        }

        case FIND_QUERY_CHANGED:
        {
            if (!m_searchBox)
                break;
            const char* q = m_searchBox->Query();
            BWebView* webView = ActiveWebView();
            if (!webView)
                break;
            if (!q || q[0] == '\0') {
                webView->hideFindUI();
                m_searchBox->UpdateMatches(false, 0, -1);
            } else {
                webView->findString(q, false, true);
            }
            break;
        }

        case FIND_NEXT:
        case FIND_PREV:
        {
            if (!m_searchBox)
                break;
            const char* q = m_searchBox->Query();
            if (!q || q[0] == '\0')
                break;
            BWebView* webView = ActiveWebView();
            if (!webView)
                break;
            webView->findString(q, message->what == FIND_PREV, false);
            if (message->what == FIND_NEXT)
                m_searchBox->HandOffFocusAfterEnter();
            break;
        }

        case PAGE_TAB_OUT:
        {
            int32 direction = 0;
            message->FindInt32("direction", &direction);
            // Forward tab out of the page: hand focus to the find bar's
            // entry if it's open, otherwise fall back to the URL bar.
            // Backward always goes to the URL bar.
            if (direction == 0 && m_searchBox && !m_searchBox->IsHidden())
                m_searchBox->FocusEntry();
            else
                m_url->MakeFocus(true);
            break;
        }

        case DID_UPDATE_FIND_MATCHES:
        {
            BWebView* source;
            if (message->FindPointer("webview", (void**)&source) != B_OK
                || source != ActiveWebView() || !m_searchBox)
                break;
            bool found = false;
            int32 count = 0;
            int32 index = -1;
            message->FindBool("found", &found);
            message->FindInt32("match_count", &count);
            message->FindInt32("match_index", &index);
            m_searchBox->UpdateMatches(found, count, index);
            break;
        }

        case INSPECTOR_PANE_SHOW:
        {
            if (fSplitView) {
                if (fSplitView->ItemWeight((int32)1) <= 0.0f)
                    fSplitView->SetItemWeight(1, 1.0f, true);
                if (fSplitView->IsItemCollapsed(1))
                    fSplitView->SetItemCollapsed(1, false);
            }
            break;
        }

        case INSPECTOR_PANE_HIDE:
        {
            if (fSplitView && !fSplitView->IsItemCollapsed(1)) {
                int32 activeIdx = fTabView ? fTabView->Selection() : -1;
                BView* activeCard = (activeIdx >= 0
                    && activeIdx < (int32)fInspectorCards.size())
                    ? fInspectorCards[activeIdx] : nullptr;
                if (!activeCard || activeCard->CountChildren() == 0)
                    fSplitView->SetItemCollapsed(1, true);
            }
            break;
        }

		case STOP:
		{
		    SetStatus("cancelling");
		    m_StopButton->SetEnabled(false);
		    BWebView* webView = ActiveWebView();
		    if (webView)
		        webView->StopLoading();
		    break;
		}

		case OPEN_LOCATION:
		{
			m_url->MakeFocus(true);
			m_url->TextView()->SelectAll();
			break;
		}

		case TOGGLE_FULLSCREEN:
			ToggleFullscreen();
			break;

		case WebKit::kMsgWebViewEnterFullScreen:
			EnterFullscreen();
			break;

		case WebKit::kMsgWebViewExitFullScreen:
			ExitFullscreen();
			break;

		case NEW_WINDOW_REQUESTED:
			// A link to open in a new tab (middle click, context menu).
			be_app->PostMessage(message);
			break;

		case B_SIMPLE_DATA:
		case B_REFS_RECEIVED:
		{
			// Forward all refs to the app so each one opens in a new tab.
			type_code type;
			int32 countFound;
			if (message->GetInfo("refs", &type, &countFound) != B_OK
				|| type != B_REF_TYPE) {
				BWindow::MessageReceived(message);
				break;
			}

			BMessage refsMsg(B_REFS_RECEIVED);
			entry_ref ref;
			for (int32 i = 0; i < countFound; i++) {
				if (message->FindRef("refs", i, &ref) == B_OK)
					refsMsg.AddRef("refs", &ref);
			}
			be_app->PostMessage(&refsMsg);
			break;
		}

		default:
			BWindow::MessageReceived(message);
	}
}

void BrowserWindow::SetStatus(const char* str)
{
	m_statusText->SetText(str);
}

void BrowserWindow::ChangeUrl(const char* url)
{
	m_url->SetText(url);
}

void BrowserWindow::LoadingProgress(double value)
{
	double percent = value * 100;

	// Hide while idle (percent == 0 happens when PageLoadState resets after
	// didFinishNavigation) or once the load has completed (percent >= 100).
	if (percent <= 0 || percent >= 100) {
		if (!m_loadingProgressBar->IsHidden())
			m_loadingProgressBar->Hide();
		return;
	}

	if (m_loadingProgressBar->IsHidden())
		m_loadingProgressBar->Show();

	m_loadingProgressBar->SetTo(percent);
}

void BrowserWindow::ChangeTitle(const char* title)
{
	SetTitle(title);
}

void BrowserWindow::DispatchMessage(BMessage* message, BHandler* target)
{
	// Function keys share B_FUNCTION_KEY in "bytes" — AddShortcut() can't
	// distinguish them, so intercept F11 here via the "key" field instead.
	if (message->what == B_KEY_DOWN) {
		const char* bytes;
		int32 key;
		if (message->FindString("bytes", &bytes) == B_OK
			&& bytes[0] == B_FUNCTION_KEY
			&& message->FindInt32("key", &key) == B_OK
			&& key == B_F11_KEY) {
			PostMessage(TOGGLE_FULLSCREEN);
			return;
		}
	}
	BWindow::DispatchMessage(message, target);
}

void BrowserWindow::_SetViewVisible(BView* view, bool show)
{
	if (!view)
		return;

	if (show) {
		if (view->IsHidden(view))
			view->Show();
	} else {
		if (!view->IsHidden(view))
			view->Hide();
	}
}

void BrowserWindow::_ShowChrome(bool show)
{
	_SetViewVisible(m_menuBar, show);
	_SetViewVisible(fNavBar, show);
	_SetViewVisible(fSeparator, show);
	_SetViewVisible(fStatusBar, show);
}

void BrowserWindow::EnterFullscreen()
{
	if (fIsFullscreen)
		return;

	fNonFullscreenFrame = Frame();
	fNonFullscreenLook = Look();
	fNonFullscreenFlags = Flags();

	SetLook(B_NO_BORDER_WINDOW_LOOK);
	SetFlags(Flags() | B_NOT_RESIZABLE | B_NOT_MOVABLE);

	BScreen screen(this);
	BRect screenFrame = screen.Frame();
	MoveTo(screenFrame.LeftTop());
	ResizeTo(screenFrame.Width(), screenFrame.Height());

	_ShowChrome(false);

	fIsFullscreen = true;
	if (fFullscreenItem)
		fFullscreenItem->SetMarked(true);
}

void BrowserWindow::ExitFullscreen()
{
	if (!fIsFullscreen)
		return;

	SetLook(fNonFullscreenLook);
	SetFlags(fNonFullscreenFlags);

	MoveTo(fNonFullscreenFrame.LeftTop());
	ResizeTo(fNonFullscreenFrame.Width(), fNonFullscreenFrame.Height());

	_ShowChrome(true);

	fIsFullscreen = false;
	if (fFullscreenItem)
		fFullscreenItem->SetMarked(false);
}

void BrowserWindow::ToggleFullscreen()
{
	if (fIsFullscreen)
		ExitFullscreen();
	else
		EnterFullscreen();
}
