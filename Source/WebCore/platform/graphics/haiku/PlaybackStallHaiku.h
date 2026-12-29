/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstdint>
#include <optional>

namespace WebCore {

/**
 * @brief Decides when playback goes on after it ran out of data.
 *
 * With every little piece that comes, it would play for a moment and stop again. So once it has run out, it waits until there
 * is enough for a second, or everything there will be. As nobody knows whether more comes, that takes a second at most from
 * when there is something to play: the last piece of a live stream that ends without saying so is played too.
 *
 * Only after running out while playing. Starting, resuming after a pause and seeking wait for nothing here: the owner calls
 * clear() then.
 *
 * Times are microseconds of real time. For one thread. No WebCore, for Tools/haiku-tests/mse/video-test.
 */
class PlaybackStallHaiku {
public:
    static constexpr int64_t enough = 1000000;
    static constexpr int64_t longestWait = 1000000;

    /** @brief Playback has run out of data. */
    void begin()
    {
        m_isStalled = true;
        m_hasDataSince.reset();
    }

    void clear() { m_isStalled = false; }

    /** @brief The page should be told that playback waits. */
    bool isStalled() const { return m_isStalled; }

    /**
     * @brief Whether playback may run, which ends the stall. To be asked whenever the data changes, and at the deadline().
     * @param ahead how long it could play now, 0 if not at all.
     * @param isAll there is no more to wait for.
     */
    bool mayRun(int64_t now, int64_t ahead, bool isAll)
    {
        if (ahead <= 0) {
            m_hasDataSince.reset();
            return false;
        }
        if (!m_isStalled)
            return true;
        if (!m_hasDataSince)
            m_hasDataSince = now;
        if (!isAll && ahead < enough && now - *m_hasDataSince < longestWait)
            return false;
        m_isStalled = false;
        return true;
    }

    /** @brief When it goes on if nothing changes. */
    std::optional<int64_t> deadline() const { return m_isStalled && m_hasDataSince ? std::make_optional(*m_hasDataSince + longestWait) : std::nullopt; }

private:
    bool m_isStalled { false };
    std::optional<int64_t> m_hasDataSince; // While stalled.
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
