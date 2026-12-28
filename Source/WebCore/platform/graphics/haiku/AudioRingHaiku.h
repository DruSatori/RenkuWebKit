/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

// The host test puts other threads' actions between two steps here, to have every order of them at will.
#ifndef AUDIO_TEST_POINT
#define AUDIO_TEST_POINT(name)
#endif

namespace WebCore {

/**
 * @brief Decoded audio on its way from AudioDecoderHaiku to the output's callback: stereo float at one rate, up to half a
 * second.
 *
 * What it holds is one uninterrupted stretch of media time, played at one speed: the writer fills gaps with silence and cuts
 * overlaps. So the media time of a frame follows from its number, and a frame is neither lost nor doubled unless the reader
 * skips.
 *
 * Threads: one writer (the decoder thread), one reader (the output's real-time callback), any number of observers.
 * The reader never waits, allocates or makes a system call. Reading and writing are only atomic operations on the two
 * positions. The one thing that both must not do at once is starting anew: the writer does that while it holds m_isBusy,
 * for a few assignments. The reader tries for it once per callback (Reader), and if it does not get it, there is silence
 * for that callback. The writer yields until the reader is done, some microseconds; it is not a real-time thread.
 *
 * invalidate(), on any thread, makes the content worthless at once: no new Reader gets at it. The writer finds out from
 * generation() and starts anew.
 *
 * Observers get a Snapshot. Its values are read one after the other while the writer and the reader go on, so they are only
 * near the truth, but always possible ones, and never of two contents.
 */
class AudioRingHaiku {
public:
    static constexpr int channels = 2;

    /** @name Any thread @{ */
    uint32_t invalidate() { return ++m_wantedGeneration; }
    uint32_t generation() const { return m_wantedGeneration; }

    struct Snapshot {
        size_t buffered { 0 }; /**< Frames; at most the capacity. */
        bool isComplete { false }; /**< The writer has written all there is. */
        int64_t position { 0 }; /**< The media time of the next frame to be read. */
        double speed { 1 };
    };
    /** @brief Nothing, if the content is not valid or changes at this moment. */
    Snapshot snapshot() const
    {
        const uint32_t version = m_version;
        if (version % 2 || !isValid())
            return { };
        // First what the reader has taken: what was written is never less than that, later even more so.
        const uint64_t read = m_read;
        AUDIO_TEST_POINT("snapshot");
        const uint64_t written = m_written;
        const bool isComplete = m_isComplete;
        const uint64_t capacity = m_rate / 2;
        const double speed = m_speed;
        const int64_t position = mediaTime(read);
        if (m_version != version || !isValid())
            return { };
        return { static_cast<size_t>(std::min(written - read, capacity)), isComplete, position, speed };
    }
    size_t buffered() const { return snapshot().buffered; }
    bool isComplete() const { return snapshot().isComplete; }
    /** @brief Frames per second, 0 before the first restart(). */
    int rate() const { return m_rate; }
    /** @} */

    /** @name Writer @{ */
    /** @brief Forgets everything; the next frame written is that of @a startTime (microseconds), each one after it @a speed / @a rate seconds of media later. */
    void restart(int64_t startTime, int rate, uint32_t generation, double speed = 1)
    {
        std::vector<float> samples; // Allocated and freed while the reader is not kept out.
        if (rate != m_rate)
            samples.resize(static_cast<size_t>(rate / 2) * channels);
        while (m_isBusy.exchange(true, std::memory_order_acquire))
            yield();
        m_version++;
        if (rate != m_rate)
            samples.swap(m_samples);
        m_rate = rate;
        m_startTime = startTime;
        m_speed = speed;
        m_read = 0;
        m_written = 0;
        m_isComplete = false;
        m_contentGeneration = generation;
        m_version++;
        m_isBusy.store(false, std::memory_order_release);
    }

    /** @brief Writes as many of @a frames as fit, silence if @a samples is null. @return how many. */
    size_t write(const float* samples, size_t frames)
    {
        const size_t capacity = m_samples.size() / channels;
        const uint64_t written = m_written;
        frames = std::min<uint64_t>(frames, capacity - (written - m_read.load(std::memory_order_acquire)));
        for (size_t done = 0; done < frames;) {
            const size_t at = (written + done) % capacity;
            const size_t part = std::min(frames - done, capacity - at);
            if (samples)
                std::copy_n(samples + done * channels, part * channels, &m_samples[at * channels]);
            else
                std::fill_n(&m_samples[at * channels], part * channels, 0.f);
            done += part;
        }
        m_written.store(written + frames, std::memory_order_release);
        return frames;
    }

    void setComplete(bool isComplete) { m_isComplete = isComplete; }
    /** @} */

    /** @brief The reader's access, for one callback. Everything but the conversion to bool needs that to be true. */
    class Reader {
    public:
        explicit Reader(AudioRingHaiku& ring)
            : m_ring(ring)
            , m_hasRing(!ring.m_isBusy.exchange(true, std::memory_order_acquire))
        {
        }
        ~Reader()
        {
            if (m_hasRing)
                m_ring.m_isBusy.store(false, std::memory_order_release);
        }
        Reader(const Reader&) = delete;
        Reader& operator=(const Reader&) = delete;

        explicit operator bool() const { return m_hasRing && m_ring.isValid(); }
        /** @brief Of what is read here. It can be outdated by now: generation() of the ring is the one that is wanted. */
        uint32_t generation() const { return m_ring.m_contentGeneration; }
        /** @brief The media time of the next frame, in microseconds. */
        int64_t position() const { return m_ring.mediaTime(m_ring.m_read); }
        double speed() const { return m_ring.m_speed; }

        size_t read(float* samples, size_t frames)
        {
            const size_t capacity = m_ring.m_samples.size() / channels;
            const uint64_t read = m_ring.m_read;
            frames = std::min<uint64_t>(frames, m_ring.m_written.load(std::memory_order_acquire) - read);
            for (size_t done = 0; done < frames;) {
                const size_t at = (read + done) % capacity;
                const size_t part = std::min(frames - done, capacity - at);
                std::copy_n(&m_ring.m_samples[at * channels], part * channels, samples + done * channels);
                done += part;
            }
            m_ring.m_read.store(read + frames, std::memory_order_release);
            AUDIO_TEST_POINT("read");
            return frames;
        }

        size_t skip(size_t frames)
        {
            const uint64_t read = m_ring.m_read;
            frames = std::min<uint64_t>(frames, m_ring.m_written.load(std::memory_order_acquire) - read);
            m_ring.m_read.store(read + frames, std::memory_order_release);
            return frames;
        }

    private:
        AudioRingHaiku& m_ring;
        const bool m_hasRing;
    };

private:
    bool isValid() const { return m_contentGeneration == m_wantedGeneration && m_rate; }
    static void yield();
    int64_t mediaTime(uint64_t frame) const { return m_startTime + static_cast<int64_t>(frame * m_speed * 1000000 / m_rate); }

    std::vector<float> m_samples; // Changed only with m_isBusy.
    std::atomic<int64_t> m_startTime { 0 }; // Likewise.
    std::atomic<double> m_speed { 1 }; // Likewise.
    std::atomic<int> m_rate { 0 };
    std::atomic<uint64_t> m_read { 0 }; // Frames since restart(), as the next.
    std::atomic<uint64_t> m_written { 0 };
    std::atomic<uint32_t> m_wantedGeneration { 1 };
    std::atomic<uint32_t> m_contentGeneration { 0 };
    std::atomic<uint32_t> m_version { 0 }; // Odd during restart().
    std::atomic<bool> m_isComplete { false };
    std::atomic<bool> m_isBusy { false };

    static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
