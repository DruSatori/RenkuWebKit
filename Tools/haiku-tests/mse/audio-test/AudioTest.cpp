/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Host test of WebCore::AudioRendererHaiku, AudioDecoderHaiku, AudioRingHaiku and MediaClockHaiku with a fake output: no sound.
// See run.sh. AudioTest FIXTURES [TEST]

#include "config.h"
#include "AudioRendererHaiku.h"
#include "AudioTempoHaiku.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/log.h>
}

using WebCore::AudioDecoderHaiku;
using WebCore::AudioOutputHaiku;
using WebCore::AudioRingHaiku;
using WebCore::AudioTempoHaiku;
using WebCore::MediaClockHaiku;
using Renderer = WebCore::AudioRendererHaiku;
using Event = Renderer::Event;

namespace {

std::string fixtures;
int failures = 0;

void check(bool condition, const std::string& what)
{
    printf("  %s: %s\n", condition ? "ok" : "FAIL", what.c_str());
    failures += !condition;
}

void sleepFor(int milliseconds) { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }

template<typename Condition> bool until(Condition condition, int milliseconds = 10000)
{
    for (int64_t end = MediaClockHaiku::systemTime() + milliseconds * 1000ll; MediaClockHaiku::systemTime() < end; sleepFor(1)) {
        if (condition())
            return true;
    }
    return condition();
}

std::string text(double value)
{
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "%.1f", value);
    return buffer;
}

using Parameters = std::shared_ptr<const AVCodecParameters>;

Parameters share(AVCodecParameters* parameters)
{
    return { parameters, [](const AVCodecParameters* p) {
        auto* owned = const_cast<AVCodecParameters*>(p);
        avcodec_parameters_free(&owned);
    } };
}

constexpr double indexScale = 1 << 20;

Parameters pcm(int rate, int channels = 2)
{
    auto* parameters = avcodec_parameters_alloc();
    parameters->codec_type = AVMEDIA_TYPE_AUDIO;
    parameters->codec_id = AV_CODEC_ID_PCM_F32LE;
    parameters->sample_rate = rate;
    parameters->bits_per_coded_sample = 32;
    parameters->format = AV_SAMPLE_FMT_FLT;
    av_channel_layout_default(&parameters->ch_layout, channels);
    return share(parameters);
}

/** @brief Uncompressed stereo whose every frame says which it is: left / right = number / indexScale. */
AudioDecoderHaiku::Packet numbered(const Parameters& parameters, int64_t first, int frames, int64_t time)
{
    std::unique_ptr<AVPacket, AudioDecoderHaiku::PacketDeleter> packet(av_packet_alloc());
    av_new_packet(packet.get(), frames * 8);
    auto* samples = reinterpret_cast<float*>(packet->data);
    for (int i = 0; i < frames; i++) {
        samples[2 * i] = static_cast<float>((first + i) / indexScale);
        samples[2 * i + 1] = 1;
    }
    return { std::move(packet), parameters, time, av_rescale(frames, 1000000, parameters->sample_rate) };
}

/** How late the operating system was at worst with a call of the fake device, in microseconds. */
std::atomic<int64_t> machineWasLate { 0 };

/** @brief A sound card that nobody hears: it asks for buffers in time, by a clock and with faults of its own. */
class FakeOutput final : public AudioOutputHaiku {
public:
    struct Device {
        std::atomic<double> speed { 1 };
        std::atomic<int64_t> latency { 40000 };
        std::atomic<int> jitter { 0 }; /**< Calls come up to this many microseconds late. */
        std::atomic<int> skip { 0 }; /**< Buffers to leave out, without a call. */
        std::atomic<bool> isDead { false };
        std::atomic<bool> isMissing { false };
        std::atomic<bool> doesNotStart { false };
        std::atomic<int> timeToMake { 0 }; /**< Milliseconds. */
        std::atomic<int> timeForLatency { 0 }; /**< For the next call of latency() only. */
        std::atomic<int> inLatency { 0 };
        std::atomic<int> announced { 0 }; /**< Calls of willBeDestroyed(). */
        std::atomic<int> made { 0 };
        std::atomic<int> alive { 0 };
        std::atomic<int> starts { 0 };
        std::atomic<int64_t> longestFill { 0 };

        /** @brief A call: when, and the frames it got. */
        struct Buffer {
            int64_t due; /**< Its first frame is heard this plus latency, also if the call came late: as with a real card. */
            int64_t latency;
            std::vector<float> samples;
        };
        std::mutex lock;
        std::vector<Buffer> buffers;
        bool isRecording { true };
        std::function<void(const Buffer&)> observer;
        std::function<void()> beforeFill;
    };

    static constexpr int bufferFrames = 480;

    static AudioOutputHaiku::Factory factory(std::shared_ptr<Device> device)
    {
        return [device](int rate, Fill&& fill) -> std::unique_ptr<AudioOutputHaiku> {
            sleepFor(device->timeToMake);
            if (device->isMissing)
                return nullptr;
            return std::make_unique<FakeOutput>(device, rate, std::move(fill));
        };
    }

    FakeOutput(std::shared_ptr<Device> device, int rate, Fill&& fill)
        : m_device(std::move(device))
        , m_rate(rate)
        , m_fill(std::move(fill))
    {
        m_device->made++;
        m_device->alive++;
    }

    ~FakeOutput() final
    {
        stop();
        m_device->alive--;
    }

    bool start() final
    {
        if (m_device->doesNotStart)
            return false;
        m_device->starts++;
        m_isRunning = true;
        m_thread = std::thread([this] { run(); });
        return true;
    }

    void stop() final
    {
        m_isRunning = false;
        if (m_thread.joinable())
            m_thread.join();
    }

    int64_t latency() final
    {
        if (int time = m_device->timeForLatency.exchange(0)) {
            m_device->inLatency++;
            sleepFor(time);
        }
        return m_device->latency;
    }

    void willBeDestroyed() final { m_device->announced++; }

private:
    void run()
    {
        std::mt19937 random(7);
        double due = MediaClockHaiku::systemTime();
        while (m_isRunning) {
            due += bufferFrames * 1000000. / m_rate / m_device->speed;
            if (m_device->isDead) {
                sleepFor(1);
                continue;
            }
            if (m_device->skip > 0) {
                m_device->skip--;
                continue;
            }
            int64_t wait = due + (m_device->jitter ? random() % m_device->jitter : 0) - MediaClockHaiku::systemTime();
            if (wait > 0)
                std::this_thread::sleep_for(std::chrono::microseconds(wait));
            const int64_t called = MediaClockHaiku::systemTime();
            machineWasLate = std::max<int64_t>(machineWasLate, called - due - (m_device->jitter ? m_device->jitter.load() : 0));
            Device::Buffer buffer { static_cast<int64_t>(due), m_device->latency, std::vector<float>(bufferFrames * 2, 99) };
            {
                std::lock_guard locker { m_device->lock };
                if (m_device->beforeFill)
                    m_device->beforeFill();
            }
            m_fill(buffer.samples.data(), bufferFrames);
            m_device->longestFill = std::max<int64_t>(m_device->longestFill, MediaClockHaiku::systemTime() - called);
            std::lock_guard locker { m_device->lock };
            if (m_device->observer)
                m_device->observer(buffer);
            if (m_device->isRecording)
                m_device->buffers.push_back(std::move(buffer));
        }
    }

    const std::shared_ptr<Device> m_device;
    const int m_rate;
    const Fill m_fill;
    std::atomic<bool> m_isRunning { false };
    std::thread m_thread;
};

using Device = FakeOutput::Device;

