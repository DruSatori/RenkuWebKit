/*
 * Copyright 2019, RAJAGOPALAN-GANGADHARAN <g.raju2000@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "cmakeconfig.h"

#include <Window.h>
#include <View.h>

#include <wtf/RunLoop.h>

#include "BrowserApp.h"
#include "BrowserWindow.h"
#include "WebViewConstants.h"

#define DEFAULT_URL "https://www.haiku-os.org"

BrowserApp::BrowserApp(void)
	: BApplication("application/x-vnd.lh-MiniBrowser"),
	fHomeURL(DEFAULT_URL)
{
	fWindow = new BrowserWindow();
}

BWebView* BrowserApp::CreateWebView()
{
	// Initial frame size is irrelevant: WebViewBase::FrameResized() will
	// set the correct size once the view is attached to the layout.
	BWebView* webView = new BWebView(fWindow);
	webView->navigationCallbacks();
	return webView;
}

void BrowserApp::MessageReceived(BMessage *message)
{
	switch(message->what)
	{
		case URL_LOAD_HANDLE:
		{
			BWebView* webView = fWindow->ActiveWebView();
			if (webView)
				webView->loadURI(message);
			break;
		}
		case GO_BACK:
		{
			BWebView* webView = fWindow->ActiveWebView();
			if (webView)
				webView->goBackward();
			break;
		}
		case GO_FORWARD:
		{
			BWebView* webView = fWindow->ActiveWebView();
			if (webView)
				webView->goForward();
			break;
		}
		case STOP:
		{
			BWebView* webView = fWindow->ActiveWebView();
			if (webView)
				webView->stop();
			break;
		}
		case NEW_TAB:
		{
			BWebView* newWebView = CreateWebView();
			BMessage addTabMsg(NEW_TAB);
			addTabMsg.AddPointer("webview", newWebView);
			fWindow->PostMessage(&addTabMsg);
			break;
		}
		case DID_CHANGE_TITLE:
		case DID_CHANGE_PROGRESS:
			fWindow->PostMessage(message);
			break;
		default:
			BApplication::MessageReceived(message);
	}
}

void BrowserApp::ReadyToRun()
{
	BWebView* webView = CreateWebView();
	fWindow->Construct(webView);
	fWindow->Show();

	BMessage urlChangeMsg(URL_CHANGE);
	urlChangeMsg.AddString("url", fHomeURL.String());
	urlChangeMsg.AddPointer("webview", webView);
	fWindow->PostMessage(&urlChangeMsg);

	fWindow->PostMessage(GOTO_URL);

	// Run WebKit's main loop on the BApplication thread
	WTF::RunLoop::run();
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
