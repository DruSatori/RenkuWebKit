/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "VideoFrameHaiku.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace WebCore {

/**
 * @brief Converts decoded frames to B_RGB32 bitmaps with libswscale, one at a time, on a thread of its own.
 *
 * Threads: as VideoDecoderHaiku. No function waits for a conversion, nor does the destructor. The scaler belongs to the
 * converter thread; one lock guards the request.
 *
 * Cancelling: a request that has not begun is forgotten. One that is running goes on to its end (some milliseconds) and
 * its result is thrown away, or, if it was just being handed over, arrives with its old number.
 *
 * Limits: maximumBitmaps exist at a time, in use, being converted into or kept for the next frame. If all are in use the
 * thread waits until the owner gives one back.
 *
 * Only uses FFmpeg and the C++ standard library, for Tools/haiku-tests/mse/video-test.
 */
class VideoConverterHaiku {
public:
    /** The one on screen, the next one, and one whose conversion was cancelled too late. */
    static constexpr size_t maximumBitmaps = 3;

    /** @brief The pixels of a converted frame: a BBitmap, or plain memory in the host test. Made and freed on any thread. */
    class Bitmap {
    public:
        virtual ~Bitmap() = default;
        virtual uint8_t* bits() = 0;
        virtual size_t bytesPerRow() const = 0;
    };
    /** @brief Makes a bitmap of the given width and height; null on failure. */
    using BitmapFactory = std::function<std::unique_ptr<Bitmap>(int, int)>;

    /** @brief Gets a request's number and its bitmap, null if it cannot be converted. On the converter thread, without a
     * lock. May be called once more after the converter is gone. */
    using ResultHandler = std::function<void(uint64_t, std::shared_ptr<Bitmap>)>;

    struct Statistics {
        uint32_t converted { 0 };
        int64_t time { 0 }; /**< Microseconds, for all of them. */
        size_t bitmaps { 0 }; /**< Alive now. */
        size_t mostBitmaps { 0 };
    };

    VideoConverterHaiku(BitmapFactory&&, ResultHandler&&);
    ~VideoConverterHaiku();
    VideoConverterHaiku(const VideoConverterHaiku&) = delete;
    VideoConverterHaiku& operator=(const VideoConverterHaiku&) = delete;

    /** @brief Converts a frame, instead of the one asked for before if that is not done. @return its number, not 0. */
    uint64_t convert(std::shared_ptr<const VideoFrameHaiku>);
    void cancel();

    Statistics statistics() const;

private:
    struct State;
    class Pool;
    static void* threadMain(void*);

    std::shared_ptr<State> m_state;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