/** @brief A renderer with a fake device, numbered audio, and a watch on the clock. */
class Fixture {
public:
    explicit Fixture(bool isSilent = false, std::shared_ptr<Device> givenDevice = std::make_shared<Device>())
        : device(std::move(givenDevice))
        , clock(std::make_shared<MediaClockHaiku>())
        , m_events(std::make_shared<Events>())
    {
        // How far each frame is from the clock when it is heard.
        std::unique_lock locker { device->lock };
        device->observer = [this](const Device::Buffer& buffer) {
            auto index = firstIndex(buffer);
            auto time = clock->runningTime();
            if (!index || !time)
                return;
            // Between the first buffer and the moment it is heard the clock runs, but still stands.
            std::this_thread::sleep_for(std::chrono::microseconds(20));
            if (clock->time() == *time)
                return;
            time = clock->time();
            // In real time.
            const double heard = (base + index->second * 1000000. / rate) / speed - index->first * 1000000. / rate;
            errors.push_back(heard - (*time / speed + (buffer.due + buffer.latency - MediaClockHaiku::systemTime())));
        };
        locker.unlock();
        renderer = std::make_unique<Renderer>(clock, FakeOutput::factory(device), [events = m_events](Event event) {
            std::lock_guard locker { events->lock };
            events->counts[event]++;
        }, isSilent);
        m_watch = std::thread([this] {
            int64_t last = clock->time();
            while (!m_isEnding) {
                int64_t time = clock->time();
                if (time < last && !mayJump)
                    backwards++;
                last = time;
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        });
    }

    ~Fixture()
    {
        m_isEnding = true;
        m_watch.join();
        std::lock_guard locker { device->lock };
        device->observer = nullptr;
    }

    int count(Event event)
    {
        std::lock_guard locker { m_events->lock };
        return m_events->counts[event];
    }

    static double indexAt(const Device::Buffer& buffer, int i) { return buffer.samples[2 * i] / buffer.samples[2 * i + 1] * indexScale; }

    /** @brief Position in the buffer and number of its first frame that is neither silence nor the last sample fading away. */
    static std::optional<std::pair<int, double>> firstIndex(const Device::Buffer& buffer)
    {
        for (int i = 0; i + 1 < FakeOutput::bufferFrames; i++) {
            if (buffer.samples[2 * i + 1] > .01 && buffer.samples[2 * i + 3] > .01 && indexAt(buffer, i + 1) - indexAt(buffer, i) > .25)
                return { { i, indexAt(buffer, i) } };
        }
        return std::nullopt;
    }

    /** @brief The largest step of the constant channel from one sample to the next, since forget(). A fade takes 480 frames. */
    double largestStep()
    {
        std::lock_guard locker { device->lock };
        double largest = 0;
        std::optional<float> last;
        for (auto& buffer : device->buffers) {
            for (int i = 0; i < FakeOutput::bufferFrames; i++) {
                const float value = buffer.samples[2 * i + 1];
                largest = std::max<double>(largest, std::abs(value - last.value_or(value)));
                last = value;
            }
        }
        return largest;
    }
    bool isSmooth() { return largestStep() < .01; }

    /** @brief Changes the rate as the player and the SourceBuffer do. */
    Renderer::RateChange changeRate(double rate, bool preservesPitch, int64_t last = 100 * Fixture::rate)
    {
        stopFeeding();
        speed = rate;
        clock->setRate(rate);
        auto change = renderer->setPlaybackRate(rate, preservesPitch);
        if (change == Renderer::RateChange::NeedsAudio)
            feed(std::max<int64_t>((clock->time() - base) * Fixture::rate / 1000000, 0) / 1024 * 1024, last);
        return change;
    }

    /** @brief The numbers of all frames that were handed over, in order. -1: it cannot be told. */
    std::vector<int64_t> played()
    {
        std::lock_guard locker { device->lock };
        std::vector<double> indexes;
        std::vector<double> levels;
        double last = -1, lastLoudness = 0;
        for (auto& buffer : device->buffers) {
            for (int i = 0; i < FakeOutput::bufferFrames; i++) {
                const double loudness = std::exchange(lastLoudness, buffer.samples[2 * i + 1]);
                if (!lastLoudness)
                    continue;
                const double index = indexAt(buffer, i);
                // The last sample fading away, alone. Together with what follows it gets less quiet, or not at all.
                if (last > 0 && std::abs(index - last) < .25 && lastLoudness < loudness - .00001)
                    continue;
                last = index;
                indexes.push_back(index);
                levels.push_back(lastLoudness);
            }
        }
        // Mixed with that it does not say which it is. At normal speed only those at full level count, and only if the one
        // before or after is its neighbour; the others still count as one frame each, so those after them show if one is missing.
        std::vector<int64_t> result;
        auto follow = [&](size_t i) { return i < indexes.size() && i && std::abs(indexes[i] - indexes[i - 1] - 1) < .02; };
        for (size_t i = 0; i < indexes.size(); i++) {
            const bool isClear = speed == 1 ? std::abs(levels[i] - 1) < .0005 && (follow(i) || follow(i + 1)) : levels[i] >= .002;
            result.push_back(isClear ? std::llround(indexes[i]) : -1);
        }
        return result;
    }

    void forget()
    {
        std::lock_guard locker { device->lock };
        device->buffers.clear();
        errors.clear();
    }

    /** @brief The largest of the errors since forget(), without the worst hundredth. */
    double error()
    {
        std::lock_guard locker { device->lock };
        std::vector<double> sorted;
        for (double error : errors)
            sorted.push_back(std::abs(error));
        std::sort(sorted.begin(), sorted.end());
        return sorted.empty() ? 1e9 : sorted[sorted.size() * 99 / 100] / 1000;
    }

    /** @brief Feeds numbered packets from @a first to @a last as WebCore does, on a thread, until stopFeeding(). */
    void feed(int64_t first, int64_t last, bool finish = true, int packetFrames = 1024)
    {
        stopFeeding();
        m_isFeeding = true;
        m_feeder = std::thread([=, this] {
            for (int64_t at = first; m_isFeeding && at < last; at += packetFrames) {
                while (m_isFeeding && !renderer->decoder().accepts())
                    sleepFor(1);
                if (m_isFeeding)
                    renderer->decoder().enqueue(numbered(parameters, at, static_cast<int>(std::min<int64_t>(packetFrames, last - at)), time(at)));
            }
            if (finish && m_isFeeding)
                renderer->decoder().finish();
        });
    }

    void stopFeeding()
    {
        m_isFeeding = false;
        if (m_feeder.joinable())
            m_feeder.join();
    }

    void seek(int64_t frame)
    {
        stopFeeding();
        mayJump = true;
        renderer->setRunning(false);
        renderer->flush(time(frame));
        clock->setTime(time(frame));
        sleepFor(1);
        mayJump = false;
    }

    int64_t time(int64_t frame) const { return base + av_rescale(frame, 1000000, rate); }

    static constexpr int rate = 48000;
    const Parameters parameters { pcm(rate) };
    const std::shared_ptr<Device> device;
    const std::shared_ptr<MediaClockHaiku> clock;
    std::unique_ptr<Renderer> renderer;
    int64_t base { 0 };
    std::vector<double> errors;
    std::atomic<double> speed { 1 };
    std::atomic<bool> mayJump { false };
    std::atomic<int> backwards { 0 };

private:
    struct Events {
        std::mutex lock;
        std::map<Event, int> counts;
    };
    const std::shared_ptr<Events> m_events;
    std::atomic<bool> m_isEnding { false };
    std::atomic<bool> m_isFeeding { false };
    std::thread m_feeder;
    std::thread m_watch;

public:
    /** @brief Before the members go away. */
    void end()
    {
        stopFeeding();
        renderer = nullptr;
    }
};

/** @brief Whether the frames are first, first + 1, ... (fades aside). @return the first that is wrong, or -1. */
int64_t firstWrong(const std::vector<int64_t>& played, int64_t first)
{
    for (size_t i = 0; i < played.size(); i++) {
        if (played[i] != -1 && played[i] != first + static_cast<int64_t>(i))
            return i;
    }
    return -1;
}

std::string describe(const std::vector<int64_t>& played, int64_t first)
{
    int64_t wrong = firstWrong(played, first);
    return std::to_string(played.size()) + " frames" + (wrong < 0 ? "" : ", number " + std::to_string(wrong) + " is " + std::to_string(played[wrong]) + " instead of " + std::to_string(first + wrong));
}

void testClock()
{
    int64_t source = 1000;
    MediaClockHaiku clock([&] { return source; });
    clock.setTime(5000);
    clock.startAt(1500);
    check(clock.time() == 5000 && clock.runningTime(), "started for later: stands still, but runs");
    source = 1499;
    clock.setRate(2);
    check(clock.time() == 5000, "a new rate does not start it early");
    source = 1700;
    check(clock.time() == 5400, "from then on it goes");
    clock.setRate(1);
    clock.setTrim(1.01);
    source = 11700;
    check(clock.time() == 5400 + 10100, "trimmed by 1 %");
    clock.startAt(11600);
    check(clock.time() == 15500, "starting it again does not move it");
    clock.setRunning(false);
    source = 20000;
    check(clock.time() == 15500 && !clock.runningTime(), "held");
}

void testRing()
{
    AudioRingHaiku ring;
    std::atomic<bool> isEnding { false };
    std::atomic<int> wrong { 0 };
    std::atomic<int> busy { 0 };
    std::atomic<uint64_t> total { 0 };
    std::thread reader([&] {
        std::vector<float> buffer(512 * 2);
        while (!isEnding) {
            AudioRingHaiku::Reader access { ring };
            if (!access) {
                busy++;
                continue;
            }
            int64_t position = access.position();
            size_t got = access.read(buffer.data(), 512);
            // Start times are whole seconds and say what the samples are.
            for (size_t i = 0; i < got; i++)
                wrong += buffer[2 * i] != static_cast<float>(position / 1000000) || buffer[2 * i + 1] != static_cast<float>(position % 1000000 * 8 / 1000 + i);
            total += got;
        }
    });
    std::thread flusher([&] {
        while (!isEnding) {
            sleepFor(2);
            ring.invalidate();
        }
    });
    std::mt19937 random(1);
    std::vector<float> samples(700 * 2);
    for (int start = 1; start < 2000; start++) {
        uint32_t generation = ring.generation();
        const int rate = 8000;
        ring.restart(start * 1000000ll, start % 7 ? rate : rate * 2, generation);
        if (!(start % 7))
            ring.restart(start * 1000000ll, rate, generation);
        for (int64_t at = 0; at < 7000 && ring.generation() == generation;) {
            size_t frames = std::min<size_t>(1 + random() % 700, 7000 - at);
            for (size_t i = 0; i < frames; i++) {
                samples[2 * i] = start;
                samples[2 * i + 1] = at + i;
            }
            at += ring.write(samples.data(), frames);
        }
    }
    isEnding = true;
    reader.join();
    flusher.join();
    check(!wrong && total > 1000000, "written, read, invalidated and started anew at once: " + std::to_string(total) + " frames read, " + std::to_string(wrong) + " wrong");
}

/** @brief One thread plays all the others, at the worst moments. */
void testInterleavings()
{
    {
        // While an observer is between the two positions, the other side goes on.
        AudioRingHaiku ring;
        const std::vector<float> samples(48000 * 2);
        std::vector<float> buffer(48000 * 2);
        ring.restart(0, 48000, ring.generation());
        ring.write(samples.data(), 1000);
        auto read = [&](size_t frames) {
            AudioRingHaiku::Reader reader { ring };
            return reader ? reader.read(buffer.data(), frames) : 0;
        };
        auto during = [&](std::function<void()> action) {
            TestPoint::at("snapshot", std::move(action));
            return ring.snapshot();
        };
        auto seen = during([&] { ring.write(samples.data(), 500); read(1200); });
        check(seen.buffered <= 24000 && seen.buffered >= 300, "written and read meanwhile: " + std::to_string(seen.buffered) + " buffered");
        seen = during([&] { read(300); });
        check(seen.buffered <= 300, "read to the end meanwhile: " + std::to_string(seen.buffered));
        seen = during([&] {
            for (int i = 0; i < 10; i++) {
                ring.write(samples.data(), 24000);
                read(24000);
            }
        });
        check(seen.buffered <= 24000, "ten times the capacity went through meanwhile: " + std::to_string(seen.buffered));
        ring.write(samples.data(), 5000);
        read(3000);
        ring.setComplete(true);
        seen = during([&] { ring.restart(7, 48000, ring.generation()); });
        check(!seen.buffered && !seen.isComplete, "started anew meanwhile, for the same generation: nothing");
        ring.write(samples.data(), 100);
        ring.setComplete(true);
        seen = during([&] { ring.invalidate(); });
        check(!seen.buffered && !seen.isComplete, "invalidated meanwhile: nothing");
        seen = during([&] { });
        check(!seen.buffered && !seen.isComplete && !ring.buffered() && !ring.isComplete(), "invalid: nothing");
        seen = { };
        ring.restart(0, 48000, ring.generation());
        ring.write(samples.data(), 100);
        check(ring.buffered() == 100 && !ring.isComplete(), "and valid again: 100");
    }
    {
        // The output's calls by hand.
        auto clock = std::make_shared<MediaClockHaiku>();
        AudioOutputHaiku::Fill fill;
        std::atomic<bool> isMade { false };
        struct Manual final : AudioOutputHaiku {
            bool start() final { return true; }
            void stop() final { }
            int64_t latency() final { return 40000; }
        };
        Renderer renderer(clock, [&](int, AudioOutputHaiku::Fill&& given) {
            fill = std::move(given);
            isMade = true;
            return std::make_unique<Manual>();
        }, [](auto) { }, false);
        auto parameters = pcm(48000);
        for (int i = 0; i < 40; i++)
            renderer.decoder().enqueue(numbered(parameters, i * 480, 480, i * 10000));
        renderer.setRunning(true);
        until([&] { return isMade.load(); });
        std::vector<float> buffer(480 * 2);
        fill(buffer.data(), 480);
        check(renderer.handedOverUntil() == 10000, "handed over: 10 ms");
        // A seek comes when the buffer has been read, but its end is not noted yet.
        TestPoint::at("read", [&] { renderer.flush(5000000); });
        fill(buffer.data(), 480);
        check(renderer.handedOverUntil() == 5000000, "a flush in the middle of a call: from " + std::to_string(renderer.handedOverUntil()) + " us on, expected 5000000");
        // The new content, from its beginning.
        renderer.decoder().enqueue(numbered(parameters, 0, 4800, 5000000));
        until([&] { fill(buffer.data(), 480); return renderer.handedOverUntil() > 5000000; }, 3000);
        check(renderer.handedOverUntil() == 5010000, "then on from there: " + std::to_string(renderer.handedOverUntil()));
    }
    {
        // A correction must not be ordered again while it is being carried out: by a renderer that runs meanwhile.
        Fixture f;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 1000000; });
        std::atomic<int> moves { 0 };
        std::unique_lock locker { f.device->lock };
        f.device->beforeFill = [&] {
            TestPoint::at("moved", [&] {
                moves++;
                sleepFor(45); // The renderer looks every 20 ms.
            });
        };
        locker.unlock();
        auto before = f.renderer->statistics();
        f.device->latency = 300000;
        sleepFor(1500);
        auto after = f.renderer->statistics();
        // 260 ms more latency: that much is skipped, once; the calls that were 45 ms late may take a little more.
        const double skipped = (after.framesSkipped - before.framesSkipped) / 48.;
        locker.lock();
        f.device->beforeFill = nullptr;
        locker.unlock();
        f.forget();
        sleepFor(500);
        check(moves >= 1 && skipped > 200 && skipped < 320 && f.error() < 20, "a slow correction is carried out once: " + text(skipped) + " ms skipped, then " + text(f.error()) + " ms");
        f.end();
    }
}

