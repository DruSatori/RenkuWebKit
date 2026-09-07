/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "cmakeconfig.h"
#include "BrowserWindow.h"

#include <interface/StringView.h>
#include <Button.h>
#include <CardLayout.h>
#include <Entry.h>
#include <GridLayoutBuilder.h>
#include <GroupLayout.h>
#include <GroupLayoutBuilder.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <Path.h>
#include <GroupView.h>
#include <SeparatorView.h>
#include <SpaceLayoutItem.h>
#include <SplitView.h>
#include <StatusBar.h>
#include <StringView.h>
#include <TabView.h>
#include <TextControl.h>
#include <Url.h>

#include "WebViewConstants.h"
#include "WebView.h"
#include "WebViewBase.h"

#include <wtf/RunLoop.h>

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
        fClosing(false)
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

	BMenuItem* closeTabItem = new BMenuItem("Close tab", new BMessage(CLOSE_TAB), 'W');
	menu->AddItem(closeTabItem);

	menu->AddSeparatorItem();
	menu->AddItem(new BMenuItem("Open location", new BMessage(OPEN_LOCATION), 'L'));
	menu->AddItem(new BMenuItem("Inspect page", new BMessage(OPEN_INSPECTOR), 'I'));
	menu->AddItem(new BMenuItem("Save page", new BMessage(SAVE_PAGE), 'S'));
	menu->AddSeparatorItem();
	BMenuItem* quitItem = new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED), 'Q');
	menu->AddItem(quitItem);
	quitItem->SetTarget(be_app);
	m_menuBar->AddItem(menu);

	menu = new BMenu("Zoom");
	menu->AddItem(new BMenuItem("Zoom in", new BMessage(ZOOM_IN), '+'));
	menu->AddItem(new BMenuItem("Zoom out", new BMessage(ZOOM_OUT), '-'));
	menu->AddItem(new BMenuItem("Actual size", new BMessage(ZOOM_RESET), '0'));
	m_menuBar->AddItem(menu);


	m_BackButton = new BButton("","Back",new BMessage(GO_BACK));
	m_ForwardButton = new BButton("","Forward", new BMessage(GO_FORWARD));
	m_StopButton = new BButton("","Stop", new BMessage(STOP));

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

		const char* fullTitle = fWebViews[i]->title();
		if (!fullTitle || strlen(fullTitle) == 0)
			fullTitle = "New Tab";

		BString label(fullTitle);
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
    if (!fWebViews.empty()) {
        WebKit::WebViewBase* renderView = fWebViews.front()->getRenderView();
        if (renderView)
            renderView->closeNetworkProcess();
    }

    // Remove tabs first
    while (fTabView->CountTabs() > 0)
        fTabView->RemoveTab(0);

    auto webViews = std::move(fWebViews);
    fWebViews.clear();

	// Shut down and delete each view on the main thread, then ask to close again.
    BLooper* self = this;
    WTF::RunLoop::mainSingleton().dispatch([self, webViews = std::move(webViews)]() mutable {
        for (auto* webView : webViews)
            webView->shutdown();
        for (auto* webView : webViews)
            delete webView;
        self->PostMessage(B_QUIT_REQUESTED);
    });

    return false;
}

void BrowserWindow::Construct(BWebView* webView)
{
	m_StopButton->SetEnabled(false);

	fTabView = new BrowserTabView("tabs");
	fTabView->SetBorder(B_NO_BORDER);

	fWebViews.push_back(webView);
	fTabView->AddTab(webView->getRenderView());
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

    webView->setInspectorHost(firstCard);
        
	const float kInsetSpacing = 5;
	const float kElementSpacing = 7;
	AddChild(BGroupLayoutBuilder(B_VERTICAL)
		.Add(m_menuBar)
		.Add(BGridLayoutBuilder(kElementSpacing, kElementSpacing)
			.Add(m_BackButton, 0, 0)
			.Add(m_ForwardButton, 1, 0)
			.Add(m_StopButton, 2, 0)
			.Add(m_url, 3, 0)
			.Add(m_goButton, 4, 0)
			.SetInsets(kInsetSpacing, kInsetSpacing, kInsetSpacing, kInsetSpacing)
		)
		.Add(new BSeparatorView(B_HORIZONTAL, B_PLAIN_BORDER))
		.Add(fSplitView)
		.Add(BGroupLayoutBuilder(B_HORIZONTAL, kElementSpacing)
			.Add(m_statusText)
			.Add(m_loadingProgressBar, 0.2)
			.AddStrut(12 - kElementSpacing)
			.SetInsets(kInsetSpacing, 0, kInsetSpacing, 0)
		)
	);
}

