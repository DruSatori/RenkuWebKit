/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "cmakeconfig.h"

#include <Window.h>
#include <View.h>

#include "BrowserApp.h"
#include "BrowserWindow.h"
#include "WebViewConstants.h"

#define DEFAULT_URL "https://www.haiku-os.org"

BrowserApp::BrowserApp(void)
	: BApplication("application/x-vnd.lh-MiniBrowser"),
	fHomeURL(DEFAULT_URL)
{
	fWindow = new BrowserWindow();
	webView = new BWebView(BRect(100, 100, 800, 800), fWindow);
}

void BrowserApp::MessageReceived(BMessage *message)
{
	switch(message->what)
	{
		case READY_TO_PAINT:
			webView->paintContent();
			break;
		case URL_LOAD_HANDLE:
			webView->loadURI(message);
			break;
		case GO_BACK:
			webView->goBackward();
			break;
		case GO_FORWARD:
			webView->goForward();
			break;
		case STOP:
			webView->stop();
			break;
		default:
			BApplication::MessageReceived(message);
	}
}

void BrowserApp::ReadyToRun()
{
	webView->navigationCallbacks();
	fWindow->Construct(webView);
	fWindow->Show();

	BMessage urlChangeMsg(URL_CHANGE);
	urlChangeMsg.AddString("url", fHomeURL.String());
	fWindow->PostMessage(&urlChangeMsg);

	fWindow->PostMessage(GOTO_URL);
}

void BrowserApp::SetHomeURL(const char* url)
{
	if (url && strlen(url) > 0)
		fHomeURL = url;
}

void BrowserApp::ArgvReceived(int32 argc, char** argv)
{
	if (argc > 1) {
		SetHomeURL(argv[1]);
	}
}

int main (void)
{
	BrowserApp *app = new BrowserApp();
	app->Run();
	delete app;
	return 0;
}