void testPlaying()
{
    Fixture f;
    constexpr int64_t length = 3 * Fixture::rate;
    f.feed(0, length);
    f.renderer->setRunning(true);
    check(until([&] { return f.clock->time() > 0; }, 2000), "the clock starts");
    check(until([&] { return f.clock->time() > f.time(length) + 200000; }, 8000), "and goes on after the end of the audio");
    auto played = f.played();
    check(static_cast<int64_t>(played.size()) >= length - 1 && firstWrong(played, 0) < 0, "every frame once, in order: " + describe(played, 0));
    check(f.error() < 10, "heard within " + text(f.error()) + " ms of the clock");
    check(!f.backwards, "the clock never went back");
    auto statistics = f.renderer->statistics();
    check(!statistics.underruns && !statistics.framesSkipped && !statistics.framesOfSilence, "nothing skipped or put in, " + std::to_string(statistics.underruns) + " underruns");
    printf("  fill() took at most %lld us\n", static_cast<long long>(f.device->longestFill));
    f.end();
}

void testPause()
{
    Fixture f;
    constexpr int64_t length = 60 * Fixture::rate;
    f.feed(0, length);
    std::mt19937 random(3);
    bool held = true;
    for (int i = 0; i < 25; i++) {
        f.renderer->setRunning(true);
        sleepFor(30 + random() % 250);
        f.renderer->setRunning(false);
        int64_t time = f.clock->time();
        sleepFor(1 + random() % 60);
        held = held && f.clock->time() == time;
    }
    f.forget();
    f.renderer->setRunning(true);
    sleepFor(1500);
    double error = f.error();
    f.renderer->setRunning(false);
    sleepFor(50);
    f.stopFeeding();
    check(held, "25 pauses: the clock is held at once");
    check(error < 20, "still together after them: " + text(error) + " ms");
    check(!f.backwards, "the clock never went back");
    f.end();

    Fixture g;
    g.feed(0, length);
    for (int i = 0; i < 25; i++) {
        g.renderer->setRunning(true);
        sleepFor(30 + random() % 250);
        g.renderer->setRunning(false);
        sleepFor(1 + random() % 60);
    }
    sleepFor(30);
    auto played = g.played();
    check(played.size() > 10000 && firstWrong(played, 0) < 0, "no frame lost or doubled by 25 pauses: " + describe(played, 0));
    g.end();
}

void testSeek()
{
    Fixture f;
    constexpr int64_t length = 100 * Fixture::rate;
    std::mt19937 random(4);
    int right = 0;
    std::string wrong;
    for (int i = 0; i < 30; i++) {
        const int64_t target = random() % (length / 480) * 480 % (length - 480000);
        f.seek(target);
        sleepFor(25); // The fake device's last buffer from before.
        f.forget();
        // From a packet that begins before the target.
        f.feed(target / 1024 * 1024, length);
        f.renderer->setRunning(true);
        sleepFor(i % 3 ? 5 + random() % 100 : 600);
        auto played = f.played();
        bool isRight = firstWrong(played, target) < 0 && (i % 3 || played.size() > 5000);
        right += isRight;
        if (!isRight && wrong.empty())
            wrong = " to " + std::to_string(target) + ": " + describe(played, target);
    }
    check(right == 30, std::to_string(right) + " of 30 seeks begin exactly at their target and go on from there" + wrong);
    f.end();

    // Frames replaced while playing (an overlapping append): enqueued again from an earlier packet on.
    Fixture g;
    g.feed(0, length);
    g.renderer->setRunning(true);
    for (int i = 0; i < 8; i++) {
        sleepFor(400);
        g.stopFeeding();
        int64_t until = g.renderer->handedOverUntil();
        g.renderer->flush(until);
        g.feed(std::max<int64_t>(until * Fixture::rate / 1000000 / 1024 - 3, 0) * 1024, length);
    }
    sleepFor(400);
    auto played = g.played();
    // Between reading handedOverUntil() and the flush the device may take a buffer: at most that much is heard twice.
    int64_t doubled = 0;
    size_t jumps = 0;
    for (size_t i = 0, before = 0; i < played.size(); i++) {
        // In a mixture some follow on each other by chance.
        if (played[i] < 0 || i + 1 == played.size() || played[i + 1] != played[i] + 1)
            continue;
        if (int64_t step = played[i] - played[before] - static_cast<int64_t>(i - before); step && played[before] >= 0) {
            jumps++;
            doubled = std::max(doubled, std::abs(step));
        }
        before = i;
    }
    check(jumps <= 8 && doubled <= FakeOutput::bufferFrames, "8 flushes while playing: at worst " + std::to_string(doubled) + " frames off, " + std::to_string(jumps) + " times");
    check(!g.backwards && g.error() < 60, "the clock never went back; heard within " + text(g.error()) + " ms");
    g.end();
}

