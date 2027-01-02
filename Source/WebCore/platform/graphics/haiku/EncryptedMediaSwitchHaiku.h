/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(ENCRYPTED_MEDIA)

namespace WebCore {

/**
 * @brief Whether Encrypted Media Extensions are on. The one place that decides it.
 *
 * It has two users: the default of the EncryptedMediaAPIEnabled preference (WebKit::defaultEncryptedMediaEnabled()), which exposes
 * the interfaces to pages, and CDMFactory::platformRegisterFactories(), without which no key system is supported.
 * Off, unless WEBKIT_EME is set to something else than "" or "0": not finished yet. Never on without Media Source Extensions
 * (MediaSourceSwitchHaiku.h), the only way encrypted media is played here.
 */
WEBCORE_EXPORT bool isEncryptedMediaEnabledByDefault();

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA)
