/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstdint>
#include <memory>

struct AVFrame;

namespace WebCore {

/**
 * @brief A decoded picture as the decoder made it, usually planar YUV. Immutable; shared by reference.
 *
 * The pixels, their format and size and the sample aspect ratio are in the AVFrame, which holds references to the decoder's
 * buffers. Next to it is what has to be worked out from the stream: read these, not the AVFrame's fields.
 */
struct VideoFrameHaiku {
    struct Deleter {
        void operator()(const AVFrame*) const;
    };

    std::unique_ptr<const AVFrame, Deleter> data;
    int displayWidth { 0 }; /**< In square pixels, i.e. with the sample aspect ratio applied. */
    int displayHeight { 0 };
    int colorMatrix { 0 }; /**< An AVColorSpace, never unspecified. */
    bool isFullRange { false };
    int64_t presentationTime { 0 }; /**< Microseconds, of the MediaSample. */
    int64_t duration { 0 };
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