void testJoins()
{
    constexpr int rate = Fixture::rate;
    {
        // Containers round times: WebM to milliseconds.
        Fixture f;
        for (int64_t at = 0; at < 2 * rate; at += 960 + at % 7)
            f.renderer->decoder().enqueue(numbered(f.parameters, at, 960 + at % 7, (at * 1000 / rate) * 1000));
        f.renderer->decoder().finish();
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 2200000; });
        auto played = f.played();
        check(firstWrong(played, 0) < 0 && played.size() > 90000, "times rounded to milliseconds: " + describe(played, 0));
        f.end();
    }
    {
        // Audio from 0.5 s on, then a hole of 0.25 s, then segments that overlap by 100 ms.
        Fixture f;
        auto put = [&](double from, double to) {
            for (int64_t at = from * rate; at < to * rate; at += 480)
                f.renderer->decoder().enqueue(numbered(f.parameters, at, 480, f.time(at)));
        };
        f.renderer->setRunning(true);
        put(.5, 1);
        put(1.25, 1.6);
        put(1.5, 2);
        f.renderer->decoder().finish();
        until([&] { return f.clock->time() > 2200000; });
        auto played = f.played();
        std::vector<int64_t> expected;
        for (int64_t i = .5 * rate; i < 1 * rate; i++)
            expected.push_back(i);
        for (int64_t i = 1.25 * rate; i < 2 * rate; i++)
            expected.push_back(i);
        // The gain does not change over a gap in the stream, so there is no fade, and all numbers can be read.
        played.erase(std::remove(played.begin(), played.end(), -1), played.end());
        size_t same = 0;
        while (same < std::min(played.size(), expected.size()) && played[same] == expected[same])
            same++;
        check(played == expected, "late start, hole and overlap: " + std::to_string(played.size()) + " frames, " + std::to_string(same) + " as expected of " + std::to_string(expected.size()));
        check(f.error() < 20, "in time: " + text(f.error()) + " ms");
        auto statistics = f.renderer->statistics().decoder;
        check(statistics.silence == .75 * rate && statistics.cut == .1 * rate, "silence " + std::to_string(statistics.silence) + ", cut " + std::to_string(statistics.cut));
        f.end();
    }
}

void testSync()
{
    struct Case {
        const char* name;
        double speed;
        int jitter;
        double allowed;
    };
    for (auto& one : { Case { "a device 0.3 % too fast", 1.003, 0, 20 }, { "0.3 % too slow", .997, 0, 20 }, { "calls up to 8 ms late", 1, 8000, 25 }, { "3 % too fast, more than the clock follows", 1.03, 0, 130 }, { "3 % too slow", .97, 0, 130 } }) {
        Fixture f;
        f.device->speed = one.speed;
        f.device->jitter = one.jitter;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 500000; });
        f.forget();
        int64_t start = MediaClockHaiku::systemTime(), from = f.clock->time();
        sleepFor(6000);
        double pace = static_cast<double>(f.clock->time() - from) / (MediaClockHaiku::systemTime() - start);
        check(f.error() < one.allowed && !f.backwards && std::abs(pace - 1) < .0105, std::string(one.name) + ": within " + text(f.error()) + " ms, clock at " + text(pace * 1000) + " per mille, " + std::to_string(f.renderer->statistics().framesSkipped) + " skipped, "
            + std::to_string(f.renderer->statistics().framesOfSilence) + " of silence");
        f.end();
    }
    {
        Fixture f;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        auto settled = [&](const char* what, int milliseconds) {
            sleepFor(milliseconds);
            f.forget();
            sleepFor(500);
            check(f.error() < 20 && !f.backwards && f.clock->runningTime(), std::string(what) + ": " + text(f.error()) + " ms");
        };
        settled("at first", 1000);
        f.device->latency = 300000;
        settled("latency from 40 to 300 ms", 1500);
        f.device->latency = 20000;
        settled("and to 20 ms", 1500);
        f.device->skip = 30;
        settled("30 buffers left out", 2000);
        f.device->latency = 60000;
        settled("latency 40 ms more, by the clock alone", 6000);
        f.end();
    }
}

void testOutputs()
{
    /** How fast the clock went over some time, in per mille. */
    auto pace = [](Fixture& f, int milliseconds) {
        int64_t start = MediaClockHaiku::systemTime(), from = f.clock->time();
        sleepFor(milliseconds);
        return 1000. * (f.clock->time() - from) / (MediaClockHaiku::systemTime() - start);
    };
    {
        Fixture f;
        f.device->isMissing = true;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        check(until([&] { return f.count(Event::OutputFailed); }, 2000) && !f.renderer->isUsable(), "no output: reported");
        double speed = pace(f, 500);
        check(std::abs(speed - 1000) < 5, "the clock runs without: " + text(speed) + " per mille");
        f.renderer->setRunning(false);
        int64_t time = f.clock->time();
        sleepFor(50);
        check(f.clock->time() == time, "and can be held");
        f.renderer->setRunning(true);
        // Now there is one: audio joins where the clock is.
        f.device->isMissing = false;
        check(f.renderer->retryOutput() && f.renderer->isUsable(), "tried again");
        f.stopFeeding();
        int64_t from = f.clock->time();
        f.renderer->flush(from);
        f.feed(from * Fixture::rate / 1000000 / 1024 * 1024, 100 * Fixture::rate);
        check(until([&] { return f.renderer->statistics().framesPlayed > 10000; }, 3000), "audio joins");
        sleepFor(1000);
        f.forget();
        sleepFor(500);
        check(f.error() < 20 && !f.backwards && f.count(Event::OutputFailed) == 1, "where the clock is: " + text(f.error()) + " ms");
        f.end();
    }
    {
        Fixture f;
        f.device->timeToMake = 2500;
        f.feed(0, 100 * Fixture::rate);
        int64_t start = MediaClockHaiku::systemTime();
        f.renderer->setRunning(true);
        int64_t call = MediaClockHaiku::systemTime() - start;
        until([&] { return f.clock->time() > 0; });
        int64_t waited = MediaClockHaiku::systemTime() - start;
        check(call < 20000 && waited > 400000 && waited < 900000, "an output that takes 2.5 s: the clock starts after " + std::to_string(waited / 1000) + " ms");
        check(std::abs(pace(f, 500) - 1000) < 5, "and runs");
        until([&] { return f.renderer->statistics().framesPlayed > 10000; });
        sleepFor(1500);
        f.forget();
        sleepFor(500);
        check(f.error() < 20 && !f.backwards && !f.count(Event::OutputFailed), "the audio joins late: " + text(f.error()) + " ms");
        f.end();
    }
    {
        // The output hangs in a call when playback is to go on after a pause.
        Fixture f;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 500000; });
        f.renderer->setRunning(false);
        f.device->timeForLatency = 3000;
        check(until([&] { return f.device->inLatency.load(); }, 2000), "an output that hangs for 3 s");
        int64_t held = f.clock->time(), start = MediaClockHaiku::systemTime();
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > held; }, 5000);
        int64_t waited = (MediaClockHaiku::systemTime() - start) / 1000;
        check(waited > 400 && waited < 700 && std::abs(pace(f, 500) - 1000) < 5, "the clock goes on after " + std::to_string(waited) + " ms");
        sleepFor(4000);
        f.forget();
        sleepFor(500);
        check(f.error() < 20 && !f.backwards && !f.count(Event::OutputFailed), "the audio joins it: " + text(f.error()) + " ms");
        // A latency that is not known for a moment.
        auto before = f.renderer->statistics();
        f.device->latency = 0;
        sleepFor(1200);
        auto after = f.renderer->statistics();
        f.device->latency = 40000;
        check(after.framesSkipped == before.framesSkipped && after.framesOfSilence == before.framesOfSilence && after.latency == 40000, "latency 0: the last one counts");
        // The end while it hangs: known at once, not only when it is over.
        f.device->timeForLatency = 1500;
        until([&] { return f.device->inLatency == 2; }, 2000);
        start = MediaClockHaiku::systemTime();
        f.end();
        check(f.device->announced == 1 && f.device->alive && MediaClockHaiku::systemTime() - start < 20000, "destroyed while it hangs: announced at once, without waiting");
        check(until([&] { return !f.device->alive; }, 4000), "and gone afterwards");
    }
    {
        Fixture f;
        f.device->doesNotStart = true;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        check(until([&] { return f.count(Event::OutputFailed); }, 2000) && std::abs(pace(f, 300) - 1000) < 5, "an output that does not start");
        f.end();
    }
    {
        Fixture f;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 500000; });
        f.device->isDead = true;
        double speed = pace(f, 2000);
        check(std::abs(speed - 1000) < 11 && !f.backwards, "an output that dies while playing: the clock goes on, " + text(speed) + " per mille");
        check(f.count(Event::OutputFailed) == 1 && !f.device->alive, "reported once, and destroyed");
        f.end();
    }
    {
        Fixture f;
        f.device->isDead = true;
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        check(until([&] { return f.count(Event::OutputFailed); }, 4000) && f.clock->time() > 0, "an output that never asks for audio (a mixer without a card)");
        f.end();
    }
}

