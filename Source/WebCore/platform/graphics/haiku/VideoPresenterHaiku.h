/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "VideoFrameHaiku.h"
#include <wtf/Function.h>
#include <wtf/RefCounted.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

class FloatRect;
class GraphicsContext;

/**
 * @brief Puts decoded frames on the screen: all that MediaPlayerPrivateHaikuMSE knows about how that is done.
 *
 * The player decides which frame is due. Main thread only; no function waits for the picture to be ready.
 */
class VideoPresenterHaiku : public RefCounted<VideoPresenterHaiku> {
public:
    /**
     * @brief Called for each show() with a frame, unless it was cancelled or replaced: with the frame when it takes the
     * place of the one before, or null if it cannot be shown. During show() if it was prepared, else later.
     */
    using ShownHandler = Function<void(const VideoFrameHaiku*)>;

    virtual ~VideoPresenterHaiku() = default;

    /** @brief Shows @a frame as soon as possible, and the one before until then. Null: no picture any more. */
    virtual void show(std::shared_ptr<const VideoFrameHaiku>) = 0;
    /** @brief @a frame will probably be shown next: get it ready. Not while a show() is outstanding. */
    virtual void prepare(std::shared_ptr<const VideoFrameHaiku>) = 0;
    /** @brief Forgets the frames that are not on the screen yet: they will not be shown. */
    virtual void cancel() = 0;
    /** @brief While not visible nothing is shown or prepared. What was on the screen comes back. */
    virtual void setVisible(bool) = 0;
    enum class PaintTarget : bool { Page, Canvas };
    /** @brief The page is being painted, with the video's box, i.e. its place and size, at the given rectangle; or a script
     * draws the current picture into a canvas. */
    virtual void paint(GraphicsContext&, const FloatRect&, PaintTarget) = 0;
    /** @brief How many of the frames shown never got to the user's eyes although the video was in view: it could not keep up. */
    virtual uint32_t missedFrames() const = 0;
    /** @brief The times between new pictures in the page since the last call, in microseconds. */
    virtual std::vector<int64_t> takeGaps() = 0;
    /** @brief What it has cost so far. Times in microseconds. */
    struct Statistics {
        uint32_t converted { 0 };
        int64_t conversionTime { 0 };
        size_t mostBitmaps { 0 };
        uint32_t shown { 0 };
        uint32_t paints { 0 };
        int64_t paintTime { 0 };
    };
    virtual Statistics statistics() const = 0;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
