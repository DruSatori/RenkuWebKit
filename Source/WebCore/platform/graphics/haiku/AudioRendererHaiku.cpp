/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "AudioRendererHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "AudioTempoHaiku.h"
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
    // Media time of a buffer's first frame less the time of the call times the speed, for the last buffers of offsetsEpoch.
    // Calls are at times late but never early, so the largest is the best.
    std::array<std::atomic<int64_t>, offsetCount> offsets;
    std::atomic<uint32_t> offsetsEpoch { 0 };
    std::atomic<int64_t> lastCall { none };
    std::atomic<int64_t> callInterval { 0 }; // How much sound a buffer is.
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
    uint32_t playedGeneration { 0 };
    int playedRate { 0 };
    double playedSpeed { 0 };
    int64_t playedUntil { 0 }; // Media time.
    std::array<float, AudioRingHaiku::channels> lastFrame { }; // The last one handed over.
    std::array<float, AudioRingHaiku::channels> tail { }; // What fades away after a break.
    int tailLength { 0 };
    int tailLeft { 0 };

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
    bool isActive { true }; // The playback rate allows sound.
    double speed { 1 };
    bool preservesPitch { true };
    bool isOutputUsable { true };
    bool isBusy { false }; // The renderer's thread is in a call to the output or the handler, which may take long.
    AudioOutputHaiku* output { nullptr }; // The renderer's thread owns it, and alone may use it, except for willBeDestroyed().
    int64_t promisedStart { 0 }; // While Waiting: when the clock starts if the renderer's thread stays busy until then.
    // At a start the audio is moved if it is off, rather than the clock over some seconds: looked at after the first buffer,
    // and again after 4 and 16, as calls may have come late; the last time only if it is far off. How often still.
    static constexpr int alignments = 3;
    int alignmentsLeft { 0 };
    bool isCorrecting { false }; // synchronize() trims the clock until the error is small.
    int64_t phaseSince { 0 };
    int64_t clockStart { 0 }; // When the clock leaves the time at which it was started last.
    int64_t startTime { 0 }; // Of the last flush.
    uint32_t seenUnderruns { 0 };
    bool hasRunDry { false }; // While playing: a buffer could not be filled.
    bool isRefilling { false }; // While Waiting: after that.
    int64_t latency { 0 };
    int64_t error { 0 };
    int64_t worstError { 0 };

    int64_t now() const { return clock->sourceTime(); }

    void fill(float*, size_t);
    void breakOff();
    void addTail(float*, size_t);
    void run();

    /** @name With the lock @{ */
    bool isUsable() const { return isActive && isOutputUsable; }
    void enter(Phase next)
    {
        phase = next;
        phaseSince = now();
        promisedStart = 0;
        isRefilling = false;
        if (next != Phase::Starting && next != Phase::Playing)
            isOpen = false;
        if (next != Phase::Playing) {
            clock->setTrim(1);
            hasRunDry = false;
        }
        if (decoder)
            decoder->setIsBeingRead(next == Phase::Starting || next == Phase::Playing);
    }
    void open(int64_t firstMove = 0)
    {
        move = firstMove;
        epoch++;
        isOpen = true;
        seenUnderruns = underruns;
    }
    std::optional<int64_t> largestOffset(size_t atLeast) const;
    int64_t framesToJoin(const AudioRingHaiku::Snapshot&) const;
    bool step();
    void synchronize();
    /** @} */
};

/** @brief The sound is about to stop short of what was handed over last. */
void AudioRendererHaiku::State::breakOff()
{
    gain = 0;
    if (!playedRate)
        return;
    tail = lastFrame;
    tailLength = tailLeft = playedRate * rampTime / 1000000;
}

