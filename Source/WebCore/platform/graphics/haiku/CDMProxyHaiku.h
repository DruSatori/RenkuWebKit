/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(ENCRYPTED_MEDIA) && ENABLE(MEDIA_SOURCE)

#include <memory>

namespace WebCore {

class CDMInstance;
class SampleDecryptorHaiku;

/**
 * @brief What decrypts for @a instance. Null if nothing does: then encrypted media waits for its key for ever.
 *
 * The one place where the media engine and the key systems meet. Another one needs its CDMPrivate and CDMInstance, a
 * SampleDecryptorHaiku, and a case in here.
 */
std::shared_ptr<SampleDecryptorHaiku> sampleDecryptorFor(CDMInstance&);

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA) && ENABLE(MEDIA_SOURCE)
