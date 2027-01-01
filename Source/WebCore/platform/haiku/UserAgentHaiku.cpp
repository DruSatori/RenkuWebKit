/*
 * Copyright (C) 2021 Haiku Inc.
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "UserAgent.h"

#include "MediaSourceSwitchHaiku.h"
#include "RegistrableDomain.h"

#include <sys/utsname.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/text/MakeString.h>

// WARNING! WARNING! WARNING!
//
// The user agent is ludicrously fragile. The most innocent change can
// and will break websites. Read the git log for this file and
// WebCore/platform/glib/UserAgentGLib.cpp carefully before changing
// user agent construction. You have been warned.

namespace WebCore {

static String getSystemSoftwareName()
{
    return "Haiku"_s;
}

static String getSystemSoftwareVersion()
{
    return "R1"_s;
}

// CPU token in the platform part. x86 keeps "Intel", as Safari does on every Mac and
// WebPositive has always sent; other CPUs use Haiku's own architecture name (e.g. "arm64").
static String cpuForUAString()
{
#if CPU(X86) || CPU(X86_64)
    return "Intel"_s;
#else
    struct utsname name;
    uname(&name);
    return String::fromLatin1(name.machine);
#endif
}

static constexpr ASCIILiteral versionForUAString()
{
    // https://bugs.webkit.org/show_bug.cgi?id=180365
    return "605.1.15"_s;
}

static String standardUserAgentStatic()
{
    // Version/X is mandatory *before* Safari/X to be a valid Safari UA. See
    // https://bugs.webkit.org/show_bug.cgi?id=133403 for details.
    static NeverDestroyed<String> uaStatic(makeString("Mozilla/5.0 (Macintosh; "_s, cpuForUAString(), ' ', getSystemSoftwareName(), '/', getSystemSoftwareVersion(), ") AppleWebKit/"_s, versionForUAString(), " (KHTML, like Gecko) "_s, "Version/17.0 Safari/"_s, versionForUAString()));
    return uaStatic;
}

String standardUserAgent(const String& applicationName, const String& applicationVersion)
{
    // Create a default user agent string with a liberal interpretation of
    // https://developer.mozilla.org/en-US/docs/User_Agent_Strings_Reference
    //
    // Forming a functional user agent is really difficult. We must mention Safari, because some
    // sites check for that when detecting WebKit browsers. Additionally some sites assume that
    // browsers that are "Safari" but not running on OS X are the Safari iOS browser. Getting this
    // wrong can cause sites to load the wrong JavaScript, CSS, or custom fonts. In some cases
    // sites won't load resources at all.
    if (applicationName.isEmpty())
        return standardUserAgentStatic();

    return makeString(standardUserAgentStatic(), ' ', applicationName, '/', applicationVersion.isEmpty() ? versionForUAString() : applicationVersion);
}

String standardUserAgentForURL(const URL& url)
{
#if ENABLE(MEDIA_SOURCE)
    if (isMediaSourceEnabledByDefault())
        return standardUserAgentStatic();
#endif

    // YouTube's desktop player needs Media Source Extensions, and says "Your browser can't play this
    // video" when they are off. Its mobile site still serves a progressive
    // MP4 (itag 18, H.264 + AAC) that MediaPlayerPrivateHaiku plays, and it picks that path for
    // iPhones without MSE. Only used when site-specific quirks are on (WebPage::platformUserAgent).
    // It must claim iOS 17 or later: as of 2026-12-23, m.youtube gives iOS 15/16 Safari only
    // FairPlay HLS and DRM licenses (no itag 18) for nearly all videos, which shows as "can't play".
    // shortcut: 360p and the mobile layout.
    if (RegistrableDomain(url).string() == "youtube.com"_s)
        return "Mozilla/5.0 (iPhone; CPU iPhone OS 17_7 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.6 Mobile/15E148 Safari/604.1"_s;
    return standardUserAgentStatic();
}

} // namespace WebCore