/** @brief Lets the tail fade away over these frames, and notes the last one. */
void AudioRendererHaiku::State::addTail(float* samples, size_t frames)
{
    for (size_t i = 0; i < frames && tailLeft; i++) {
        tailLeft--; // First: the sample itself was heard already.
        for (int channel = 0; channel < AudioRingHaiku::channels; channel++)
            samples[i * AudioRingHaiku::channels + channel] += tail[channel] * tailLeft / tailLength;
    }
    if (frames)
        std::copy_n(samples + (frames - 1) * AudioRingHaiku::channels, AudioRingHaiku::channels, lastFrame.begin());
}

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
    size_t withTail = 0; // Up to there the tail was added.
    if (AudioRingHaiku::Reader reader { *ring }) {
        const bool shouldPlay = isOpen;
        const uint32_t wantedEpoch = epoch;
        const int rate = ring->rate();
        const double speed = reader.speed();
        playedRate = rate;
        callInterval = static_cast<int64_t>(frames) * 1000000 / rate;
        // Flushed and filled again since the last call. It need not be a break: after an append it often goes on exactly there.
        const bool isNew = std::exchange(playedGeneration, reader.generation()) != reader.generation();
        if (isNew && gain && (speed != playedSpeed || std::abs(reader.position() - playedUntil) > 1000000 / rate))
            breakOff();
        playedSpeed = speed;
        if (shouldPlay && wantedEpoch != playedEpoch) {
            playedEpoch = wantedEpoch;
            for (auto& offset : offsets)
                offset = none;
            offsetsEpoch = wantedEpoch;
            nextOffset = 0;
            silenceLeft = 0; // If it was not silent yet, it goes on.
        }
        if (int64_t distance = shouldPlay ? move.load() : 0) {
            if (gain)
                breakOff();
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
            wanted = std::min<size_t>(wanted, gain > step ? std::ceil(gain / step - .1f) - 1 : 0); // Up to the last audible one, whatever the rounding.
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
            if (gain) { // Fade in after the hole.
                addTail(samples, done + got);
                withTail = done + got;
                breakOff();
            }
            if (shouldPlay && !ring->isComplete())
                underruns++;
        } else if (!shouldPlay)
            gain = 0;
        // Also while there is only silence: it says when the next frame comes.
        if (shouldPlay && (got || silenceLeft))
            offsets[nextOffset++ % offsetCount] = position - std::llround(speed * (called + static_cast<int64_t>(done + (got ? 0 : silenceLeft)) * 1000000 / rate));
        if (got) {
            framesPlayed += got;
            // The generation of what was read; a flush may have come since. It is written last: who finds the present one
            // finds a position that belongs to it.
            playedUntil = reader.position();
            handedOverUntil = playedUntil;
            handedOverGeneration = reader.generation();
        }
        done += got;
    } else if (gain)
        breakOff(); // Flushed, and nothing new yet.
    std::fill_n(samples + done * AudioRingHaiku::channels, (frames - done) * AudioRingHaiku::channels, 0.f);
    addTail(samples + withTail * AudioRingHaiku::channels, frames - withTail);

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

/**
 * @brief How many frames to skip, or, if negative, of silence to put in, so that the ring's next frame is heard when the
 * running clock is there. Only as good as the guess when the output will ask next; synchronize() does the rest.
 */
int64_t AudioRendererHaiku::State::framesToJoin(const AudioRingHaiku::Snapshot& content) const
{
    const int64_t time = now();
    const int64_t call = lastCall;
    if (call == none || time - call > 4 * callInterval)
        return 0; // It does not ask at the moment.
    const int64_t heard = std::max(time, call + callInterval) + latency;
    const double ahead = (content.position - clock->time()) / content.speed - (heard - time);
    return std::llround(-ahead * ring->rate() / 1000000);
}

