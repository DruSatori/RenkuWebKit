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
#include <PathFinder.h>

namespace WebKit {

// Finds the Web Inspector frontend (the directory holding Main.html).
// Only libWebKit sources include this header, so the address of this function
// identifies libWebKit's image, as in ProcessExecutablePathHaiku.cpp.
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

    // <root>/lib/libWebKit.so -> <root>
    BPath root;
    BPathFinder pathFinder(reinterpret_cast<const void*>(&inspectorBaseDirectory));
    if (pathFinder.FindPath(B_FIND_PATH_IMAGE_PATH, root) == B_OK) {
        root.GetParent(&root);
        root.GetParent(&root);
    }
    auto rootPath = String::fromUTF8(root.Path());

    // Build tree layout: WebKitBuild/<config>/lib/libWebKit.so
    auto derived = makeString(rootPath, "/WebInspectorUI/DerivedSources/InspectorResources/WebInspectorUI"_s);
    if (hasMainHtml(derived))
        return derived;

    // Installed layout (package or prefix), see install() in PlatformHaiku.cmake.
    return makeString(rootPath, "/data/WebKit/inspector"_s);
}

} // namespace WebKit
