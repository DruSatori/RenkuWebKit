/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(ENCRYPTED_MEDIA)

#include <wtf/text/WTFString.h>

namespace WebCore {

struct MediaKeysPolicy {
    String minHdcpVersion; // Null if it is not present.
};

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA)