void testRunningOut()
{
    constexpr int rate = Fixture::rate;
    {
        Fixture f;
        f.renderer->setRunning(true);
        sleepFor(100);
        const bool saysSoAtStart = f.renderer->hasRunDry();
        f.feed(0, rate, false); // One second, and more to come.
        until([&] { return f.clock->time() > 900000; });
        const bool saysSoWhilePlaying = f.renderer->hasRunDry();
        sleepFor(250);
        int64_t held = f.clock->time();
        sleepFor(100);
        check(f.clock->time() == held && held >= 1000000 && held < 1012000, "decoding falls behind: all is heard, then the clock is held, at " + std::to_string(held / 1000) + " ms");
        check(!saysSoAtStart && !saysSoWhilePlaying && f.renderer->hasRunDry(), "it says that it has run dry, and did not before the first sound or while playing");
        f.feed(rate, 3 * rate);
        check(until([&] { return f.clock->time() > held + 500000; }, 2000) && !f.renderer->hasRunDry(), "and goes on with more");
        until([&] { return f.clock->time() > 3200000; });
        auto played = f.played();
        check(firstWrong(played, 0) < 0 && static_cast<int>(played.size()) >= 3 * rate - 1, "nothing lost: " + describe(played, 0));
        check(!f.backwards, "the clock never went back");
        f.end();
    }
    {
        // Short holes, again and again: the clock waits for each, and nothing is lost.
        Fixture f;
        f.renderer->setRunning(true);
        for (int i = 0; i < 12; i++) {
            const int64_t from = i * rate / 4;
            for (int64_t at = from; at < from + rate / 4; at += 480)
                f.renderer->decoder().enqueue(numbered(f.parameters, at, 480, f.time(at)));
            sleepFor(290);
        }
        f.renderer->decoder().finish();
        until([&] { return f.clock->time() > 3200000; }, 5000);
        auto played = f.played();
        check(firstWrong(played, 0) < 0 && static_cast<int>(played.size()) >= 3 * rate - 1 && !f.backwards, "12 holes: nothing lost: " + describe(played, 0));
        f.end();
    }
    {
        // A renderer for a clock that runs already.
        Fixture f;
        f.clock->setTime(2000000);
        f.clock->setRunning(true);
        f.renderer->flush(2000000);
        f.feed(2 * rate, 100 * rate);
        f.renderer->setRunning(true);
        sleepFor(1500);
        f.forget();
        sleepFor(300);
        check(f.error() < 20 && !f.backwards && f.clock->time() > 3700000, "audio for a clock that runs already: " + text(f.error()) + " ms");
        f.end();
    }
    {
        Fixture f;
        f.feed(0, rate, false);
        f.renderer->setRunning(true);
        check(until([&] { return f.clock->time() > 1500000; }, 4000), "a track that ends without saying so: the clock goes on after a while");
        f.end();
    }
    {
        Fixture f;
        f.renderer->setRunning(true);
        int64_t start = MediaClockHaiku::systemTime();
        check(until([&] { return f.clock->time() > 0; }, 2000) && MediaClockHaiku::systemTime() - start > 400000, "a track without anything: as well");
        f.end();
    }
    {
        Fixture f;
        f.renderer->decoder().finish();
        int64_t start = MediaClockHaiku::systemTime();
        f.renderer->setRunning(true);
        check(until([&] { return f.clock->time() > 0; }, 2000) && MediaClockHaiku::systemTime() - start < 300000, "a track that is over (a seek behind its end): at once");
        f.end();
    }
    {
        // As for playback at another rate, and back.
        Fixture f;
        f.feed(0, 100 * rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 500000; });
        check(f.changeRate(8, true) == Renderer::RateChange::Silent && !f.renderer->isUsable(), "at 8 times the speed: silent");
        sleepFor(100);
        f.forget();
        int64_t from = f.clock->time();
        sleepFor(500);
        check(f.clock->time() - from > 3800000 && f.played().empty(), "nothing is heard, the clock at " + std::to_string((f.clock->time() - from) / 500) + " per mille");
        f.changeRate(1, true);
        until([&] { return f.renderer->statistics().framesPlayed > 40000; });
        sleepFor(1000);
        f.forget();
        sleepFor(500);
        check(f.error() < 20 && !f.backwards, "back at normal speed: " + text(f.error()) + " ms");
        f.end();
    }
}

void testVolumeAndSilence()
{
    Fixture f;
    f.feed(0, 100 * Fixture::rate);
    f.renderer->setVolume(.25);
    f.renderer->setRunning(true);
    until([&] { return f.clock->time() > 300000; });
    auto last = [](Fixture& f) {
        std::lock_guard locker { f.device->lock };
        return f.device->buffers.back().samples[1];
    };
    check(last(f) == .25f, "volume 0.25");
    f.renderer->setVolume(0);
    sleepFor(100);
    int64_t time = f.clock->time();
    sleepFor(200);
    check(!last(f) && f.clock->time() > time + 150000, "volume 0: silent, and goes on");
    f.forget();
    f.renderer->setVolume(NAN);
    f.renderer->setVolume(7);
    sleepFor(100);
    float steepest = 0, before = 0;
    {
        std::lock_guard locker { f.device->lock };
        for (auto& buffer : f.device->buffers) {
            for (int i = 0; i < FakeOutput::bufferFrames; i++) {
                steepest = std::max(steepest, std::abs(buffer.samples[2 * i + 1] - before));
                before = buffer.samples[2 * i + 1];
            }
        }
    }
    check(before == 1 && steepest < .003, "up to 1 without a jump: at most " + std::to_string(steepest) + " a frame");
    f.end();

    Fixture g(true);
    g.feed(0, 2 * Fixture::rate);
    g.renderer->setRunning(true);
    check(until([&] { return g.clock->time() > 2200000; }, 6000), "WEBKIT_MEDIA_SILENT: plays as always");
    bool isZero = true;
    size_t buffers = 0;
    {
        std::lock_guard locker { g.device->lock };
        for (auto& buffer : g.device->buffers) {
            buffers++;
            isZero = isZero && std::all_of(buffer.samples.begin(), buffer.samples.end(), [](float sample) { return !std::memcmp(&sample, "\0\0\0\0", 4); });
        }
    }
    check(isZero && buffers > 150, "every sample of " + std::to_string(buffers) + " buffers is 0");
    auto statistics = g.renderer->statistics();
    check(statistics.peak > .9 && statistics.framesPlayed == 2 * Fixture::rate, "though " + std::to_string(statistics.framesPlayed) + " frames with a peak of " + text(statistics.peak) + " went through");
    g.end();

    check(!Renderer::isSilentByEnvironment() == !getenv("WEBKIT_MEDIA_SILENT"), "the environment decides by default");
}

struct Clip {
    Parameters parameters;
    std::vector<AudioDecoderHaiku::Packet> packets;
    int64_t end { 0 };
};

Clip load(const std::string& name, int64_t offset = 0)
{
    Clip clip;
    AVFormatContext* format = nullptr;
    if (avformat_open_input(&format, (fixtures + "/" + name).c_str(), nullptr, nullptr) < 0) {
        fprintf(stderr, "cannot open %s\n", name.c_str());
        exit(2);
    }
    auto* parameters = avcodec_parameters_alloc();
    avcodec_parameters_copy(parameters, format->streams[0]->codecpar);
    clip.parameters = share(parameters);
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(format, packet) >= 0) {
        auto base = format->streams[0]->time_base;
        int64_t time = av_rescale_q(packet->pts, base, { 1, 1000000 }) + offset, duration = av_rescale_q(packet->duration, base, { 1, 1000000 });
        clip.packets.push_back({ std::unique_ptr<AVPacket, AudioDecoderHaiku::PacketDeleter>(av_packet_clone(packet)), clip.parameters, time, duration });
        clip.end = std::max(clip.end, time + duration);
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&format);
    return clip;
}

/** @brief Decodes without a renderer or waiting: all samples of the clips, from @a startTime on. */
struct Decoded {
    std::vector<float> samples;
    int rate { 0 };
    bool hasFailed { false };
    std::string error;
    AudioDecoderHaiku::Statistics statistics;
    size_t mostPackets { 0 };
    int64_t end { 0 }; /**< The media time after the last frame. */
};

Decoded decode(std::vector<Clip>&& clips, int64_t startTime = 0, double speed = 1, bool preservesPitch = true)
{
    auto ring = std::make_shared<AudioRingHaiku>();
    auto failed = std::make_shared<std::atomic<int>>(0);
    AudioDecoderHaiku decoder(ring, [failed](auto event) { *failed += event == AudioDecoderHaiku::Event::Failed; });
    decoder.setIsBeingRead(true); // Else it sleeps once the ring is full.
    decoder.flush(startTime, speed, preservesPitch);
    Decoded result;
    std::vector<float> buffer(4096 * 2);
    auto take = [&] {
        size_t got = 0;
        if (AudioRingHaiku::Reader reader { *ring })
            got = reader.read(buffer.data(), 4096);
        result.samples.insert(result.samples.end(), buffer.begin(), buffer.begin() + got * 2);
        return got;
    };
    for (auto& clip : clips) {
        for (auto& packet : clip.packets) {
            while (!decoder.accepts() && !*failed) {
                if (!take())
                    sleepFor(1);
            }
            decoder.enqueue(std::move(packet));
            result.mostPackets = std::max(result.mostPackets, decoder.statistics().queuedPackets);
        }
    }
    decoder.finish();
    for (int idle = 0; idle < 20000 && !*failed && !(ring->isComplete() && !ring->buffered()); idle++) {
        if (!take())
            sleepFor(1);
    }
    while (take()) { }
    result.rate = ring->rate();
    result.end = ring->snapshot().position;
    result.hasFailed = *failed;
    result.error = decoder.errorMessage();
    result.statistics = decoder.statistics();
    return result;
}

