/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(ENCRYPTED_MEDIA)

namespace WebCore {

enum class MediaKeySessionClosedReason : uint8_t {
    InternalError,
    ClosedByApplication,
    ReleaseAcknowledged,
    HardwareContextReset,
    ResourceEvicted
};

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA)
