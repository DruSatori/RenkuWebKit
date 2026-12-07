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

#include "config.h"
#include "QuirkTable.h"

#include <Path.h>
#include <PathFinder.h>
#include <wtf/FileSystem.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

// QuirkTable.json is copied to <root>/data/WebKit/quirks, both in the build tree
// (WebKitBuild/<config>) and in the install prefix, and libWebKit (which contains
// WebCore) lives in <root>/lib.
String loadQuirkTableJSON()
{
    BPath root;
    BPathFinder pathFinder(reinterpret_cast<const void*>(&loadQuirkTableJSON));
    if (pathFinder.FindPath(B_FIND_PATH_IMAGE_PATH, root) != B_OK || root.GetParent(&root) != B_OK || root.GetParent(&root) != B_OK)
        return { };

    auto contents = FileSystem::readEntireFile(makeString(String::fromUTF8(root.Path()), "/data/WebKit/quirks/QuirkTable.json"_s));
    if (!contents)
        return { };

    return String::fromUTF8(contents->span());
}

} // namespace WebCore
