/*
 * Copyright (C) 2019 Haiku, Inc.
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
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataStoreParameters.h"

#include <WebCore/NotImplemented.h>
#include <FindDirectory.h>
#include <Path.h>
#include <image.h>
#include <wtf/NeverDestroyed.h>

namespace WebKit {

// ~/config/settings/<app> or ~/config/cache/<app>, named after the running
// executable, for data stores created without base directories.
static String applicationDirectory(directory_which which)
{
    BPath path;
    if (find_directory(which, &path) != B_OK)
        return { };

    image_info info;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
        if (info.type == B_APP_IMAGE) {
            path.Append(BPath(info.name).Leaf());
            break;
        }
    }
    return String::fromUTF8(path.Path());
}

void WebsiteDataStore::platformInitialize()
{
}

void WebsiteDataStore::platformDestroy()
{
}

#if !USE(CURL)
void WebsiteDataStore::platformSetNetworkParameters(WebsiteDataStoreParameters&)
{
}
#endif

String WebsiteDataStore::cacheDirectoryFileSystemRepresentation(const String& directoryName,
    const WTF::String& baseCacheDirectory, WebsiteDataStore::ShouldCreateDirectory)
{
    if (!baseCacheDirectory.isNull())
        return FileSystem::pathByAppendingComponent(baseCacheDirectory, directoryName);
    static NeverDestroyed<String> cacheDirectory = applicationDirectory(B_USER_CACHE_DIRECTORY);
    return FileSystem::pathByAppendingComponent(cacheDirectory.get(), directoryName);
}

String WebsiteDataStore::websiteDataDirectoryFileSystemRepresentation(const String& directoryName,
    const WTF::String& baseDataDirectory, WebsiteDataStore::ShouldCreateDirectory)
{
    if (!baseDataDirectory.isNull())
        return FileSystem::pathByAppendingComponent(baseDataDirectory, directoryName);
    static NeverDestroyed<String> dataDirectory = applicationDirectory(B_USER_SETTINGS_DIRECTORY);
    return FileSystem::pathByAppendingComponent(dataDirectory.get(), directoryName);
}

// The curl default is cookie.jar.db in the current directory.
String WebsiteDataStore::defaultCookieStorageFile(const String& baseDataDirectory)
{
    return websiteDataDirectoryFileSystemRepresentation("cookie.jar.db"_s, baseDataDirectory);
}

UnifiedOriginStorageLevel WebsiteDataStore::defaultUnifiedOriginStorageLevel()
{
    return UnifiedOriginStorageLevel::None;
}

} // namespace WebKit
