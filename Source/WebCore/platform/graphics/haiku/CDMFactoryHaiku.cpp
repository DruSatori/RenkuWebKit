/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "CDMFactory.h"

#if ENABLE(ENCRYPTED_MEDIA)

#include "CDMClearKey.h"
#include "EncryptedMediaSwitchHaiku.h"
#if ENABLE(MEDIA_SOURCE)
#include "MediaSourceSwitchHaiku.h"
#endif
#include <cstdlib>
#include <wtf/text/StringView.h>

namespace WebCore {

bool isEncryptedMediaEnabledByDefault()
{
#if ENABLE(MEDIA_SOURCE)
    static const bool enabled = [] {
        const char* value = getenv("WEBKIT_EME");
        if (!value || !isMediaSourceEnabledByDefault())
            return false;
        auto string = StringView::fromLatin1(value);
        return !string.isEmpty() && string != "0"_s;
    }();
    return enabled;
#else
    return false;
#endif
}

void CDMFactory::platformRegisterFactories(Vector<WeakRef<CDMFactory>>& factories)
{
    if (isEncryptedMediaEnabledByDefault())
        factories.append(CDMFactoryClearKey::singleton());
}

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA)
