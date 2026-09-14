/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef BrowserWindow_H
#define BrowserWindow_H

#include <Rect.h>
#include <Window.h>
#include <View.h>
#include <Button.h>
#include <String.h>
#include <TabView.h>
#include <TextControl.h>
#include <vector>

class BButton;
class BCheckBox;
class BLayoutItem;
class BMenuBar;
class BMenuItem;
class BrowserSearchBox;
class BSeparatorView;
class BSplitView;
class BStatusBar;
class BStringView;
class BTextControl;
class BWebView;

enum {
	OPEN_LOCATION = 'open',
	OPEN_INSPECTOR = 'insp',
	SAVE_PAGE = 'save',
	GO_BACK = 'goba',
	GO_FORWARD = 'gofo',
	STOP = 'stop',
	GOTO_URL = 'goul',
	RELOAD = 'reld',

	ZOOM_IN = 'zmin',
	ZOOM_OUT = 'zmot',
	ZOOM_RESET = 'zmrs',

	NEW_WINDOW = 'nwnd',
	WINDOW_OPENED = 'wndo',
	WINDOW_CLOSED = 'wndc',

	NEW_TAB = 'ntab',
	CLOSE_TAB = 'ctab',
	TAB_CHANGED = 'tchg',

	FIND_TOGGLE = 'find',
	FIND_NEXT = 'fnxt',
	FIND_PREV = 'fprv',
	FIND_CLOSE = 'fcls',
	FIND_QUERY_CHANGED = 'fqch',

	EDIT_CUT = 'ecut',
	EDIT_COPY = 'ecpy',
	EDIT_PASTE = 'epst',

	TOGGLE_FULLSCREEN = 'tgfs',
};

class BrowserTabView : public BTabView {
public:
	BrowserTabView(const char* name);
	void Select(int32 index) override;
};

class BrowserWindow : public BWindow
{
public:
	BrowserWindow();
	~BrowserWindow();
	bool QuitRequested() override;
	void FrameResized(float width, float height) override;
	void MessageReceived(BMessage*);
	void DispatchMessage(BMessage* message, BHandler* target) override;
	void Construct(BWebView*);
	void AddTab(BWebView*);
	void CloseTab(int32 index);
	BWebView* ActiveWebView();
	int32 TabIndexForWebView(BWebView*);

	void ToggleFullscreen();
	void EnterFullscreen();
	void ExitFullscreen();
	bool IsFullscreen() const { return fIsFullscreen; }

private:
	void SetStatus(const char*);
	void ChangeUrl(const char*);
	void LoadingProgress(double value);
	void ChangeTitle(const char* title);
	void UpdateUIForActiveTab();
	void UpdateTabWidths();
	void _ShowChrome(bool show);
    void _SetViewVisible(BView* view, bool show);

	std::vector<BWebView*> fWebViews;
	BrowserTabView* fTabView;
	BSplitView* fSplitView;
	// Container with a BCardLayout: one child BView per tab (see fInspectorCards)
	BView* fInspectorHost;
	std::vector<BView*> fInspectorCards;

	bool fClosing;

	BMenuBar* m_menuBar;
	BButton* m_BackButton;
	BButton* m_ForwardButton;
	BButton* m_StopButton;
	BButton* m_goButton;
	BTextControl* m_url;
	BStringView* m_statusText;
	BStatusBar* m_loadingProgressBar;

	// Chrome containers whose visibility is toggled in fullscreen.
	BView* fNavBar { nullptr };
	BSeparatorView* fSeparator { nullptr };
	BView* fStatusBar { nullptr };
    BrowserSearchBox* m_searchBox { nullptr };

	BMenuItem* fFullscreenItem { nullptr };
	BRect fNonFullscreenFrame;
	uint32 fNonFullscreenFlags { 0 };
	window_look fNonFullscreenLook { B_DOCUMENT_WINDOW_LOOK };
	bool fIsFullscreen { false };
};


#endif // _H
