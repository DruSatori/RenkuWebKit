/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#include <cstdint>

namespace WebCore {

/**
 * @brief What navigator.mediaCapabilities calls smooth on this port. The one place for these limits.
 *
 * Fixed, and the same on every machine of an architecture: the steps timed one by one promise far more than playback in a page
 * keeps, as most of the time goes into painting page, window and screen. Nor do they tell sites how fast this machine is.
 *
 * Frames not shown when a clip of 10 s plays at its own size in a page (December 2026):
 *
 *                          720p60   1080p30   1080p60
 *   N100, H.264            0        0         193 to 281 of 600
 *   N100, AV1              0        0         211 to 242 of 600
 *   Core 5 320, H.264      -        0         114 to 149 of 600
 *
 * The steps of 1080p60 timed one by one (decoding on one thread, converting, painting) take 44 % of the time there is on the N100
 * and 35 % on the other: it is not the decoder, and AV1 needs no limit of its own.
 *
 * arm64 has a lower limit, measured on a Raspberry Pi 4 (4 Cortex-A72), a film in a page with rounded corners:
 *
 *                          480p30   720p30   720p60
 *   frames not shown       2 %      8 %      55 %
 *
 * A stopgap: faster arm64 machines get it, too. It only advises: what is not smooth is still supported and plays.
 *
 * On systems started not long before: app_server slows down with each update of a page, and loses more with time.
 *
 * No WebCore, for Tools/haiku-tests/mse/video-test.
 */
struct SmoothVideoLimitsHaiku {
    // 31 and not 30: rates such as 30.02 are 30 to everybody.
#if defined(__aarch64__)
    static constexpr double pixelsPerSecond = 1280. * 720 * 31;
#else
    static constexpr double pixelsPerSecond = 1920. * 1088 * 31;
#endif

    static bool isSmooth(uint32_t width, uint32_t height, double framesPerSecond)
    {
        return static_cast<double>(width) * height * framesPerSecond <= pixelsPerSecond;
    }
};

} // namespace WebCore
