/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef APP_H
#define APP_H

#include <Application.h>
#include <MessageQueue.h>
#include <String.h>

#include "WebView.h"

class BrowserWindow;

class BrowserApp : public BApplication
{
public:
	BrowserApp(void);
	void ArgvReceived(int32 argc, char** argv) override;
	void RefsReceived(BMessage* message) override;
	void MessageReceived(BMessage *message);
	void ReadyToRun();
	void SetHomeURL(const char* url);

private:
	BWebView* CreateWebView();

	BrowserWindow* fWindow;
	BString fHomeURL;
};

#endif
