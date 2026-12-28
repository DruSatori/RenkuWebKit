/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "AudioRendererHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "MediaSilenceHaiku.h"
#include "VideoThreadHaiku.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <wtf/StdLibExtras.h>

namespace WebCore {

namespace {

constexpr int64_t none = std::numeric_limits<int64_t>::min();
constexpr int64_t rampTime = 10000; // From silence to full volume.
constexpr int64_t correctedAbove = 10000;
constexpr int64_t correctedUntil = 2000;
constexpr int64_t movedAbove = 100000;
constexpr double strongestTrim = 0.01;
constexpr int64_t lingerTime = 1000000; // How long the output stays started without anything to play.
constexpr int64_t latencyInterval = 500000;

} // namespace

/** @brief What the owner, the renderer's thread and the real-time thread share. */
struct AudioRendererHaiku::State {
    State(std::shared_ptr<MediaClockHaiku>&& clock, AudioOutputHaiku::Factory&& factory, EventHandler&& handler, bool isSilent)
        : clock(WTF::move(clock))
        , factory(WTF::move(factory))
        , handler(WTF::move(handler))
        , isSilent(isSilent)
        , ring(std::make_shared<AudioRingHaiku>())
    {
        for (auto& offset : offsets)
            offset = none;
    }

    const std::shared_ptr<MediaClockHaiku> clock;
    const AudioOutputHaiku::Factory factory;
    const EventHandler handler;
    const bool isSilent;
    const std::shared_ptr<AudioRingHaiku> ring;

    // Wishes to the real-time thread.
    std::atomic<bool> isOpen { false }; // Play. Otherwise fade out and leave the ring alone.
    std::atomic<uint32_t> epoch { 0 }; // Counts the starts. New: what was known about the timing is void.
    std::atomic<int64_t> move { 0 }; // Frames to skip; negative: of silence to put in.
    std::atomic<float> volume { 1 };

    // Facts from it.
    static constexpr size_t offsetCount = 16;
    // Media time of a buffer's first frame less the time of the call, for the last buffers of offsetsEpoch. Calls are at
    // times late but never early, so the largest is the best.
    std::array<std::atomic<int64_t>, offsetCount> offsets;
    std::atomic<uint32_t> offsetsEpoch { 0 };
    std::atomic<int64_t> lastCall { none };
    std::atomic<int64_t> handedOverUntil { 0 };
    std::atomic<uint32_t> handedOverGeneration { 0 }; // The ring's.
    std::atomic<uint32_t> underruns { 0 };
    std::atomic<uint64_t> framesPlayed { 0 };
    std::atomic<uint64_t> framesSkipped { 0 };
    std::atomic<uint64_t> framesOfSilence { 0 };
    std::atomic<float> peak { 0 };

    // The real-time thread's own.
    float gain { 0 };
    uint32_t playedEpoch { 0 };
    size_t nextOffset { 0 };
    uint64_t silenceLeft { 0 };

    enum class Phase : uint8_t {
        Held,
        Waiting, // For decoded audio; the clock is held.
        Starting, // For the output's first call; the clock is going to start at the latest at the start limit.
        Playing,
        Free, // The clock runs, there is no audio to play now.
    };

    mutable std::mutex lock; // For everything below.
    std::condition_variable changed;
    Phase phase { Phase::Held };
    AudioDecoderHaiku* decoder { nullptr }; // Null before it is made and once the owner is gone.
    bool isEnding { false };
    bool shouldRun { false };
    bool isActive { true };
    bool isOutputUsable { true };
    bool isBusy { false }; // The renderer's thread is in a call to the output or the handler, which may take long.
    AudioOutputHaiku* output { nullptr }; // The renderer's thread owns it, and alone may use it, except for willBeDestroyed().
    int64_t promisedStart { 0 }; // While Waiting: when the clock starts if the renderer's thread stays busy until then.
    // At a start the audio is moved if it is off, rather than the clock over some seconds: looked at after the first buffer,
    // and once more after four, as a single call may have come late. How often still.
    int alignmentsLeft { 0 };
    bool isCorrecting { false }; // synchronize() trims the clock until the error is small.
    int64_t phaseSince { 0 };
    int64_t clockStart { 0 }; // When the clock leaves the time at which it was started last.
    int64_t startTime { 0 }; // Of the last flush.
    uint32_t seenUnderruns { 0 };
    bool hasRunDry { false }; // While playing: a buffer could not be filled.
    int64_t latency { 0 };
    int64_t error { 0 };
    int64_t worstError { 0 };

