/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>

namespace WebCore {

/**
 * @brief The playback clock of the Haiku MSE player: media time as a function of a time source.
 *
 * Media time = anchor + (source time - source time at the anchor) * rate while running, else the anchor. The time source
 * is the system's monotonic clock. Audio does not replace it, it corrects its speed a little (setTrim()), so the time only
 * goes back when the player sets it. Times are microseconds. Thread-safe: the player (main thread) and the audio renderer
 * control it, the video decoder thread reads it.
 */
class MediaClockHaiku {
public:
    using Source = std::function<int64_t()>;
    static constexpr double maximumRate = 1000;

    explicit MediaClockHaiku(Source&& source = systemTime)
        : m_source(static_cast<Source&&>(source))
    {
    }

    static int64_t systemTime()
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    int64_t time() const
    {
        std::lock_guard locker { m_lock };
        return timeWithLock();
    }

    /** @brief The media time if the clock is running. */
    std::optional<int64_t> runningTime() const
    {
        std::lock_guard locker { m_lock };
        return m_isRunning ? std::make_optional(timeWithLock()) : std::nullopt;
    }

    /** @brief Starts it, but so that it only leaves its present time at @a sourceTime; or changes when that will be. */
    void startAt(int64_t sourceTime)
    {
        std::lock_guard locker { m_lock };
        m_anchor = timeWithLock();
        m_sourceAnchor = std::max(sourceTime, m_source());
        m_isRunning = true;
    }

    /** @brief A factor close to 1 for the rate, to follow another clock. */
    void setTrim(double trim)
    {
        std::lock_guard locker { m_lock };
        if (trim == m_trim)
            return;
        anchorWithLock(timeWithLock());
        m_trim = trim;
    }

    int64_t sourceTime() const
    {
        std::lock_guard locker { m_lock };
        return m_source();
    }

    void setTime(int64_t time)
    {
        std::lock_guard locker { m_lock };
        anchorWithLock(time);
    }

    /** @brief 0 to maximumRate: a page can ask for anything. */
    void setRate(double rate)
    {
        rate = rate > 0 ? std::min(rate, maximumRate) : 0; // NaN: 0.
        std::lock_guard locker { m_lock };
        anchorWithLock(timeWithLock());
        m_rate = rate;
    }

    void setRunning(bool isRunning)
    {
        std::lock_guard locker { m_lock };
        if (m_isRunning == isRunning)
            return;
        anchorWithLock(timeWithLock());
        m_isRunning = isRunning;
    }

    void setSource(Source&& source)
    {
        std::lock_guard locker { m_lock };
        int64_t time = timeWithLock();
        m_source = static_cast<Source&&>(source);
        m_anchor = time;
        m_sourceAnchor = m_source(); // The old one's times mean nothing here.
    }

private:
    int64_t timeWithLock() const
    {
        return m_isRunning ? m_anchor + static_cast<int64_t>(std::max<int64_t>(m_source() - m_sourceAnchor, 0) * m_rate * m_trim) : m_anchor;
    }

    void anchorWithLock(int64_t time)
    {
        m_anchor = time;
        m_sourceAnchor = m_isRunning ? std::max(m_sourceAnchor, m_source()) : m_source(); // Not before startAt()'s time.
    }

    mutable std::mutex m_lock;
    Source m_source;
    int64_t m_anchor { 0 };
    int64_t m_sourceAnchor { 0 };
    double m_rate { 1 };
    double m_trim { 1 };
    bool m_isRunning { false };
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