/** @brief The largest jump between two frames against that of a 440 Hz sine at half of full scale. */
double steepness(const Decoded& decoded, size_t from, size_t to)
{
    double steepest = 0;
    for (size_t i = std::max<size_t>(from, 1); i < std::min(to, decoded.samples.size() / 2); i++)
        steepest = std::max<double>(steepest, std::abs(decoded.samples[2 * i] - decoded.samples[2 * i - 2]));
    return steepest / (.5 * 2 * M_PI * 440 / decoded.rate);
}

double loudness(const Decoded& decoded, int channel)
{
    // Without the beginning, where encoders overshoot.
    double loudest = 0;
    for (size_t i = decoded.rate / 5 * 2 + channel; i < decoded.samples.size(); i += 2)
        loudest = std::max<double>(loudest, std::abs(decoded.samples[i]));
    return loudest;
}

void testCodecs()
{
    for (const char* name : { "aac-44100.mp4", "aac-48000.mp4", "aac-mono.mp4", "aac-51.mp4", "opus.webm", "vorbis.webm" }) {
        std::vector<Clip> clips;
        clips.push_back(load(name));
        const int64_t start = clips[0].packets[0].presentationTime;
        auto decoded = decode(std::move(clips));
        const double seconds = decoded.samples.size() / 2. / decoded.rate;
        check(!decoded.hasFailed && std::abs(seconds - 2) < .05, std::string(name) + ": " + std::to_string(seconds) + " s at " + std::to_string(decoded.rate) + " Hz, first packet at " + std::to_string(start) + " us, silence " + std::to_string(decoded.statistics.silence) + ", cut "
            + std::to_string(decoded.statistics.cut) + " " + decoded.error);
        double left = loudness(decoded, 0), right = loudness(decoded, 1);
        check(std::abs(left - .5) < .06 && std::abs(right - .5) < .06, "  as loud as it should be on both sides: " + std::to_string(left) + ", " + std::to_string(right));
        check(steepness(decoded, decoded.rate / 10, decoded.rate * 19 / 10) < 1.15, "  and smooth: " + text(steepness(decoded, decoded.rate / 10, decoded.rate * 19 / 10) * 100) + " %");
    }
    {
        // Encoder delay in the container (Opus: 6.5 ms) is cut: the sound begins with the file, at time 0.
        std::vector<Clip> clips;
        clips.push_back(load("opus.webm"));
        auto decoded = decode(std::move(clips));
        // To the millisecond to which WebM rounds the time of the first packet.
        double best = 1;
        int bestShift = 0;
        for (int shift = -48; shift <= 48; shift++) {
            double early = 0;
            for (int i = 0; i < 480; i++)
                early = std::max<double>(early, std::abs(decoded.samples[2 * i] - (i + shift < 0 ? 0 : .5 * std::sin(2 * M_PI * 440 * (i + shift) / 48000))));
            if (early < best) {
                best = early;
                bestShift = shift;
            }
        }
        check(best < .1, "Opus: its delay of 312 samples is cut; it begins " + std::to_string(bestShift) + " samples late, then at most " + std::to_string(best) + " off");
    }
    {
        // Two files as segments of one stream, at other rates and channel counts: the output keeps its rate.
        for (auto [first, second] : { std::pair { "aac-48000.mp4", "aac-44100.mp4" }, { "opus.webm", "vorbis.webm" }, { "aac-44100.mp4", "aac-51.mp4" }, { "aac-mono.mp4", "aac-48000.mp4" } }) {
            std::vector<Clip> clips;
            clips.push_back(load(first));
            clips.push_back(load(second, 2000000));
            auto decoded = decode(std::move(clips));
            const double seconds = decoded.samples.size() / 2. / decoded.rate;
            double late = steepness(decoded, decoded.rate * 21 / 10, decoded.rate * 39 / 10);
            check(!decoded.hasFailed && std::abs(seconds - 4) < .05 && late < 1.15 && loudness(decoded, 1) < .6, std::string(first) + ", then " + second + ": " + std::to_string(seconds) + " s at " + std::to_string(decoded.rate) + " Hz, smooth to " + text(late * 100) + " %");
        }
    }
    {
        // In the middle: what is before the start is cut.
        std::vector<Clip> clips;
        clips.push_back(load("aac-48000.mp4"));
        auto decoded = decode(std::move(clips), 1000000);
        check(std::abs(decoded.samples.size() / 2. / 48000 - 1) < .03, "from 1 s on: " + std::to_string(decoded.samples.size() / 2. / 48000) + " s, " + std::to_string(decoded.statistics.cut) + " cut");
    }
}

/** @brief The frequency of the left channel in the middle half, by its zero crossings. */
double pitch(const std::vector<float>& samples, int rate)
{
    const size_t frames = samples.size() / 2;
    int crossings = 0;
    for (size_t i = frames / 4; i < frames * 3 / 4; i++)
        crossings += (samples[2 * i] < 0) != (samples[2 * i + 2] < 0);
    return crossings / 2. / (frames / 2. / rate);
}

void testTempo()
{
    for (double speed : { std::nan(""), HUGE_VAL, -HUGE_VAL, 0., -1., .49, 4.01, 1e308 })
        check(!AudioTempoHaiku::create(48000, speed, true) && !AudioTempoHaiku::create(48000, speed, false), "speed " + std::to_string(speed).substr(0, 12) + " is refused");
    for (int rate : { 4000, 44100, 48000, 192000 }) {
        for (bool preservesPitch : { true, false }) {
            std::string wrong;
            int cases = 0;
            for (double speed : { .5, .51, .75, .9999, 1.0001, 1.07, 1.25, 1.5, 2., 2.01, 3., 4. }) {
                for (int64_t frames : { int64_t(0), int64_t(1), int64_t(777), int64_t(rate) * 3 + 17 }) {
                    auto tempo = AudioTempoHaiku::create(rate, speed, preservesPitch);
                    std::vector<float> in(frames * 2), out;
                    for (int64_t i = 0; i < frames; i++)
                        in[2 * i] = in[2 * i + 1] = .5 * std::sin(2 * M_PI * 440 * i / rate);
                    // In pieces of all sizes.
                    bool isGood = true;
                    for (int64_t at = 0, part = 1; at < frames; at += part, part = part * 3 % 10007 + 1) {
                        part = std::min(part, frames - at);
                        isGood &= tempo->process(&in[at * 2], part, out);
                    }
                    isGood &= tempo->finish(out);
                    cases++;
                    if (!isGood || std::abs(tempo->speed() - speed) > .5 / rate + 1e-6 || static_cast<int64_t>(out.size() / 2) != std::llround(frames / tempo->speed()))
                        wrong += " " + std::to_string(speed) + "/" + std::to_string(frames) + "->" + std::to_string(out.size() / 2);
                    if (frames > rate) {
                        const double heard = pitch(out, rate), expected = 440 * (preservesPitch ? 1 : speed);
                        const float loudest = *std::max_element(out.begin(), out.end());
                        if (expected < rate / 2.5 && (std::abs(heard / expected - 1) > .03 || loudest > .6 || loudest < .4))
                            wrong += " " + std::to_string(speed) + ": " + text(heard) + " Hz, " + text(loudest);
                    }
                }
            }
            check(wrong.empty(), std::to_string(rate) + " Hz, " + (preservesPitch ? "same pitch" : "resampled") + ": exact lengths and the right pitch in " + std::to_string(cases) + " cases" + wrong);
        }
    }
    for (const char* name : { "aac-44100.mp4", "opus.webm", "vorbis.webm" }) {
        for (double speed : { .5, 1.5, 4. }) {
            for (bool preservesPitch : { true, false }) {
                std::vector<Clip> clips;
                clips.push_back(load(name));
                auto plain = decode(std::move(clips));
                clips.clear();
                clips.push_back(load(name));
                auto decoded = decode(std::move(clips), 0, speed, preservesPitch);
                const int64_t frames = decoded.samples.size() / 2, expected = std::llround(plain.samples.size() / 2 / speed);
                check(!decoded.hasFailed && std::abs(frames - expected) <= 1 && std::abs(decoded.end - plain.end) < 100, std::string(name) + " at " + text(speed) + (preservesPitch ? ", same pitch: " : ", resampled: ") + std::to_string(frames) + " frames, expected " + std::to_string(expected)
                    + "; ends at " + std::to_string(decoded.end) + " us of " + std::to_string(plain.end));
            }
        }
    }
}

