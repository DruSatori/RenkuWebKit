/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef APP_H
#define APP_H

#include <Application.h>
#include <map>
#include <MessageQueue.h>

#include "WebView.h"
using namespace std;

class BrowserWindow;

class BrowserApp : public BApplication
{
public:
	BrowserApp(void);
	void ArgvReceived(int32 argc, char** argv) override;
	void MessageReceived(BMessage *message);
	void ReadyToRun();
	void SetHomeURL(const char* url);

private:
	BWebView* webView;
	status_t result;
	BrowserWindow* fWindow;
	BString fHomeURL;
};

#endif
