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

#ifndef _WEB_SETTINGS_H_
#define _WEB_SETTINGS_H_

#include <String.h>

class BFont;
class BMessage;
class BMessenger;

enum BProxyType {
	B_PROXY_TYPE_HTTP = 0,
	B_PROXY_TYPE_SOCKS4 = 1,
	B_PROXY_TYPE_SOCKS4A = 2,
	B_PROXY_TYPE_SOCKS5 = 3,
	B_PROXY_TYPE_SOCKS5_HOSTNAME = 4
};

/*!
 * \brief Engine settings, same API as WebKitLegacy.
 *
 * Fonts, font sizes and JavaScript are kept until Apply(), which pushes them
 * to every open and future view. SetProxyInfo() takes effect at once.
 * SetPersistentStoragePath() must be called before the first BWebView is
 * created. The icon database and offline storage setters are ignored (the
 * persistent storage path covers WebKit2's storage).
 *
 * Call one BWebSettings from one thread at a time.
 */
class __attribute__ ((visibility ("default"))) BWebSettings {
public:
	static	BWebSettings*		Default();

	static	void				SetPersistentStoragePath(const BString& path = BString());
	static	void				SetIconDatabasePath(const BString& path);
	static	void				ClearIconDatabase();
	static  void				SendIconForURL(const BString& url,
									const BMessage& reply,
									const BMessenger& target);
	static	void				SetOfflineStoragePath(const BString& path);
	static	void				SetOfflineStorageDefaultQuota(int64 maximumSize);
	static	void				SetOfflineWebApplicationCachePath(const BString& path);
	static	void				SetOfflineWebApplicationCacheQuota(int64 maximumSize);

			void				SetLocalStoragePath(const BString& path);

			void				SetSerifFont(const BFont& font);
			void				SetSansSerifFont(const BFont& font);
			void				SetFixedFont(const BFont& font);
			void				SetStandardFont(const BFont& font);
			void				SetDefaultStandardFontSize(float size);
			void				SetDefaultFixedFontSize(float size);
			void				SetJavascriptEnabled(bool enable);

	static	void				SetProxyInfo(const BString& host = "",
									uint32 port = 0,
									BProxyType type = B_PROXY_TYPE_HTTP,
									const BString& username = "",
									const BString& password = "");

			void				Apply();

private:
								BWebSettings();
								~BWebSettings();

	// Pending until Apply(); an empty family or a size <= 0 keeps the
	// current value.
			BString				fStandardFont;
			BString				fSerifFont;
			BString				fSansSerifFont;
			BString				fFixedFont;
			float				fStandardFontSize;
			float				fFixedFontSize;
			bool				fJavascriptEnabled;
};

#endif // _WEB_SETTINGS_H_
