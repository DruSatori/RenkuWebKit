/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstddef>
#include <pthread.h>

namespace WebCore {

/**
 * @brief Starts the thread of VideoDecoderHaiku or VideoConverterHaiku, which nobody joins.
 *
 * With 1 MiB of stack: Haiku gives a pthread 256 KiB unless asked, and these run libavcodec and libswscale.
 *
 * @return false if there is no thread; @a argument is still the caller's then.
 */
inline bool startVideoThread(void* (*function)(void*), void* argument)
{
    constexpr size_t stackSize = 1024 * 1024;
    pthread_attr_t attributes;
    if (pthread_attr_init(&attributes))
        return false;
    pthread_t thread;
    bool isStarted = !pthread_attr_setstacksize(&attributes, stackSize)
        && !pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED)
        && !pthread_create(&thread, &attributes, function, argument);
    pthread_attr_destroy(&attributes);
    return isStarted;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