    int64_t now() const { return clock->sourceTime(); }

    void fill(float*, size_t);
    void run();

    /** @name With the lock @{ */
    bool isUsable() const { return isActive && isOutputUsable; }
    void enter(Phase next)
    {
        phase = next;
        phaseSince = now();
        promisedStart = 0;
        if (next != Phase::Starting && next != Phase::Playing)
            isOpen = false;
        if (next != Phase::Playing) {
            clock->setTrim(1);
            hasRunDry = false;
        }
        if (decoder)
            decoder->setIsBeingRead(next == Phase::Starting || next == Phase::Playing);
    }
    void open()
    {
        move = 0;
        epoch++;
        isOpen = true;
        seenUnderruns = underruns;
    }
    std::optional<int64_t> largestOffset(size_t atLeast) const;
    bool step();
    void synchronize();
    /** @} */
};

/**
 * @brief Fills one buffer. The output's real-time thread; the only place where samples leave for an output.
 *
 * No lock, allocation, system call or logging. The system's monotonic clock is read without entering the kernel.
 */
void AudioRendererHaiku::State::fill(float* samples, size_t frames)
{
    const int64_t called = MediaClockHaiku::systemTime();
    lastCall = called;
    size_t done = 0;
    if (AudioRingHaiku::Reader reader { *ring }) {
        const bool shouldPlay = isOpen;
        const uint32_t wantedEpoch = epoch;
        const int rate = ring->rate();
        if (shouldPlay && wantedEpoch != playedEpoch) {
            playedEpoch = wantedEpoch;
            for (auto& offset : offsets)
                offset = none;
            offsetsEpoch = wantedEpoch;
            nextOffset = 0;
            silenceLeft = 0;
            gain = 0;
        }
        if (int64_t distance = shouldPlay ? move.load() : 0) {
            if (distance > 0)
                framesSkipped += reader.skip(distance);
            else
                silenceLeft = -distance;
            for (auto& offset : offsets)
                offset = none;
            // Last: once it is 0, synchronize() looks at the offsets, and they must not be those from before the move.
            AUDIO_TEST_POINT("moved");
            move = 0;
        }
        if (shouldPlay && silenceLeft) {
            done = std::min<uint64_t>(frames, silenceLeft);
            std::fill_n(samples, done * AudioRingHaiku::channels, 0.f);
            silenceLeft -= done;
            framesOfSilence += done;
        }

        // Fading out also takes from the ring.
        const float step = 1000000.f / rampTime / rate;
        size_t wanted = frames - done;
        if (!shouldPlay)
            wanted = std::min<size_t>(wanted, gain > step ? std::ceil(gain / step) - 1 : 0); // Up to the last audible one.
        const int64_t position = reader.position();
        float* out = samples + done * AudioRingHaiku::channels;
        const size_t got = reader.read(out, wanted);
        const float target = shouldPlay ? volume.load() : 0;
        float loudest = peak;
        for (size_t i = 0; i < got; i++, out += 2) {
            if (gain != target)
                gain = gain < target ? std::min(gain + step, target) : std::max(gain - step, target);
            out[0] *= gain;
            out[1] *= gain;
            loudest = std::max({ loudest, std::abs(out[0]), std::abs(out[1]) });
        }
        peak = loudest;
        if (got < wanted) {
            gain = 0; // Fade in after the hole.
            if (shouldPlay && !ring->isComplete())
                underruns++;
        } else if (!shouldPlay)
            gain = 0;
        if (got) {
            framesPlayed += got;
            // The generation of what was read; a flush may have come since. It is written last: who finds the present one
            // finds a position that belongs to it.
            handedOverUntil = reader.position();
            handedOverGeneration = reader.generation();
            if (shouldPlay)
                offsets[nextOffset++ % offsetCount] = position - called - static_cast<int64_t>(done) * 1000000 / rate;
        }
        done += got;
    }
    std::fill_n(samples + done * AudioRingHaiku::channels, (frames - done) * AudioRingHaiku::channels, 0.f);

    // The last thing that is done to any buffer: see WEBKIT_MEDIA_SILENT.
    if (isSilent)
        std::fill_n(samples, frames * AudioRingHaiku::channels, 0.f);
}

std::optional<int64_t> AudioRendererHaiku::State::largestOffset(size_t atLeast) const
{
    if (offsetsEpoch != epoch)
        return std::nullopt;
    int64_t largest = none;
    size_t count = 0;
    for (auto& offset : offsets) {
        int64_t value = offset;
        count += value != none;
        largest = std::max(largest, value);
    }
    return count >= atLeast ? std::make_optional(largest) : std::nullopt;
}

/** @brief Compares the clock with what is heard, and corrects one of them. */
void AudioRendererHaiku::State::synchronize()
{
    if (move || ring->isComplete())
        return clock->setTrim(1); // The last buffers say nothing: they were not full.
    const int64_t time = now();
    auto offset = largestOffset(alignmentsLeft == 2 ? 1 : 4);
    if (!offset || time < clockStart)
        return; // The clock still stands: nothing to compare.
    error = *offset + time - latency - clock->time();
    if (time - phaseSince > 1000000)
        worstError = std::max(worstError, std::abs(error));
    if (std::abs(error) > (alignmentsLeft ? correctedAbove : movedAbove)) {
        // Behind: skip. Ahead: wait.
        move = -error * ring->rate() / 1000000;
        clock->setTrim(1);
        alignmentsLeft = std::max(alignmentsLeft - 1, 0);
        return;
    }
    if (alignmentsLeft)
        alignmentsLeft--;
    // Hysteresis: once begun, until it is really good.
    static constexpr double correctionTime = 2000000;
    if (std::abs(error) < correctedUntil)
        clock->setTrim(1);
    else if (std::abs(error) > correctedAbove || isCorrecting)
        clock->setTrim(1 + std::clamp(error / correctionTime, -strongestTrim, strongestTrim));
    isCorrecting = std::abs(error) > (isCorrecting ? correctedUntil : correctedAbove);
}

/** @brief Goes from one phase to the next if it is time. @return whether the clock was started or held. */
bool AudioRendererHaiku::State::step()
{
    if (!isUsable() || !shouldRun)
        return false;
    const int64_t time = now();
    const auto [buffered, isComplete] = ring->snapshot();
    const bool hasEnough = isComplete || (buffered && static_cast<int64_t>(buffered) * 1000000 / ring->rate() >= enoughToStart);
    switch (phase) {
    case Phase::Held:
        return false;
    case Phase::Waiting:
        if (int64_t start = std::exchange(promisedStart, 0)) {
            if (time >= start) {
                enter(Phase::Free); // Too late: the clock runs, and the audio joins it.
                return false;
            }
            clock->setRunning(false);
        }
        if (hasEnough && buffered) {
            enter(Phase::Starting);
            open();
            clock->startAt(time + startLimit);
            return true;
        }
        if (isComplete || (time - phaseSince > startLimit && (!decoder || decoder->isIdle()))) {
            enter(Phase::Free);
            clock->startAt(time);
            return true;
        }
        return false;
    case Phase::Starting:
        if (auto offset = largestOffset(1)) {
            // The clock's time T, where it stands, is heard when offset + time - latency = T.
            enter(Phase::Playing);
            // If that is over, because the last pause was too short for what had been handed over, the audio has to wait.
            clockStart = clock->time() - *offset + latency;
            clock->startAt(clockStart);
            alignmentsLeft = 2;
            worstError = 0;
            return true;
        }
        if (time - phaseSince > startLimit) {
            enter(Phase::Playing); // The clock is running already.
            alignmentsLeft = 2;
        }
        return false;
    case Phase::Playing:
        if (!buffered && isComplete) {
            enter(Phase::Free);
            return false;
        }
        if (underruns != seenUnderruns) {
            seenUnderruns = underruns;
            hasRunDry = true;
        }
        if (hasRunDry) {
            // What was handed over is still being heard, for as long as the latency. The clock may go on until its end; often
            // that is the end of what is buffered, where the owner holds it. If there is more before, the clock has to wait
            // as long as the hole was: starting again sees to that.
            if (!buffered && clock->time() < handedOverUntil)
                return false;
            enter(Phase::Waiting);
            clock->setRunning(false);
            return true;
        }
        synchronize();
        return false;
    case Phase::Free:
        if (hasEnough && buffered) {
            enter(Phase::Playing);
            open();
            alignmentsLeft = 2;
        }
        return false;
    }
    return false;
}

/** @brief The renderer's thread: the only one that touches the output. */
void AudioRendererHaiku::State::run()
{
    std::unique_ptr<AudioOutputHaiku> ownedOutput;
    bool isStarted = false;
    int64_t startedAt = 0;
    int64_t nextLatency = 0;

    std::unique_lock locker { lock };
    auto unlocked = [&](auto function) {
        isBusy = true;
        locker.unlock();
        function();
        locker.lock();
        isBusy = false;
    };
    auto fail = [&] {
        isOutputUsable = false;
        enter(Phase::Held);
        if (shouldRun)
            clock->startAt(now());
        isStarted = false;
        output = nullptr;
        unlocked([&] {
            ownedOutput.reset();
            handler(Event::OutputFailed);
        });
    };
    while (!isEnding) {
        if (step()) {
            unlocked([&] {
                handler(Event::ClockChanged);
            });
            continue;
        }

        const bool isNeeded = isUsable() && (phase == Phase::Starting || phase == Phase::Playing);
        if (isNeeded && !isStarted) {
            const int rate = ring->rate();
            bool isGood = true;
            int64_t current = 0;
            unlocked([&] {
                if (!ownedOutput) {
                    ownedOutput = factory(rate, [this](float* samples, size_t frames) {
                        fill(samples, frames);
                    });
                }
                current = ownedOutput ? ownedOutput->latency() : 0;
                isGood = ownedOutput && ownedOutput->start();
            });
            if (isEnding)
                break;
            output = ownedOutput.get();
            if (current)
                latency = current;
            if (!isGood) {
                fail();
                continue;
            }
            isStarted = true;
            startedAt = now();
            nextLatency = startedAt + latencyInterval;
        } else if (isStarted) {
            const int64_t time = now();
            if (isNeeded && time - std::max(startedAt, lastCall.load()) > outputSilenceLimit) {
                fail();
                continue;
            }
            const bool isLeft = !isNeeded && time - phaseSince > lingerTime;
            if (isLeft || time >= nextLatency) {
                int64_t current = 0;
                unlocked([&] {
                    if (isLeft)
                        ownedOutput->stop();
                    else
                        current = ownedOutput->latency();
                });
                if (isLeft)
                    isStarted = false;
                else if (current)
                    latency = current;
                nextLatency = now() + latencyInterval;
                continue;
            }
        }

        switch (phase) {
        case Phase::Held:
            if (isStarted)
                changed.wait_for(locker, std::chrono::milliseconds(200));
            else
                changed.wait(locker);
            break;
        case Phase::Waiting:
            changed.wait_for(locker, std::chrono::milliseconds(5));
            break;
        case Phase::Starting:
            changed.wait_for(locker, std::chrono::milliseconds(2));
            break;
        case Phase::Playing:
            changed.wait_for(locker, std::chrono::milliseconds(hasRunDry ? 2 : 20));
            break;
        case Phase::Free:
            changed.wait_for(locker, std::chrono::milliseconds(50));
            break;
        }
    }
    locker.unlock();
    ownedOutput.reset();
}

bool AudioRendererHaiku::isSilentByEnvironment()
{
    return isMediaSilenced();
}

AudioRendererHaiku::AudioRendererHaiku(std::shared_ptr<MediaClockHaiku> clock, AudioOutputHaiku::Factory&& factory, EventHandler&& handler, bool isSilent)
    : m_state(std::make_shared<State>(WTF::move(clock), WTF::move(factory), WTF::move(handler), isSilent))
{
    // Not with m_state in it: the state has no reference to itself, and the decoder's thread may call for a moment longer.
    m_decoder.reset(new AudioDecoderHaiku(m_state->ring, [handler = m_state->handler](auto event) {
        handler(event == AudioDecoderHaiku::Event::NeedsInput ? Event::NeedsInput : Event::Failed);
    }));
    m_state->decoder = m_decoder.get();
    auto* argument = new std::shared_ptr<State>(m_state);
    if (!startVideoThread(threadMain, argument)) {
        delete argument;
        m_state->isOutputUsable = false;
        m_state->handler(Event::OutputFailed);
    }
}

AudioRendererHaiku::~AudioRendererHaiku()
{
    {
        std::lock_guard locker { m_state->lock };
        m_state->isEnding = true;
        m_state->decoder = nullptr;
        m_state->isOpen = false;
        m_state->clock->setTrim(1);
        if (m_state->output)
            m_state->output->willBeDestroyed();
    }
    m_state->changed.notify_all();
}

void* AudioRendererHaiku::threadMain(void* argument)
{
    std::unique_ptr<std::shared_ptr<State>> state(static_cast<std::shared_ptr<State>*>(argument));
    (*state)->run();
    return nullptr;
}

void AudioRendererHaiku::setRunning(bool shouldRun)
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->shouldRun == shouldRun)
            return;
        m_state->shouldRun = shouldRun;
        if (!shouldRun) {
            m_state->enter(State::Phase::Held);
            m_state->clock->setRunning(false);
        } else if (m_state->isUsable()) {
            m_state->enter(m_state->clock->runningTime() ? State::Phase::Free : State::Phase::Waiting); // Joins it if it runs.
            if (m_state->phase == State::Phase::Waiting && m_state->isBusy) {
                m_state->promisedStart = m_state->now() + startLimit;
                m_state->clock->startAt(m_state->promisedStart);
            }
        } else
            m_state->clock->setRunning(true);
    }
    m_state->changed.notify_all();
}

