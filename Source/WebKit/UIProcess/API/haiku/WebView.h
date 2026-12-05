/*
 * Copyright (C) 2019, 2026 Haiku, Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */
#pragma once

// Public Haiku WebKit2 API. This header (and WebPage.h, WebWindow.h,
// WebSettings.h, WebDownload.h, WebKitInfo.h, WebViewConstants.h) mirrors the
// WebKitLegacy Haiku API of the same names, so applications written for
// WebKitLegacy build against WebKit2 with few or no changes. It must only
// include Haiku headers: applications compile it outside the WebKit tree.

#include <Locker.h>
#include <MessageQueue.h>
#include <Messenger.h>
#include <String.h>
#include <View.h>

class BWebPage;

namespace API {
class PageConfiguration;
}

namespace BPrivate {
namespace Network {
class BUrlContext;
}
}

namespace WebKit {
class PageClientImpl;
class PageLoadStateObserver;
class WebContextMenuProxyHaiku;
class WebPageProxy;
}

class IconLoadingClientHaiku;
class NavigationClient;
class UIClientHaiku;

/*!
 * \brief A BView showing one web page.
 *
 * The page itself runs in a WebProcess; this view forwards input to it and
 * draws what it renders. Notifications (LOAD_*, TITLE_CHANGED, ... from
 * WebViewConstants.h) are posted to the window the view is attached to,
 * normally a BWebWindow.
 *
 * Methods may be called from the window thread. Calls into the engine are
 * forwarded to the BApplication thread, which runs the WebKit main loop.
 *
 * Lifetime: a BWebView is not deleted with \c delete. Call Shutdown(); the
 * view deletes itself once the engine and the window are done with it.
 *
 * Views for pages a script opens (window.open, target="_blank") are made by
 * the engine and handed to the opener's window with
 * BWebWindow::NewPageCreated(). The window must add the view to a window, or
 * call Shutdown() on it, before that hook returns; otherwise the new page is
 * closed. From then on the application owns the view as if it had made it.
 */
class __attribute__ ((visibility ("default"))) BWebView : public BView {
public:
	/*! \brief Base class for data an application attaches to a view. */
	class UserData {
	public:
		virtual					~UserData();
	};

public:
	/*!
	 * \brief Creates a view with a new page in the shared process pool.
	 * \param name The BView name.
	 * \param context Ignored; cookies and the network stack live in the
	 *        NetworkProcess. Kept for WebKitLegacy source compatibility.
	 */
								BWebView(const char* name,
									BPrivate::Network::BUrlContext* context
										= nullptr);

	/*!
	 * \brief Creates a view for a page with the given configuration.
	 *
	 * WebKit internal (inspector frontend). No notifications are installed.
	 */
								BWebView(const char* name,
									const API::PageConfiguration& configuration);

	/*!
	 * \brief Closes the page and releases the application's reference.
	 *
	 * Removes the view from its parent if it still has one; the caller must
	 * hold the window lock. The view is deleted on the BApplication thread
	 * after the window has handled every notification sent before, and once
	 * no queued engine work refers to it. Further calls do nothing.
	 */
			void				Shutdown();

	/*!
	 * \brief Asks the page whether it may close, as a browser does before it
	 *        closes a tab.
	 *
	 * Runs the page's beforeunload handlers, which may ask the user whether
	 * to leave (BWebWindow shows that alert). If the page may close, the
	 * window gets CLOSE_WINDOW_REQUESTED, the same as for a script's
	 * window.close(), and BWebWindow::CloseWindowRequested() should then
	 * call Shutdown(). Otherwise nothing happens. A page that does not
	 * answer quickly is closed anyway. WebKit2 extension.
	 */
			void				RequestClose();

	// BView hooks
	virtual	void				AttachedToWindow();
	virtual	void				DetachedFromWindow();
	virtual	void				Draw(BRect updateRect);
	virtual	void				FrameResized(float width, float height);
	virtual	void				Hide();
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				MakeFocus(bool focused = true);
	virtual	void				MouseDown(BPoint where);
	virtual	void				Pulse();
	virtual	void				Show();
	virtual	void				WindowActivated(bool active);
	virtual	BSize				MinSize();
	virtual	BSize				MaxSize();
	virtual	BSize				PreferredSize();

	// WebKitLegacy API

	/*! \brief The per-view page object (status text, notifications). */
			BWebPage*			WebPage() const { return fWebPage; }