void BrowserWindow::AddTab(BWebView* webView)
{
	fWebViews.push_back(webView);
	fTabView->AddTab(webView->getRenderView());

    BView* card = nullptr;
    if (fInspectorHost) {
        card = new BView("inspector_card", B_WILL_DRAW);
        card->SetLayout(new BGroupLayout(B_VERTICAL));
        fInspectorHost->AddChild(card);
        webView->setInspectorHost(card);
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
	webView->detach();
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

	const char* url = webView->getCurrentURL();
	if (url)
		ChangeUrl(url);

	const char* title = webView->title();
	if (title && strlen(title) > 0)
		ChangeTitle(title);
	else
		SetTitle("MiniBrowser");

	bool loading = webView->isLoading();
	m_StopButton->SetEnabled(loading);
	SetStatus(loading ? "loading" : "");
	if (loading)
		LoadingProgress(webView->progress());
	else if (!m_loadingProgressBar->IsHidden())
		m_loadingProgressBar->Hide();
}

void BrowserWindow::MessageReceived(BMessage* message)
{
	switch(message->what) {
		case GOTO_URL:
		{
			BWebView* webView = ActiveWebView();
			if (webView) {
				SetStatus(m_url->Text());
				webView->loadURIRequest(m_url->Text());
			}
			break;
		}

		case GO_BACK:
			// Must be dispatched to main thread (BApplication looper)
			be_app->PostMessage(new BMessage(GO_BACK));
			break;

		case GO_FORWARD:
			// Must be dispatched to main thread (BApplication looper)
			be_app->PostMessage(new BMessage(GO_FORWARD));
			break;

		case DID_COMMIT_NAVIGATION:
		{
			BWebView* source;
			if (message->FindPointer("webview", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				SetStatus("loading");
				m_StopButton->SetEnabled(true);
			}
			break;
		}

		case DID_FINISH_NAVIGATION:
		{
			BWebView* source;
			if (message->FindPointer("webview", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				SetStatus("finished");
				LoadingProgress(1);
				m_StopButton->SetEnabled(false);
			}
			break;
		}

		case URL_CHANGE:
		{
			const char* url;
			BWebView* source;
			message->FindString("url", &url);
			if (message->FindPointer("webview", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				ChangeUrl(url);
			}
			break;
		}

		case DID_CHANGE_PROGRESS:
		{
			double progress;
			BWebView* source;
			message->FindDouble("progress", &progress);
			if (message->FindPointer("webview", (void**)&source) == B_OK
				&& source == ActiveWebView()) {
				LoadingProgress(progress);
			}
			break;
		}

		case DID_CHANGE_TITLE:
		{
			BWebView* source;
			if (message->FindPointer("webview", (void**)&source) == B_OK) {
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
					newWebView->loadURIRequest(url);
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
                webView->zoomIn();
            break;
        }

        case ZOOM_OUT:
        {
            BWebView* webView = ActiveWebView();
            if (webView)
                webView->zoomOut();
            break;
        }

        case ZOOM_RESET:
        {
            BWebView* webView = ActiveWebView();
            if (webView)
                webView->resetZoom();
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
                webView->zoomIn();
            else
                webView->zoomOut();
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
		        webView->stop();
		    break;
		}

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
