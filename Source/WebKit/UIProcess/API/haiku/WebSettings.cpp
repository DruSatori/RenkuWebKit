/*
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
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

// shortcut: inert until step 4 (shared WebPreferences, proxy, data store
// paths); WebKit2 runs with its defaults.

BWebSettings::BWebSettings()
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

void BWebSettings::SetPersistentStoragePath(const BString&)
{
}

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

void BWebSettings::SetSerifFont(const BFont&)
{
}

void BWebSettings::SetSansSerifFont(const BFont&)
{
}

void BWebSettings::SetFixedFont(const BFont&)
{
}

void BWebSettings::SetStandardFont(const BFont&)
{
}

void BWebSettings::SetDefaultStandardFontSize(float)
{
}

void BWebSettings::SetDefaultFixedFontSize(float)
{
}

void BWebSettings::SetJavascriptEnabled(bool)
{
}

void BWebSettings::SetProxyInfo(const BString&, uint32, BProxyType, const BString&, const BString&)
{
}

void BWebSettings::Apply()
{
}
