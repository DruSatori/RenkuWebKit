/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace WebCore {

/**
 * @brief Counts the frames of a video in the page that the user should have seen but the page was too slow to paint.
 *
 * Each frame shown asks for a paint. If another one takes its place first, nobody has seen it. That is a miss only if the
 * video is being painted all the time, and just not often enough: so the frames replaced between two paints count when the
 * second paint comes, and only if it comes within longestGap of the first. Out of view (scrolled away, in a clipped box,
 * display: none) there are no paints, and the first one afterwards comes later than that. Shorter than longestGap out of
 * view may count, and so slow that it paints less than twice a second does not.
 *
 * Time in microseconds. Not thread-safe.
 */
class VideoPaintCounterHaiku {
public:
    static constexpr int64_t longestGap = 500000;

    /** @brief A frame has taken the place of the one before. */
    void frameShown()
    {
        m_replaced += m_isUnpainted;
        m_isUnpainted = true;
    }

    /** @brief The page has begun to paint the video. */
    void pagePainted(int64_t time)
    {
        if (m_lastPaint && time - *m_lastPaint <= longestGap)
            m_missed += m_replaced;
        m_lastPaint = time;
        if (m_isUnpainted) {
            if (m_lastPicture && m_gaps.size() < mostGaps)
                m_gaps.push_back(time - *m_lastPicture);
            m_lastPicture = time;
        }
        m_replaced = 0;
        m_isUnpainted = false;
    }

    /** @brief Playback jumps, stops or is hidden: what was not painted until now does not count, nor the time without paints. */
    void reset()
    {
        m_lastPaint.reset();
        m_lastPicture.reset();
        m_replaced = 0;
        m_isUnpainted = false;
    }

    /** @brief How many frames were missed. Each of them was shown once with frameShown(). */
    uint32_t missed() const { return m_missed; }

    /**
     * @brief The times from each new picture painted to the next since the last call: whether playback is even, which the
     * number of missed frames does not say. Also the long ones that missed() leaves out. No more than mostGaps.
     */
    std::vector<int64_t> takeGaps() { return std::exchange(m_gaps, { }); }

private:
    static constexpr size_t mostGaps = 1000; // More than there are in an interval, for when nobody takes them.

    std::optional<int64_t> m_lastPaint;
    std::optional<int64_t> m_lastPicture; /**< The last paint with a frame that was not painted before. */
    std::vector<int64_t> m_gaps;
    uint32_t m_replaced { 0 }; /**< Since m_lastPaint. */
    uint32_t m_missed { 0 };
    bool m_isUnpainted { false }; /**< The frame shown now was not painted yet. */
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
