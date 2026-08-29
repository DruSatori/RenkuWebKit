/*
 * Copyright (C) 2026 Haiku, Inc. All rights reserved.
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

#include <wtf/FileSystem.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/WTFString.h>
#include <Path.h>
#include <image.h>

#ifndef WEB_INSPECTOR_DIR
#define WEB_INSPECTOR_DIR "/boot/system/data/WebKit/inspector"
#endif
#ifndef WEB_INSPECTOR_INSTALL_DIR
#define WEB_INSPECTOR_INSTALL_DIR WEB_INSPECTOR_DIR
#endif

namespace WebKit {

inline String inspectorBaseDirectory()
{
    auto hasMainHtml = [](const String& path) {
        return FileSystem::fileExists(makeString(path, "/Main.html"_s));
    };

    if (const char* override = getenv("WEBKIT_INSPECTOR_RESOURCES_PATH")) {
        auto path = String::fromUTF8(override);
        if (hasMainHtml(path))
            return path;
    }

    auto installed = String::fromLatin1(WEB_INSPECTOR_INSTALL_DIR);
    if (hasMainHtml(installed))
        return installed;

    auto built = String::fromLatin1(WEB_INSPECTOR_DIR);
    if (hasMainHtml(built))
        return built;

    // Runtime discovery relative to the running binary
    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(0, &cookie, &info) == B_OK) {
        if (info.type != B_APP_IMAGE)
            continue;
        BPath parent(info.name);
        if (parent.GetParent(&parent) != B_OK)
            break;
        if (parent.GetParent(&parent) != B_OK)
            break;

        // Build tree layout: WebKitBuild/<config>/bin/... -> WebKitBuild/<config>/
        auto derived = makeString(String::fromUTF8(parent.Path()),
            "/WebInspectorUI/DerivedSources/InspectorResources/WebInspectorUI"_s);
        if (hasMainHtml(derived))
            return derived;

        // Non-packaged install layout: <prefix>/bin/... -> <prefix>/, matching
        // the same "data/WebKit/inspector" convention as WEB_INSPECTOR_INSTALL_DIR.
        auto nonPackaged = makeString(String::fromUTF8(parent.Path()),
            "/data/WebKit/inspector"_s);
        if (hasMainHtml(nonPackaged))
            return nonPackaged;

        break;
    }

    return String::fromLatin1(WEB_INSPECTOR_DIR);
}

} // namespace WebKit