/** @brief Compares the clock with what is heard, and corrects one of them. */
void AudioRendererHaiku::State::synchronize()
{
    const auto content = ring->snapshot();
    if (move || content.isComplete)
        return clock->setTrim(1); // The last buffers say nothing: they were not full.
    const int64_t time = now();
    auto offset = largestOffset(alignmentsLeft == 3 ? 1 : alignmentsLeft == 1 ? offsetCount : 4);
    if (!offset || time < clockStart)
        return; // The clock still stands: nothing to compare.
    // In real time, at any speed: that is what one sees and hears.
    error = std::llround((*offset + content.speed * (time - latency) - clock->time()) / content.speed);
    if (time - phaseSince > 1000000)
        worstError = std::max(worstError, std::abs(error));
    if (std::abs(error) > (!alignmentsLeft ? movedAbove : alignmentsLeft == 1 ? 2 * correctedAbove : correctedAbove)) {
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
    const auto content = ring->snapshot();
    const auto buffered = content.buffered;
    const bool isComplete = content.isComplete;
    const bool hasEnough = isComplete || (buffered && static_cast<int64_t>(buffered) * 1000000 / ring->rate() >= (phase == Phase::Free ? enoughToJoin : enoughToStart));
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
            // What was handed over before is ahead of the clock, by the latency after a pause. If it is by more, as the speed
            // is lower now, the audio has to wait while the clock runs.
            open(-std::max<int64_t>(std::llround(((content.position - clock->time()) / content.speed - latency) * ring->rate() / 1000000), 0));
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
            // The clock's time T, where it stands, is heard when offset + speed * (time - latency) = T.
            enter(Phase::Playing);
            // If that is over, because the last pause was too short for what had been handed over, the audio has to wait.
            clockStart = std::llround((clock->time() - *offset) / content.speed) + latency;
            clock->startAt(clockStart);
            alignmentsLeft = alignments;
            worstError = 0;
            return true;
        }
        if (time - phaseSince > startLimit) {
            enter(Phase::Playing); // The clock is running already.
            alignmentsLeft = alignments;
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
            isRefilling = true;
            clock->setRunning(false);
            return true;
        }
        synchronize();
        return false;
    case Phase::Free:
        if (hasEnough && buffered) {
            enter(Phase::Playing);
            open(framesToJoin(content));
            alignmentsLeft = alignments;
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
            // The audio of a new speed should not be late.
            changed.wait_for(locker, std::chrono::milliseconds(decoder && !decoder->isIdle() ? 3 : 50));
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
        switch (event) {
        case AudioDecoderHaiku::Event::NeedsInput:
            return handler(Event::NeedsInput);
        case AudioDecoderHaiku::Event::KeyWaitChanged:
            return handler(Event::KeyWaitChanged);
        case AudioDecoderHaiku::Event::Failed:
            return handler(Event::Failed);
        }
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

AudioRendererHaiku::RateChange AudioRendererHaiku::setPlaybackRate(double rate, bool preservesPitch)
{
    const bool isActive = rate >= AudioTempoHaiku::minimumSpeed && rate <= AudioTempoHaiku::maximumSpeed; // Not with NaN.
    const int64_t handedOver = handedOverUntil();
    int64_t startTime = 0;
    {
        std::lock_guard locker { m_state->lock };
        if (!isActive) {
            if (std::exchange(m_state->isActive, false)) {
                m_state->enter(State::Phase::Held);
                if (m_state->shouldRun)
                    m_state->clock->startAt(m_state->now());
            }
        } else {
            const bool isSame = rate == m_state->speed && (preservesPitch == m_state->preservesPitch || rate == 1);
            m_state->preservesPitch = preservesPitch;
            if (isSame && m_state->isActive)
                return RateChange::None;
            m_state->speed = rate;
            m_state->isActive = true;

            // Started, but the clock still stands: as before the start.
            const bool isStanding = m_state->phase == State::Phase::Waiting || m_state->phase == State::Phase::Starting;
            if (!m_state->isOutputUsable)
                startTime = m_state->clock->time();
            else if (m_state->shouldRun && !isStanding) {
                // Where the clock will be when it is heard: after some ms for decoding, and the output's latency.
                constexpr int64_t timeToDecode = 30000;
                startTime = m_state->clock->time() + std::llround(rate * (m_state->latency + timeToDecode));
                m_state->enter(State::Phase::Free);
            } else {
                startTime = std::max(m_state->clock->time(), handedOver);
                if (isStanding)
                    m_state->clock->setRunning(false);
                m_state->enter(m_state->shouldRun ? State::Phase::Waiting : State::Phase::Held);
            }
            m_state->startTime = startTime;
        }
    }
    if (isActive)
        m_decoder->flush(startTime, rate, preservesPitch);
    m_state->changed.notify_all();
    return isActive ? RateChange::NeedsAudio : RateChange::Silent;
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

bool AudioRendererHaiku::hasRunDry() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->isRefilling;
}

bool AudioRendererHaiku::isWaitingForAudio() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->phase == State::Phase::Waiting;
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
