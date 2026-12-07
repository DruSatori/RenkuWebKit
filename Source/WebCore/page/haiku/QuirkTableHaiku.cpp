/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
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