void testRates()
{
    constexpr int rate = Fixture::rate;
    for (bool preservesPitch : { false, true }) {
        const std::string how = preservesPitch ? ", same pitch" : ", resampled";
        // atempo itself moves the sound by some 30 ms of media.
        auto limit = [&](double speed) { return preservesPitch ? 12 + 40 / speed : 12.; };
        for (double speed : { .5, .75, 1.25, 2., 3., 4. }) {
            Fixture f;
            f.changeRate(speed, preservesPitch, 400 * rate);
            f.renderer->setRunning(true);
            until([&] { return f.clock->time() > 300000 * speed; });
            const int64_t start = MediaClockHaiku::systemTime(), from = f.clock->time();
            f.forget();
            sleepFor(1000);
            const double pace = (f.clock->time() - from) * 1. / (MediaClockHaiku::systemTime() - start);
            auto statistics = f.renderer->statistics();
            check(std::abs(pace / speed - 1) < .012 && f.error() < limit(speed) && !f.backwards && !statistics.framesSkipped && !statistics.underruns, text(speed) + " times" + how + ": the clock at " + std::to_string(pace) + ", heard within " + text(f.error()) + " ms");

            // Pauses.
            f.forget();
            for (int i = 0; i < 8; i++) {
                f.renderer->setRunning(false);
                sleepFor(20 + i * 7);
                f.renderer->setRunning(true);
                sleepFor(150);
            }
            auto played = f.played();
            if (!preservesPitch) {
                int64_t wrong = -1;
                for (size_t i = 1; i < played.size() && wrong < 0; i++) {
                    if (played[i] >= 0 && played[i - 1] >= 0 && std::abs(played[i] - played[i - 1] - speed) > 1.01)
                        wrong = i;
                }
                check(wrong < 0 && played.size() > rate / 2, "  8 pauses: nothing lost or doubled in " + std::to_string(played.size()) + " frames" + (wrong < 0 ? "" : ", but at " + std::to_string(wrong) + ": " + std::to_string(played[wrong - 1]) + ", " + std::to_string(played[wrong])));
            }
            check(f.isSmooth() && !f.backwards, "  no clicks: " + std::to_string(f.largestStep()));

            // Seeks.
            std::string wrong;
            for (int i = 0; i < 6; i++) {
                const int64_t frame = (i * 37 % 50 + 1) * rate / 7;
                f.seek(frame);
                until([&] { // The sound before it has faded away.
                    std::lock_guard locker { f.device->lock };
                    return !f.device->buffers.empty() && std::ranges::all_of(f.device->buffers.back().samples, [](float sample) { return !sample; });
                }, 1000);
                f.forget();
                f.feed(frame / 1024 * 1024, 400 * rate);
                f.renderer->setRunning(true);
                until([&] { return f.clock->time() > f.time(frame) + 200000 * speed; }, 3000);
                auto heard = f.played();
                auto first = std::find_if(heard.begin(), heard.end(), [](int64_t index) { return index >= 0; });
                if (first == heard.end() || std::abs(*first - frame) > (preservesPitch ? 2500 : 30))
                    wrong += " " + std::to_string(first == heard.end() ? -1 : *first - frame);
            }
            check(wrong.empty() && f.error() < limit(speed), "  6 seeks: begin at the target, then within " + text(f.error()) + " ms" + wrong);
            f.end();
        }
    }
    {
        // To the end: exactly as many frames as the media has.
        for (double speed : { .75, 1.5, 4. }) {
            Fixture f;
            f.changeRate(speed, true, 3 * rate);
            f.renderer->setRunning(true);
            until([&] { return f.clock->time() > 3300000; }, 8000);
            const auto played = f.renderer->statistics().framesPlayed;
            check(played == static_cast<uint64_t>(std::llround(3 * rate / speed)) && !f.renderer->statistics().underruns, "3 s at " + text(speed) + ": " + std::to_string(played) + " frames played, expected " + std::to_string(std::llround(3 * rate / speed)));
            f.end();
        }
    }
    for (bool preservesPitch : { false, true }) {
        // While playing. The output is as far behind as a real one.
        Fixture f;
        f.device->latency = 200000;
        f.feed(0, 100 * rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 700000; });
        double last = 1;
        int late = 0; // Over 100 ms: may happen once, on a build machine with other things to do.
        for (double speed : { 2., .5, 1.25, 4., 1., .75, 1. }) {
            f.forget();
            const int64_t changed = MediaClockHaiku::systemTime();
            f.changeRate(speed, preservesPitch);
            sleepFor(700);
            // The old sound stops, there is silence, and the first buffer after that has the new speed.
            double after = -1;
            double silence = 0;
            {
                std::lock_guard locker { f.device->lock };
                for (auto& buffer : f.device->buffers) {
                    int quiet = 0;
                    for (int i = 0; i < FakeOutput::bufferFrames; i++)
                        quiet += buffer.samples[2 * i + 1] < .5;
                    if (silence && quiet < FakeOutput::bufferFrames) {
                        after = (buffer.due - changed) / 1000.;
                        break;
                    }
                    silence += quiet;
                }
            }
            late += after >= 100;
            check(after > 0 && after < 150 && f.isSmooth() && !f.backwards, "from " + text(last) + " to " + text(speed) + (preservesPitch ? ", same pitch" : ", resampled") + ": handed over after " + text(after) + " ms, quiet for " + text(silence / 48) + " ms, step " + std::to_string(f.largestStep()));
            f.forget();
            sleepFor(500);
            check(f.error() < (preservesPitch ? 12 + 40 / speed : 12), "  then within " + text(f.error()) + " ms");
            last = speed;
        }
        check(late <= 1 && !f.renderer->statistics().underruns, "7 changes: " + std::to_string(late) + " took 100 ms or more; no underruns");
        f.end();
    }
    {
        // A slider that is dragged, with hostile values in between.
        Fixture f;
        f.feed(0, 100 * rate);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 300000; });
        std::mt19937 random(5);
        const double hostile[] = { std::nan(""), HUGE_VAL, -HUGE_VAL, -3, 0, 1e308, 1e-308, .4999, 4.0001 };
        for (int i = 0; i < 120; i++) {
            const double speed = i % 5 == 4 ? hostile[random() % 9] : .5 + random() % 350 / 100.;
            // Not for long at 1000 times.
            f.changeRate(speed, random() % 2);
            sleepFor(speed > 4 ? 0 : random() % 20);
        }
        check(f.clock->time() > 0 && f.clock->time() < 100ll * 1000000 && !f.backwards, "120 changes in a second or two, some of them hostile: the clock is at " + text(f.clock->time() / 1e6) + " s and never went back");
        f.seek(rate);
        f.changeRate(1, true);
        f.renderer->setRunning(true);
        until([&] { return f.clock->time() > 2000000; }, 4000);
        f.forget();
        sleepFor(500);
        check(f.error() < 12, "and all is well afterwards: " + text(f.error()) + " ms");
        f.end();
    }
    {
        // Before the start, while held, and without an output.
        Fixture f;
        f.renderer->setRunning(true);
        sleepFor(50);
        f.changeRate(2, false);
        check(until([&] { return f.clock->time() > 1000000; }, 3000), "changed while it waits for the first audio");
        f.renderer->setRunning(false);
        const int64_t held = f.clock->time();
        sleepFor(400);
        f.forget();
        f.changeRate(.5, false);
        sleepFor(100);
        check(f.clock->time() == held, "changed during a pause: the clock stays");
        f.renderer->setRunning(true);
        sleepFor(800);
        auto played = f.played();
        // It goes on after what had been handed over by then, 40 ms ahead.
        const double first = played.size() > 500 ? (played[499] - 250) * 1000. / rate - held / 1000. : -1000;
        check(first > -5 && first < 130 && f.error() < 12, "  goes on " + text(first) + " ms of media after it, within " + text(f.error()) + " ms");
        f.device->isDead = true;
        until([&] { return f.count(Event::OutputFailed); }, 3000);
        check(f.changeRate(3, true) == Renderer::RateChange::NeedsAudio && !f.renderer->isUsable(), "changed without an output");
        const int64_t start = MediaClockHaiku::systemTime(), from = f.clock->time();
        sleepFor(300);
        check(std::abs((f.clock->time() - from) / 3. / (MediaClockHaiku::systemTime() - start) - 1) < .01, "  the clock runs at 3");
        f.device->isDead = false;
        f.stopFeeding();
        f.renderer->flush(f.clock->time());
        f.renderer->retryOutput();
        f.feed(f.clock->time() * rate / 1000000 / 1024 * 1024, 100 * rate);
        sleepFor(1500);
        f.forget();
        sleepFor(500);
        check(f.error() < 26 && !f.backwards, "  and the audio joins when there is one again: " + text(f.error()) + " ms");
        f.end();
    }
}

/** @brief Every way in which sound can stop short. */
void testBreaks()
{
    Fixture f;
    f.feed(0, 100 * Fixture::rate);
    f.renderer->setRunning(true);
    until([&] { return f.clock->time() > 500000; });
    f.forget();
    f.stopFeeding();
    const int64_t next = (f.clock->time() + 300000) * 48 / 1000 / 1024 * 1024;
    f.renderer->flush(f.time(next));
    sleepFor(100);
    check(f.isSmooth(), "flushed in the middle: fades away, " + std::to_string(f.largestStep()));
    f.feed(next, 100 * Fixture::rate);
    sleepFor(700);
    check(f.isSmooth(), "and what follows fades in: " + std::to_string(f.largestStep()));
    f.forget();
    f.device->latency = 300000;
    sleepFor(1500);
    check(f.isSmooth() && f.renderer->statistics().framesSkipped, "frames skipped: " + std::to_string(f.largestStep()));
    f.forget();
    f.device->latency = 40000;
    sleepFor(1500);
    check(f.isSmooth() && f.renderer->statistics().framesOfSilence, "silence put in: " + std::to_string(f.largestStep()));
    f.forget();
    f.stopFeeding();
    sleepFor(2500);
    check(f.isSmooth() && f.renderer->statistics().underruns, "nothing left: " + std::to_string(f.largestStep()));
    f.end();
}

