/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace WebCore {

/**
 * @brief Where sound goes: all that AudioRendererHaiku knows about it.
 *
 * Made, used and destroyed on the renderer's thread, so everything here but willBeDestroyed() may take its time.
 */
class AudioOutputHaiku {
public:
    /** @brief Fills a buffer with that many frames of stereo float. For a real-time thread: never waits. */
    using Fill = std::function<void(float*, size_t)>;
    /** @brief Makes an output for the given rate that calls the function for each buffer once started. Null if there is none. */
    using Factory = std::function<std::unique_ptr<AudioOutputHaiku>(int, Fill&&)>;

    /** @brief The function is not called any more afterwards. */
    virtual ~AudioOutputHaiku() = default;
    virtual bool start() = 0;
    virtual void stop() = 0;
    /** @brief How long from a call of the function until its first frame is heard, in microseconds. 0 if that is not known now. */
    virtual int64_t latency() = 0;
    /** @brief It will be destroyed, once the call that is perhaps going on has returned. On any thread; must not wait. */
    virtual void willBeDestroyed() { }
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