void AudioRendererHaiku::setActive(bool isActive)
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->isActive == isActive)
            return;
        m_state->isActive = isActive;
        if (m_state->isUsable())
            m_state->enter(m_state->shouldRun ? State::Phase::Free : State::Phase::Held); // Audio joins the running clock.
        else {
            m_state->enter(State::Phase::Held);
            if (m_state->shouldRun)
                m_state->clock->startAt(m_state->now());
        }
    }
    m_state->changed.notify_all();
}

bool AudioRendererHaiku::isUsable() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->isUsable();
}

bool AudioRendererHaiku::retryOutput()
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->isOutputUsable)
            return false;
        m_state->isOutputUsable = true;
        if (m_state->isUsable())
            m_state->enter(m_state->shouldRun ? State::Phase::Free : State::Phase::Held);
    }
    m_state->changed.notify_all();
    return true;
}

void AudioRendererHaiku::setVolume(float volume)
{
    m_state->volume = std::clamp(std::isfinite(volume) ? volume : 0, 0.f, 1.f);
}

void AudioRendererHaiku::flush(int64_t startTime)
{
    m_decoder->flush(startTime);
    {
        std::lock_guard locker { m_state->lock };
        m_state->startTime = startTime;
    }
    m_state->changed.notify_all();
}

int64_t AudioRendererHaiku::handedOverUntil() const
{
    std::lock_guard locker { m_state->lock };
    // In this order. The real-time thread writes them the other way round, and never an older generation after a newer one.
    const bool isPresent = m_state->handedOverGeneration == m_state->ring->generation();
    return isPresent ? m_state->handedOverUntil.load() : m_state->startTime;
}

AudioRendererHaiku::Statistics AudioRendererHaiku::statistics() const
{
    Statistics statistics;
    statistics.decoder = m_decoder->statistics();
    statistics.framesPlayed = m_state->framesPlayed;
    statistics.framesSkipped = m_state->framesSkipped;
    statistics.framesOfSilence = m_state->framesOfSilence;
    statistics.underruns = m_state->underruns;
    statistics.peak = m_state->peak;
    std::lock_guard locker { m_state->lock };
    statistics.latency = m_state->latency;
    statistics.error = m_state->error;
    statistics.worstError = m_state->worstError;
    return statistics;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