	/*! \brief Title of the main frame, empty if none. */
			BString				MainFrameTitle() const;
	/*!
	 * \brief URL the current main frame load was started with, before
	 *        redirects; empty before the first load.
	 */
			BString				MainFrameRequestedURL() const;
	/*! \brief URL of the loading or loaded main frame document. */
			BString				MainFrameURL() const;

	/*!
	 * \brief Starts loading \a urlString in the main frame.
	 * \param aquireFocus Make this view the focus view.
	 */
			void				LoadURL(const char* urlString,
									bool aquireFocus = true);
			void				Reload();
			void				GoBack();
			void				GoForward();
			void				StopLoading();

	/*! \param textOnly Scale text only instead of the whole page. */
			void				IncreaseZoomFactor(bool textOnly);
	/*! \param textOnly Scale text only instead of the whole page. */
			void				DecreaseZoomFactor(bool textOnly);
			void				ResetZoomFactor();

	/*!
	 * \brief Finds and selects the next match of \a string.
	 * \param startInSelection Ignored.
	 */
			void				FindString(const char* string,
									bool forward = true,
									bool caseSensitive = false,
									bool wrapSelection = true,
									bool startInSelection = false);

	/*!
	 * \brief Hides the pointer once it rests over the focused view for a
	 *        moment. Typing hides it regardless.
	 */
			void				SetAutoHidePointer(bool doIt);

	/*! \brief Attaches \a userData to the view; the view takes ownership. */
			void				SetUserData(UserData* userData);
			UserData*			GetUserData() const;

	// WebKit2 extensions (MiniBrowser and port internals; WebKit naming)

	/*! \brief The page proxy; use on the BApplication thread only. */
			WebKit::WebPageProxy* page() const;
	/*! \brief Closes the page without releasing the view. */
			void				close();

			void				cut();
			void				copy();
			void				paste();

	/*! \brief Embeds the inspector frontend into \a host instead of a window. */
			void				setInspectorHostView(BView* host);
			void				toggleInspector();

	/*!
	 * \brief Finds \a text with match counting and highlighting; results are
	 *        posted to the window as DID_UPDATE_FIND_MATCHES.
	 * \param isNewSearch Reset the match index and redraw highlights.
	 */
			void				findString(const char* text, bool backwards,
									bool isNewSearch);
			void				hideFindUI();

	/*! \brief Asks the page to leave HTML fullscreen (EXIT_FULLSCREEN). */
			void				exitFullScreen();

	/*! \brief Reference counting for RefPtr<BWebView> inside WebKit. */
			void				ref() const;
			void				deref() const;

private:
	friend class BWebPage;
	friend class IconLoadingClientHaiku;
	friend class NavigationClient;
	friend class UIClientHaiku;
	friend class WebKit::PageClientImpl;
	friend class WebKit::PageLoadStateObserver;
	friend class WebKit::WebContextMenuProxyHaiku;

	virtual						~BWebView();

			void				_Init(const API::PageConfiguration&);
			void				_InstallClients();

	// Called on the BApplication thread only.
			void				_Close();
			void				_SendNewPage(BMessage& message,
									BWebView* view);
			void				_Notify(BMessage& message);
			void				_UpdateCachedState();
			void				_SendNavigationCapabilities();
			void				_Send(BMessage& message);
			bool				_TrySend(BMessage& message);
			void				_ScheduleFlush();

private:
			WebKit::WebPageProxy* fPage;
			WebKit::PageClientImpl* fPageClient;
			WebKit::PageLoadStateObserver* fObserver;
			BWebPage*			fWebPage;
			UserData*			fUserData;
			bool				fAutoHidePointer;
	// Window thread: last pointer position and when it moved there.
			BPoint				fLastMousePos;
			bigtime_t			fLastMouseMovedTime;
	mutable	int32				fRefCount;
	// Window thread: Shutdown() was called.
			bool				fShutDown;
	// BApplication thread: page closed, notifications are dropped.
			bool				fClosed;
	// BApplication thread: fListener was set; until then notifications wait.
			bool				fHasListener;
			bool				fFlushScheduled;
	// Notifications the window's full port could not take yet, in order.
			BMessageQueue		fPendingNotifications;

	// Target of notifications; BApplication thread only.
			BMessenger			fListener;

	// Copies of page state for the window thread, guarded by fStateLock.
	mutable	BLocker				fStateLock;
			BString				fTitle;
			BString				fURL;
			BString				fRequestedURL;
};
