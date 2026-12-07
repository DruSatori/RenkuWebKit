/*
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

#ifndef _WEB_PAGE_H
#define _WEB_PAGE_H

// Lives in public/ because WebKit has its own WebPage.h (WebProcess/WebPage)
// on the include path; installed as WebPage.h.

#include <DataIO.h>
#include <Messenger.h>
#include <String.h>

class BWebView;
class UIClientHaiku;

namespace WebKit {
class WebPreferences;
class WebProcessPool;
class WebsiteDataStore;
}

enum {
	B_FIND_STRING_RESULT			= 'fsrs',
	B_DOWNLOAD_ADDED				= 'dwna',
	B_DOWNLOAD_REMOVED				= 'dwnr',
	B_EDITING_CAPABILITIES_RESULT	= 'cedr',
	B_PAGE_SOURCE_RESULT			= 'psrc'
};

typedef enum {
	B_WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER = 0,
	B_WEBKIT_CACHE_MODEL_WEB_BROWSER
} BWebKitCacheModel;

/*!
 * \brief Page-level API of a BWebView, plus the process-wide engine setup.
 *
 * Each BWebView owns one BWebPage (BWebView::WebPage()). Instance methods may
 * be called from the window thread; notifications go to the view's window.
 */
class __attribute__ ((visibility ("default"))) BWebPage {
public:
	/*!
	 * \brief Starts the engine. Call once from BApplication::ReadyToRun(),
	 *        on the BApplication thread, which becomes WebKit's main thread.
	 */
	static	void				InitializeOnce();
	/*!
	 * \brief Terminates all WebProcesses and the NetworkProcess. Call once
	 *        on the BApplication thread when the application quits.
	 */
	static	void				ShutdownOnce();
	static	void				SetCacheModel(BWebKitCacheModel model);
	/*!
	 * \brief Sets the target of B_DOWNLOAD_ADDED ("download": BWebDownload*).
	 *        Without one, downloads are saved to the Desktop.
	 */
	static	void				SetDownloadListener(const BMessenger& listener);

			BWebView*			WebView() const { return fWebView; }

	/*!
	 * \brief Writes the page as an MHTML archive (.mht) to \a output.
	 *
	 * Waits for the engine, up to 60 seconds. A looper the calling thread
	 * has locked (normally the view's window) is unlocked meanwhile, so the
	 * window does not handle messages, but other threads may lock it.
	 * Fails with B_NOT_ALLOWED on the BApplication thread.
	 */
			status_t			GetContentsAsMHTML(BDataIO& output);

	/*!
	 * \brief Sets the status text and reports it to the window
	 *        (SET_STATUS_TEXT). While the pointer is over a link the link
	 *        URL is shown instead; the status text returns when it leaves.
	 */
			void				SetStatusMessage(const BString& status);
	/*!
	 * \brief Reports the navigation capabilities, load progress and status
	 *        text again (UPDATE_NAVIGATION_INTERFACE, LOAD_PROGRESS,
	 *        SET_STATUS_TEXT), e.g. after switching tabs.
	 */
			void				ResendNotifications();
	/*!
	 * \brief Sends B_EDITING_CAPABILITIES_RESULT ("can cut", "can copy",
	 *        "can paste": bool) for the page's current selection.
	 */
			void				SendEditingCapabilities();
	/*!
	 * \brief Sends B_PAGE_SOURCE_RESULT ("source", "url", "type": string)
	 *        with the main frame's source.
	 */
			void				SendPageSource();

private:
	friend class BWebView;
	friend class UIClientHaiku;
	friend class BWebSettings;

	// The process pool, preferences and data store shared by all views
	// (BApplication thread only).
	static	WebKit::WebProcessPool& sharedProcessPool();
	static	WebKit::WebPreferences& sharedPreferences();
	static	WebKit::WebsiteDataStore& sharedDataStore();
	// Set by BWebSettings::SetPersistentStoragePath() before the first view.
	static	void				_SetPersistentStoragePath(const BString& path);

								BWebPage(BWebView* webView);
								~BWebPage();

	// BApplication thread only.
			void				_LinkHovered(const BString& url);
			void				_SetDisplayedStatusMessage(
									const BString& status, bool force = false);

private:
			BWebView*			fWebView;
	// BApplication thread only.
			BString				fStatusMessage;
			BString				fDisplayedStatusMessage;
};

#endif // _WEB_PAGE_H
