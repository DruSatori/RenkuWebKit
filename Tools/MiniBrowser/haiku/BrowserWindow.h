/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef BrowserWindow_H
#define BrowserWindow_H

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

	TEXT_SIZE_INCREASE = 'tsin',
	TEXT_SIZE_DECREASE = 'tsdc',
	TEXT_SIZE_RESET = 'tsrs',

	NEW_WINDOW = 'nwnd',
	WINDOW_OPENED = 'wndo',
	WINDOW_CLOSED = 'wndc',

	NEW_TAB = 'ntab',
	CLOSE_TAB = 'ctab',
	TAB_CHANGED = 'tchg',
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
	void Construct(BWebView*);
	void AddTab(BWebView*);
	void CloseTab(int32 index);
	BWebView* ActiveWebView();
	int32 TabIndexForWebView(BWebView*);

private:
	void SetStatus(const char*);
	void ChangeUrl(const char*);
	void LoadingProgress(double value);
	void ChangeTitle(const char* title);
	void UpdateUIForActiveTab();
	void UpdateTabWidths();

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
};


#endif // _H
