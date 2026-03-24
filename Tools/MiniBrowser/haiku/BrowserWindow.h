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
#include <TextControl.h>

class BButton;
class BCheckBox;
class BLayoutItem;
class BMenuBar;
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
};

class BrowserWindow:public BWindow
{
public:
	BrowserWindow();
	~BrowserWindow();
	bool QuitRequested() override;
	void MessageReceived(BMessage*);
	void Construct(BWebView*);
private:
	void SetStatus(const char*);
	void ChangeUrl(const char*);
	void LoadingProgress(double value);
	void ChangeTitle(const char* title);

	BWebView* fWebView;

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
