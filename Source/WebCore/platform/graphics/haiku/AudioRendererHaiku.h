/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "AudioDecoderHaiku.h"
#include "AudioOutputHaiku.h"
#include "MediaClockHaiku.h"

namespace WebCore {

/**
 * @brief Plays one audio track and keeps it and the playback clock together.
 *
 * It has the decoder, the ring, the output and a thread of its own that watches over them. While there is audio to play,
 * the clock is run and held through setRunning() here.
 *
 * The clock follows the audio, but stays a clock of its own: it runs by the system's time, and this class only makes it up to
 * 1 % faster or slower until both agree to 10 ms. If they are further apart than 100 ms (an output that skipped buffers,
 * started late, or whose latency jumped), the audio moves: frames are skipped, or silence is put in. So the time never
 * jumps or goes back because of the audio, the choice of video frames is not disturbed, and if the output dies the clock just
 * goes on.
 *
 * Starting: setRunning(true) waits for 200 ms of decoded audio, or the last of it. Then the output is asked to play, and the
 * clock starts at the moment its first frame will be heard; at the latest after startLimit. Audio that comes later joins
 * where the clock is.
 *
 * Holding: at setRunning(false) the audio fades out in 10 ms. What was handed to the output by then has been heard, or will
 * be; it goes on after that.
 *
 * Running out of decoded audio holds the clock once everything handed over has been heard, like at the start, unless the
 * decoder has nothing to do for startLimit: then the track has a hole, and the clock goes on without it. A decoder that waits for
 * a key has something to do: the clock is held until the key comes.
 *
 * Breaks: where the sound stops short (a flush, a hole, frames that are skipped), the last sample fades away in 10 ms while
 * what follows fades in, so that nothing clicks.
 *
 * Other speeds: setPlaybackRate(). What was handed over is heard at the old speed, while the clock changes at once. So the
 * audio of the new speed begins at the time that the clock will show when it is heard: a piece is left out when it gets
 * faster, and heard again when it gets slower. In between there is silence for as long as decoding takes, some 20 ms.
 *
 * No output: if none can be made, or it stops asking for audio for a second, that is reported once (Event::OutputFailed) and
 * the clock runs as if there were no audio, until retryOutput(). The owner should stop enqueueing then, and flush() before
 * it enqueues again. An output that is stuck in a call never holds the clock for longer than startLimit either.
 *
 * Threads: the owner (the main thread) calls everything here. It never waits: the lock is only held for a few assignments,
 * and the output, which can take 15 seconds to be made, is only ever touched by the renderer's thread, including its
 * destruction after this object is gone. The real-time thread runs fill(), which takes no lock: it reads atomic wishes
 * (whether to play, volume, how far to move) and writes atomic facts (when it was called, what it handed over). How the
 * ring avoids waiting is described there.
 *
 * Only uses FFmpeg and the C++ standard library, for Tools/haiku-tests/mse/audio-test.
 */
class AudioRendererHaiku {
public:
    static constexpr int64_t startLimit = 500000;
    static constexpr int64_t outputSilenceLimit = 1000000; /**< Without a call from the output it is taken for dead. */
    static constexpr int64_t enoughToStart = 200000;
    static constexpr int64_t enoughToJoin = 100000; /**< A clock that runs already. */

    enum class Event : uint8_t {
        NeedsInput, /**< The decoder's. */
        Failed, /**< The decoder's: the media is bad. */
        OutputFailed,
        ClockChanged, /**< The clock was started or held by the renderer. */
        KeyWaitChanged, /**< The decoder's. */
    };
    /** @brief Called without a lock, on the renderer's or the decoder's thread. It may be called once more after the renderer is gone. */
    using EventHandler = std::function<void(Event)>;

    struct Statistics {
        AudioDecoderHaiku::Statistics decoder;
        uint64_t framesPlayed { 0 }; /**< Handed to the output, without silence. */
        uint64_t framesSkipped { 0 }; /**< To catch up. */
        uint64_t framesOfSilence { 0 }; /**< Put in to wait. */
        uint32_t underruns { 0 }; /**< Buffers that could not be filled. */
        int64_t latency { 0 };
        int64_t error { 0 }; /**< How far the audio is ahead of the clock, in microseconds, when last looked at. */
        int64_t worstError { 0 }; /**< Since the last start, after the first second. */
        float peak { 0 }; /**< Of the samples before WEBKIT_MEDIA_SILENT zeroes them. */
    };

    /** @param isSilent all output is zero, everything else as usual. By default whether WEBKIT_MEDIA_SILENT is set. */
    AudioRendererHaiku(std::shared_ptr<MediaClockHaiku>, AudioOutputHaiku::Factory&&, EventHandler&&, bool isSilent = isSilentByEnvironment());
    ~AudioRendererHaiku();
    AudioRendererHaiku(const AudioRendererHaiku&) = delete;
    AudioRendererHaiku& operator=(const AudioRendererHaiku&) = delete;

    static bool isSilentByEnvironment();

    AudioDecoderHaiku& decoder() { return *m_decoder; }

    /** @brief Runs or holds the clock. If it runs already (this renderer is new), the audio joins it. */
    void setRunning(bool);
    enum class RateChange : uint8_t {
        None, /**< Nothing to do: everything goes on. */
        NeedsAudio, /**< Everything was flushed. Enqueue again from the clock's time on. */
        Silent, /**< No sound at this rate: isUsable() is false. */
    };
    /** @brief The clock's new rate, which the owner has set there before. Outside AudioTempoHaiku's limits there is no sound. */
    RateChange setPlaybackRate(double, bool preservesPitch);
    /** @brief Whether audio should be enqueued: the rate allows it, and there is or may be an output. */
    bool isUsable() const;
    /** @brief Tries again to make an output, if that failed. @return whether it had. */
    bool retryOutput();
    /** @brief 0 to 1; changes within 10 ms. */
    void setVolume(float);

    /** @brief Forgets all audio that was not handed over yet; what is enqueued from now on begins at @a startTime. */
    void flush(int64_t startTime);
    /** @brief While running: the clock is held because playback has used up all decoded audio, not because it only starts. */
    bool hasRunDry() const;
    /** @brief While running: the clock is held because there is no decoded audio, for whatever reason. */
    bool isWaitingForAudio() const;

    /** @brief The media time after the last frame handed over since the last flush(); its start time if there was none. */
    int64_t handedOverUntil() const;

    Statistics statistics() const;

private:
    struct State;
    static void* threadMain(void*);

    std::shared_ptr<State> m_state;
    std::unique_ptr<AudioDecoderHaiku> m_decoder;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