void testBadData()
{
    std::mt19937 random(9);
    auto withParameters = [&](const char* what, auto change) {
        Clip clip = load("aac-48000.mp4");
        auto* parameters = avcodec_parameters_alloc();
        avcodec_parameters_copy(parameters, clip.parameters.get());
        change(*parameters);
        auto shared = share(parameters);
        for (auto& packet : clip.packets)
            packet.parameters = shared;
        std::vector<Clip> clips;
        clips.push_back(std::move(clip));
        auto decoded = decode(std::move(clips));
        check(decoded.hasFailed || decoded.samples.size() > 100000, std::string(what) + ": " + (decoded.hasFailed ? "fails (" + decoded.error + ")" : "plays"));
        return decoded.hasFailed;
    };
    check(withParameters("1000 channels", [](auto& p) { p.ch_layout = AV_CHANNEL_LAYOUT_STEREO; p.ch_layout.nb_channels = 1000; }), "  refused");
    check(withParameters("-1 channels", [](auto& p) { p.ch_layout.nb_channels = -1; }), "  refused");
    check(withParameters("2 GHz", [](auto& p) { p.sample_rate = 2000000000; }), "  refused");
    withParameters("-5 Hz", [](auto& p) { p.sample_rate = -5; });
    withParameters("0 Hz and 0 channels: the decoder knows", [](auto& p) { p.sample_rate = 0; p.ch_layout.nb_channels = 0; });
    withParameters("random extradata", [&](auto& p) { for (int i = 0; i < p.extradata_size; i++) p.extradata[i] = random(); });
    withParameters("no extradata", [](auto& p) { p.extradata_size = 0; });
    check(withParameters("video codec", [](auto& p) { p.codec_id = AV_CODEC_ID_H264; }), "  refused");
    check(withParameters("no such decoder", [](auto& p) { p.codec_id = AV_CODEC_ID_NONE; }), "  refused");
    {
        // PCM can claim any rate and channel count, packet by packet.
        for (auto [rate, channels] : { std::pair { 192000, 2 }, { 4000, 2 }, { 3000, 2 }, { 48000, 8 } }) {
            Clip clip { pcm(rate, channels), { }, 0 };
            for (int i = 0; i < 40; i++) {
                auto packet = numbered(clip.parameters, 0, 1000, i * 1000000ll * 1000 * 2 / channels / rate);
                clip.packets.push_back(std::move(packet));
            }
            std::vector<Clip> clips;
            clips.push_back(std::move(clip));
            auto decoded = decode(std::move(clips));
            check(decoded.hasFailed == (rate < 4000), std::to_string(rate) + " Hz, " + std::to_string(channels) + " channels: " + (decoded.hasFailed ? decoded.error : std::to_string(decoded.samples.size() / 2) + " frames"));
        }
        Clip clip { pcm(48000), { }, 0 };
        for (int i = 0; i < 12; i++)
            clip.packets.push_back(numbered(clip.parameters, 0, 200000, i * 1000000));
        std::vector<Clip> clips;
        clips.push_back(std::move(clip));
        auto decoded = decode(std::move(clips));
        check(decoded.hasFailed, "200000 samples in a frame: " + decoded.error);
    }
    {
        // Times from the far ends of the range: whatever comes out, it can be stopped.
        auto ring = std::make_shared<AudioRingHaiku>();
        AudioDecoderHaiku decoder(ring, [](auto) { });
        decoder.setIsBeingRead(true); // Else it sleeps once the ring is full.
        auto parameters = pcm(48000);
        for (int64_t time : { INT64_MIN, INT64_MAX, int64_t(0), INT64_MIN + 1, INT64_MAX - 1 }) {
            decoder.flush(time);
            for (int64_t other : { INT64_MAX, INT64_MIN, int64_t(5) })
                decoder.enqueue(numbered(parameters, 0, 480, other));
            sleepFor(5);
        }
        check(ring->buffered() <= 24000, "impossible times: " + std::to_string(ring->buffered()) + " frames in the ring");
    }
    {
        bool ended = true;
        int failed = 0;
        size_t frames = 0;
        const char* files[] = { "aac-44100.mp4", "opus.webm", "vorbis.webm", "aac-51.mp4" };
        for (int round = 0; round < 60; round++) {
            Clip clip = load(files[round % 4]);
            for (auto& packet : clip.packets) {
                if (random() % 3)
                    continue;
                av_packet_make_writable(packet.data.get());
                for (int i = 1 + random() % 5; i && packet.data->size; i--)
                    packet.data->data[random() % packet.data->size] = random();
                if (!(random() % 4) && packet.data->size > 4)
                    av_shrink_packet(packet.data.get(), 1 + random() % (packet.data->size - 1));
            }
            std::vector<Clip> clips;
            clips.push_back(std::move(clip));
            auto decoded = decode(std::move(clips));
            failed += decoded.hasFailed;
            frames += decoded.samples.size() / 2;
            ended = ended && (decoded.hasFailed || decoded.samples.size() > 1000);
        }
        check(ended, "60 damaged streams: all end; " + std::to_string(frames) + " frames, " + std::to_string(failed) + " failures");
    }
    {
        Clip clip = load("aac-48000.mp4");
        for (auto& packet : clip.packets) {
            av_packet_make_writable(packet.data.get());
            for (int i = 0; i < packet.data->size; i++)
                packet.data->data[i] = 0xFF;
        }
        std::vector<Clip> clips;
        clips.push_back(std::move(clip));
        auto decoded = decode(std::move(clips));
        check(decoded.hasFailed, "only garbage: " + decoded.error);
    }
}

void testLimitsAndTeardown()
{
    {
        auto ring = std::make_shared<AudioRingHaiku>();
        std::atomic<int> asked { 0 };
        AudioDecoderHaiku decoder(ring, [&](auto event) { asked += event == AudioDecoderHaiku::Event::NeedsInput; });
        decoder.setIsBeingRead(true); // Else it sleeps once the ring is full.
        auto parameters = pcm(48000);
        size_t accepted = 0, most = 0;
        for (int64_t end = MediaClockHaiku::systemTime() + 500000; MediaClockHaiku::systemTime() < end;) {
            if (decoder.accepts())
                decoder.enqueue(numbered(parameters, accepted * 480, 480, accepted * 10000)), accepted++;
            most = std::max(most, decoder.statistics().queuedPackets);
        }
        check(most <= 101 && ring->buffered() == 24000, "nothing is taken: at most " + std::to_string(most) + " packets (1 s) queued, " + std::to_string(ring->buffered()) + " frames in the ring, " + std::to_string(accepted) + " packets accepted in all");
        decoder.requestInput();
        std::vector<float> buffer(4800 * 2);
        for (int i = 0; i < 40 && !asked; i++) {
            if (AudioRingHaiku::Reader reader { *ring })
                reader.read(buffer.data(), 4800);
            sleepFor(20);
        }
        check(asked == 1, "asks for input when half empty");
    }
    auto device = std::make_shared<Device>();
    std::mt19937 random(5);
    double longest = 0;
    for (int i = 0; i < 60; i++) {
        device->timeToMake = i % 5 ? 0 : 30;
        Fixture f(false, device);
        f.feed(0, 100 * Fixture::rate);
        f.renderer->setRunning(true);
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 40000));
        f.stopFeeding();
        int64_t start = MediaClockHaiku::systemTime();
        f.renderer = nullptr;
        longest = std::max(longest, (MediaClockHaiku::systemTime() - start) / 1000.);
        // The device's observer belongs to the fixture.
    }
    check(until([&] { return !device->alive; }), "60 renderers destroyed at random moments: " + std::to_string(device->made) + " outputs made, all destroyed");
    printf("  destructor at most %.2f ms\n", longest);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
        return 2;
    fixtures = argv[1];
    av_log_set_level(AV_LOG_QUIET);
    const std::pair<const char*, void (*)()> tests[] = { { "clock", testClock }, { "ring", testRing }, { "interleavings", testInterleavings }, { "playing", testPlaying }, { "pause", testPause }, { "seek", testSeek }, { "joins", testJoins }, { "sync", testSync },
        { "outputs", testOutputs }, { "running-out", testRunningOut }, { "volume", testVolumeAndSilence }, { "codecs", testCodecs }, { "tempo", testTempo }, { "rates", testRates }, { "breaks", testBreaks }, { "bad-data", testBadData }, { "limits", testLimitsAndTeardown } };
    int failed = 0;
    for (auto& [name, test] : tests) {
        if (argc > 2 && strcmp(argv[2], name))
            continue;
        printf("== %s\n", name);
        // Many limits here are a few ms. If the build machine itself did not run the fake device in time, a failure says
        // nothing about the code: then it is tried again, at most twice.
        for (int attempt = 1; ; attempt++) {
            failures = 0;
            machineWasLate = 0;
            test();
            if (!failures || machineWasLate < 8000 || attempt == 3)
                break;
            printf("AGAIN: the machine called up to %s ms late\n", text(machineWasLate / 1000.).c_str());
        }
        printf("%s\n", failures ? "FAILED" : "PASSED");
        failed += !!failures;
        fflush(stdout);
    }
    return failed;
}
