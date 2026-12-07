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

#include "config.h"
#include "WebSettings.h"

#include "WebPreferences.h"
#include "WebsiteDataStore.h"
#include "public/WebPage.h"
#include <WebCore/CurlProxySettings.h>
#include <wtf/MainThread.h>
#include <wtf/URL.h>
#include <wtf/text/MakeString.h>

#include <Font.h>
#include <Directory.h>
#include <FindDirectory.h>
#include <Path.h>

using namespace WebKit;

BWebSettings::BWebSettings()
    : fStandardFontSize(0)
    , fFixedFontSize(0)
    , fJavascriptEnabled(true)
{
}

BWebSettings::~BWebSettings()
{
}

BWebSettings* BWebSettings::Default()
{
    static BWebSettings* sDefault = new BWebSettings;
    return sDefault;
}

void BWebSettings::SetPersistentStoragePath(const BString& path)
{
    // As in WebKitLegacy, an empty path means the user data directory.
    BPath storagePath;
    if (path.IsEmpty())
        find_directory(B_USER_DATA_DIRECTORY, &storagePath);
    else
        storagePath.SetTo(path.String());
    create_directory(storagePath.Path(), 0777);

    ensureOnMainRunLoop([path = BString(storagePath.Path())] {
        BWebPage::_SetPersistentStoragePath(path);
    });
}

// shortcut: the icon database and offline storage setters are ignored;
// WebKit2 keeps that data under the persistent storage path.
void BWebSettings::SetIconDatabasePath(const BString&)
{
}

void BWebSettings::ClearIconDatabase()
{
}

void BWebSettings::SendIconForURL(const BString&, const BMessage&, const BMessenger&)
{
}

void BWebSettings::SetOfflineStoragePath(const BString&)
{
}

void BWebSettings::SetOfflineStorageDefaultQuota(int64)
{
}

void BWebSettings::SetOfflineWebApplicationCachePath(const BString&)
{
}

void BWebSettings::SetOfflineWebApplicationCacheQuota(int64)
{
}

void BWebSettings::SetLocalStoragePath(const BString&)
{
}

// WebCore manages styles itself; only the family names a font.
static BString familyOf(const BFont& font)
{
    font_family family;
    font_style style;
    font.GetFamilyAndStyle(&family, &style);
    return BString(family);
}

void BWebSettings::SetSerifFont(const BFont& font)
{
    fSerifFont = familyOf(font);
}

void BWebSettings::SetSansSerifFont(const BFont& font)
{
    fSansSerifFont = familyOf(font);
}

void BWebSettings::SetFixedFont(const BFont& font)
{
    fFixedFont = familyOf(font);
}

void BWebSettings::SetStandardFont(const BFont& font)
{
    fStandardFont = familyOf(font);
}

void BWebSettings::SetDefaultStandardFontSize(float size)
{
    fStandardFontSize = size;
}

void BWebSettings::SetDefaultFixedFontSize(float size)
{
    fFixedFontSize = size;
}

void BWebSettings::SetJavascriptEnabled(bool enable)
{
    fJavascriptEnabled = enable;
}

static const char* proxyScheme(BProxyType type)
{
    switch (type) {
    case B_PROXY_TYPE_SOCKS4:
        return "socks4";
    case B_PROXY_TYPE_SOCKS4A:
        return "socks4a";
    case B_PROXY_TYPE_SOCKS5:
        return "socks5";
    case B_PROXY_TYPE_SOCKS5_HOSTNAME:
        return "socks5h";
    case B_PROXY_TYPE_HTTP:
    default:
        return "http";
    }
}

void BWebSettings::SetProxyInfo(const BString& host, uint32 port, BProxyType type,
    const BString& username, const BString& password)
{
    WebCore::CurlProxySettings settings { WebCore::CurlProxySettings::Mode::NoProxy };
    if (!host.IsEmpty()) {
        String url = makeString(String::fromLatin1(proxyScheme(type)), "://"_s, String::fromUTF8(host.String()));
        if (port)
            url = makeString(url, ':', port);
        settings = WebCore::CurlProxySettings(URL { url }, String());
        if (!username.IsEmpty())
            settings.setUserPass(String::fromUTF8(username.String()), String::fromUTF8(password.String()));
    }

    // Sent to the running NetworkProcess and kept for sessions created later.
    ensureOnMainRunLoop([settings = WTF::move(settings)] () mutable {
        BWebPage::sharedDataStore().setNetworkProxySettings(WTF::move(settings));
    });
}

void BWebSettings::Apply()
{
    ensureOnMainRunLoop([standardFont = String::fromUTF8(fStandardFont.String()),
        serifFont = String::fromUTF8(fSerifFont.String()),
        sansSerifFont = String::fromUTF8(fSansSerifFont.String()),
        fixedFont = String::fromUTF8(fFixedFont.String()),
        standardFontSize = fStandardFontSize, fixedFontSize = fFixedFontSize,
        javascriptEnabled = fJavascriptEnabled] {
        WebPreferences& preferences = BWebPage::sharedPreferences();
        // One update of every page instead of one per setting.
        preferences.startBatchingUpdates();
        if (!standardFont.isEmpty())
            preferences.setStandardFontFamily(standardFont);
        if (!serifFont.isEmpty())
            preferences.setSerifFontFamily(serifFont);
        if (!sansSerifFont.isEmpty())
            preferences.setSansSerifFontFamily(sansSerifFont);
        if (!fixedFont.isEmpty())
            preferences.setFixedFontFamily(fixedFont);
        if (standardFontSize > 0)
            preferences.setDefaultFontSize(standardFontSize);
        if (fixedFontSize > 0)
            preferences.setDefaultFixedFontSize(fixedFontSize);
        preferences.setJavaScriptEnabled(javascriptEnabled);
        preferences.endBatchingUpdates();
    });
}
