/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Host test of WebCore::VideoDecoderHaiku, VideoConverterHaiku and MediaClockHaiku. See run.sh. VideoTest FIXTURES [TEST]

#include "config.h"
#include "VideoConverterHaiku.h"
#include "PlaybackStallHaiku.h"
#include "SmoothVideoLimitsHaiku.h"
#include "VideoDecoderHaiku.h"
#include "VideoPaintCounterHaiku.h"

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
#include <libavutil/pixdesc.h>
}

using WebCore::MediaClockHaiku;
using Converter = WebCore::VideoConverterHaiku;
using Frame = WebCore::VideoFrameHaiku;
using Decoder = WebCore::VideoDecoderHaiku;
using Event = Decoder::Event;

namespace {

std::string fixtures;
int failures = 0;

void check(bool condition, const std::string& what)
{
    printf("  %s: %s\n", condition ? "ok" : "FAIL", what.c_str());
    failures += !condition;
}

/** @brief The coded frames of a fixture. */
struct Clip {
    std::shared_ptr<const AVCodecParameters> parameters;
    struct Sample {
        std::shared_ptr<AVPacket> packet;
        int64_t presentationTime;
        int64_t duration;
        bool isSync;
    };
    std::vector<Sample> samples;
};

Clip load(const std::string& name)
{
    Clip clip;
    AVFormatContext* format = nullptr;
    if (avformat_open_input(&format, (fixtures + "/" + name).c_str(), nullptr, nullptr) < 0) {
        fprintf(stderr, "cannot open %s\n", name.c_str());
        exit(2);
    }
    AVCodecParameters* parameters = avcodec_parameters_alloc();
    avcodec_parameters_copy(parameters, format->streams[0]->codecpar);
    clip.parameters = { parameters, [](const AVCodecParameters* p) {
        auto* parameters = const_cast<AVCodecParameters*>(p);
        avcodec_parameters_free(&parameters);
    } };
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(format, packet) >= 0) {
        AVRational base = format->streams[0]->time_base;
        clip.samples.push_back({ { av_packet_clone(packet), [](AVPacket* p) { av_packet_free(&p); } },
            av_rescale_q(packet->pts, base, { 1, 1000000 }), 40000, !!(packet->flags & AV_PKT_FLAG_KEY) });
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&format);
    return clip;
}

Decoder::Packet packet(const Clip& clip, size_t index, int64_t offset = 0)
{
    auto& sample = clip.samples[index];
    return { std::unique_ptr<AVPacket, Decoder::PacketDeleter>(av_packet_clone(sample.packet.get())), clip.parameters, sample.presentationTime + offset, sample.duration, sample.isSync, true };
}

std::atomic<int> liveBitmaps { 0 };
std::atomic<int> mostBitmaps { 0 };

class Memory final : public Converter::Bitmap {
public:
    Memory(int width, int height)
        : m_bytesPerRow(((width * 4 + 63) & ~63) + 64)
        , m_bits(m_bytesPerRow * height)
    {
        int live = ++liveBitmaps;
        int most = mostBitmaps;
        while (live > most && !mostBitmaps.compare_exchange_weak(most, live)) { }
    }
    ~Memory() { liveBitmaps--; }
    uint8_t* bits() final { return m_bits.data(); }
    size_t bytesPerRow() const final { return m_bytesPerRow; }

private:
    size_t m_bytesPerRow;
    std::vector<uint8_t> m_bits;
};

/** @brief A decoder with a clock under the test's control, and the events it sent. */
class Fixture {
public:
    Fixture()
        : clock(std::make_shared<MediaClockHaiku>([time = sourceTime] { return time->load(); }))
        , m_events(std::make_shared<Events>())
        , decoder(std::make_unique<Decoder>(clock, [events = m_events](Event event) {
            std::lock_guard locker { events->lock };
            events->counts[event]++;
            events->changed.notify_all();
        }))
    {
    }

    int count(Event event)
    {
        std::lock_guard locker { m_events->lock };
        return m_events->counts[event];
    }

    bool waitFor(Event event, int count = 1, int seconds = 20)
    {
        std::unique_lock locker { m_events->lock };
        return m_events->changed.wait_for(locker, std::chrono::seconds(seconds), [&] { return m_events->counts[event] >= count; });
    }

    /** @brief Enqueues samples as the player would, taking every frame, until all are through. */
    std::vector<std::shared_ptr<const Frame>> play(const Clip& clip, int64_t offset = 0, bool finish = true)
    {
        std::vector<std::shared_ptr<const Frame>> frames;
        size_t next = 0;
        int drained = count(Event::Drained);
        const bool waitForDrained = finish;
        for (int idle = 0; idle < 20000 && !count(Event::Failed); idle++) {
            while (next < clip.samples.size() && decoder->accepts())
                decoder->enqueue(packet(clip, next++, offset));
            if (next == clip.samples.size() && finish) {
                decoder->finish();
                finish = false;
            }
            // Without finish, until the decoder has taken everything.
            bool isDone = next == clip.samples.size() && (waitForDrained ? count(Event::Drained) > drained : decoder->isIdle());
            while (auto next = decoder->nextFrame()) {
                frames.push_back(decoder->takeFrame(next->presentationTime, false));
                idle = 0;
            }
            if (isDone)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return frames;
    }

    std::shared_ptr<std::atomic<int64_t>> sourceTime { std::make_shared<std::atomic<int64_t>>(0) };
    std::shared_ptr<MediaClockHaiku> clock;

private:
    struct Events {
        std::mutex lock;
        std::condition_variable changed;
        std::map<Event, int> counts;
    };
    std::shared_ptr<Events> m_events;

public:
    std::unique_ptr<Decoder> decoder;
};

/** @brief A converter, and the results it gave. */
class Conversion {
public:
    explicit Conversion(Converter::BitmapFactory factory = [](int width, int height) { return std::make_unique<Memory>(width, height); })
        : m_results(std::make_shared<Results>())
        , converter(std::make_unique<Converter>(std::move(factory), [results = m_results](uint64_t number, auto bitmap) {
            std::lock_guard locker { results->lock };
            results->bitmaps[number] = std::move(bitmap);
            results->changed.notify_all();
        }))
    {
    }

    /** @brief Waits for a request's result and takes it; nullopt if none comes. */
    std::optional<std::shared_ptr<Converter::Bitmap>> wait(uint64_t number, int milliseconds = 20000)
    {
        std::unique_lock locker { m_results->lock };
        if (!m_results->changed.wait_for(locker, std::chrono::milliseconds(milliseconds), [&] { return m_results->bitmaps.count(number); }))
            return std::nullopt;
        auto bitmap = std::move(m_results->bitmaps[number]);
        m_results->bitmaps.erase(number);
        return bitmap;
    }

    std::shared_ptr<Converter::Bitmap> convert(std::shared_ptr<const Frame> frame)
    {
        return wait(converter->convert(std::move(frame))).value_or(nullptr);
    }

    size_t results()
    {
        std::lock_guard locker { m_results->lock };
        return m_results->bitmaps.size();
    }

    void forgetResults()
    {
        std::map<uint64_t, std::shared_ptr<Converter::Bitmap>> bitmaps;
        std::lock_guard locker { m_results->lock };
        bitmaps.swap(m_results->bitmaps);
    }

private:
    struct Results {
        std::mutex lock;
        std::condition_variable changed;
        std::map<uint64_t, std::shared_ptr<Converter::Bitmap>> bitmaps;
    };
    std::shared_ptr<Results> m_results;

public:
    std::unique_ptr<Converter> converter;
};

std::string colourAt(Converter::Bitmap& bitmap, int x, int y)
{
    const uint8_t* pixel = bitmap.bits() + y * bitmap.bytesPerRow() + x * 4;
    char text[32];
    snprintf(text, sizeof(text), "%d/%d/%d/%d", pixel[2], pixel[1], pixel[0], pixel[3]);
    return text;
}

/** @brief Whether a bitmap has the colour of the fixtures' given second in the corners and the middle, and is opaque. */
bool isColour(Converter::Bitmap& bitmap, int width, int height, int second)
{
    static constexpr int colours[3][4] = { { 40, 40, 200, 255 }, { 40, 160, 40, 255 }, { 200, 40, 40, 255 } };
    for (auto [x, y] : { std::pair { 0, 0 }, { width / 2, height / 2 }, { width - 1, height - 1 } }) {
        const uint8_t* pixel = bitmap.bits() + y * bitmap.bytesPerRow() + x * 4;
        for (int channel = 0; channel < 4; channel++) {
            if (std::abs(pixel[channel] - colours[second][channel]) > (channel == 3 ? 0 : 6))
                return false;
        }
    }
    return true;
}

bool isColour(const std::shared_ptr<const Frame>& frame, int second)
{
    static Conversion conversion;
    auto bitmap = conversion.convert(frame);
    return bitmap && isColour(*bitmap, frame->data->width, frame->data->height, second);
}

void testClock()
{
    int64_t source = 1000;
    MediaClockHaiku clock([&] { return source; });
    clock.setTime(5000);
    source += 100;
    check(clock.time() == 5000 && !clock.runningTime(), "stopped: the time stands still");
    clock.setRunning(true);
    source += 100;
    check(clock.time() == 5100 && clock.runningTime() == 5100, "running");
    clock.setRate(2);
    source += 100;
    check(clock.time() == 5300, "rate 2, from the change on");
    clock.setRunning(false);
    source += 1000;
    clock.setRate(0.5);
    clock.setRunning(true);
    source += 100;
    check(clock.time() == 5350, "paused, rate 0.5, resumed");
    int64_t other = -77;
    clock.setSource([&] { return other; });
    source += 100000;
    other += 200;
    check(clock.time() == 5450, "another time source goes on from the same time");
}

void testStall()
{
    constexpr int64_t second = 1000000;
    WebCore::PlaybackStallHaiku stall;
    int64_t now = 5 * second;
    check(!stall.mayRun(now, 0, false) && stall.mayRun(now, 1, false) && !stall.isStalled(), "at the start it goes with the first bit of data");
    stall.begin();
    check(stall.isStalled() && !stall.mayRun(now, 0, false) && !stall.deadline(), "run out: waits, without a deadline as there is nothing");
    check(!stall.mayRun(now += second, second / 5, false) && stall.deadline() == now + second, "a fifth of a second: not yet, but in a second at the latest");
    check(!stall.mayRun(now += second / 2, second * 3 / 5, false) && stall.deadline() == now + second / 2, "a little more: the deadline stays");
    check(stall.mayRun(now, second, false) && !stall.isStalled() && !stall.deadline(), "a second: it goes on at once");
    check(stall.mayRun(now, 1, false), "and does not stop because it gets less");
    stall.begin();
    check(!stall.mayRun(now, second / 5, false) && !stall.mayRun(now + second - 1, second / 5, false) && stall.mayRun(now + second, second / 5, false), "nothing more comes: goes on after a second with what there is");
    stall.begin();
    check(stall.mayRun(now, second / 5, true) && !stall.isStalled(), "a short rest, and it is all there will be: at once");
    stall.begin();
    stall.mayRun(now, second / 5, false);
    check(!stall.mayRun(now + second / 2, 0, false) && !stall.deadline() && !stall.mayRun(now + 2 * second, second / 5, false), "the data was removed again: the second counts anew");
    stall.clear();
    check(stall.mayRun(now, 1, false), "a seek or a pause ends it");
    // Data at 0.8 of real time in pieces of 0.2 s.
    int runs = 0;
    int64_t played = 0;
    bool isRunning = false;
    stall.clear();
    for (int64_t t = 0, got = 0; t < 20 * second; t += 10000) {
        got = t * 8 / 10 / (second / 5) * (second / 5);
        if (isRunning && played >= got)
            stall.begin();
        const bool mayRun = stall.mayRun(now + t, got - played, false);
        runs += mayRun && !isRunning;
        isRunning = mayRun;
        played += isRunning ? 10000 : 0;
    }
    check(runs <= 6 && played > 14 * second, "data at 0.8 of real time for 20 s: " + std::to_string(runs) + " runs, " + std::to_string(played / 1000) + " ms played");
}

void testSmoothLimits()
{
    auto isSmooth = WebCore::SmoothVideoLimitsHaiku::isSmooth;
    check(isSmooth(1280, 720, 30) && isSmooth(720, 1280, 30) && isSmooth(1280, 720, 30.02) && isSmooth(854, 480, 30), "720p30, also upright and a little faster, and 480p30");
#if defined(__aarch64__)
    check(!isSmooth(1280, 720, 50) && !isSmooth(1280, 720, 60) && !isSmooth(1920, 1080, 24), "720p50, 720p60 and 1080p24 are too much on arm64");
#else
    check(isSmooth(1920, 1080, 30) && isSmooth(1920, 1088, 30) && isSmooth(1080, 1920, 30) && isSmooth(1920, 1080, 30.02), "1080p30, also padded, upright and a little faster");
    check(isSmooth(1280, 720, 60) && isSmooth(1280, 720, 59.94) && isSmooth(854, 480, 60), "720p60 and less");
#endif
    check(!isSmooth(1920, 1080, 50) && !isSmooth(1920, 1080, 60) && !isSmooth(2560, 1440, 24) && !isSmooth(3840, 2160, 24), "1080p50, 1080p60, 1440p24 and 2160p24 are too much");
    check(!isSmooth(4294967295u, 4294967295u, 1e300), "nothing overflows");
}

void testPaintCounter()
{
    constexpr int64_t frame = 33333;
    auto play = [](auto& counter, int64_t& time, int frames, auto isPainted) {
        for (int i = 0; i < frames; i++, time += frame) {
            counter.frameShown();
            if (isPainted(i))
                counter.pagePainted(time + 1000);
        }
    };
    int64_t time = 0;
    {
        WebCore::VideoPaintCounterHaiku counter;
        play(counter, time, 300, [](int) { return true; });
        check(!counter.missed(), "every frame painted: none missed");
        play(counter, time, 300, [](int i) { return i % 3 == 2; });
        check(counter.missed() == 200, "every third painted: " + std::to_string(counter.missed()) + " of 300 missed");
        play(counter, time, 150, [](int) { return false; });
        play(counter, time, 30, [](int) { return true; });
        check(counter.missed() == 200, "5 s out of view, then in view again: none more");
        play(counter, time, 100, [](int) { return false; });
        check(counter.missed() == 200, "out of view for good: none more");
    }
    {
        WebCore::VideoPaintCounterHaiku counter;
        play(counter, time, 10, [](int) { return true; });
        auto gaps = counter.takeGaps();
        check(gaps.size() == 9 && std::all_of(gaps.begin(), gaps.end(), [](auto gap) { return gap == frame; }), "gaps: one frame each if all are painted");
        play(counter, time, 30, [](int i) { return i == 4 || i == 29; });
        gaps = counter.takeGaps();
        check(gaps == std::vector<int64_t> { 5 * frame, 25 * frame }, "gaps: from picture to picture, also a very long one, and only once");
        counter.pagePainted(time += 20000);
        check(counter.takeGaps().empty(), "gaps: the same picture painted again is none");
        counter.reset();
        play(counter, time, 1, [](int) { return true; });
        check(counter.takeGaps().empty(), "gaps: none over a seek or a pause");
    }
    {
        WebCore::VideoPaintCounterHaiku counter;
        play(counter, time, 100, [](int) { return false; });
        play(counter, time, 1, [](int) { return true; });
        check(!counter.missed(), "never in view before the first paint: none");
        for (int i = 0; i < 50; i++)
            counter.pagePainted(time += 20000);
        check(!counter.missed(), "paused, and painted again and again: none");
        play(counter, time, 5, [](int) { return false; });
        counter.reset();
        play(counter, time, 1, [](int) { return true; });
        check(!counter.missed(), "a seek, or hidden, before the paint: none");
        play(counter, time, 28, [](int i) { return i % 14 == 13; });
        check(counter.missed() == 26, "painted every 467 ms: " + std::to_string(counter.missed()) + " of 28 missed");
    }
}

void testColours()
{
    for (const char* name : { "colours-601.mp4", "colours-709.mp4", "colours-full.mp4", "colours-444.mp4", "colours-vp9.webm", "colours-odd.webm", "colours-10bit.webm", "colours-vp8.webm", "colours-av1.mp4" }) {
        Clip clip = load(name);
        Fixture fixture;
        auto frames = fixture.play(clip, 7000000);
        bool inOrder = frames.size() == 75, colours = inOrder;
        // Presentation times are the samples' with the offset, whatever order the frames were coded in.
        std::vector<int64_t> times;
        for (auto& sample : clip.samples)
            times.push_back(sample.presentationTime + 7000000);
        std::sort(times.begin(), times.end());
        std::string wrong;
        for (size_t i = 0; i < std::min<size_t>(frames.size(), 75); i++) {
            inOrder = inOrder && frames[i]->presentationTime == times[i];
            if (!isColour(frames[i], i / 25)) {
                colours = false;
                if (wrong.empty())
                    wrong = " frame " + std::to_string(i) + " is " + colourAt(*Conversion().convert(frames[i]), 5, 5);
            }
        }
        check(inOrder, std::string(name) + ": 75 frames in order with their samples' times (" + std::to_string(frames.size()) + ")");
        check(colours, std::string(name) + ": red, green, blue" + wrong + " " + fixture.decoder->errorMessage());
        auto statistics = fixture.decoder->statistics();
        check(statistics.total == 75 && !statistics.dropped && !statistics.corrupted, "  counted " + std::to_string(statistics.total) + ", dropped " + std::to_string(statistics.dropped));
    }
}

void testFlush()
{
    Clip clip = load("colours-601.mp4");
    Fixture fixture;
    std::mt19937 random(1);
    bool stale = false;
    int frames = 0;
    for (int round = 0; round < 150; round++) {
        const int64_t offset = round * 10000000ll;
        for (size_t i = 0; i < clip.samples.size() && fixture.decoder->accepts(); i++)
            fixture.decoder->enqueue(packet(clip, i, offset));
        // Anything from here on must belong to this round.
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 4000));
        while (auto next = fixture.decoder->nextFrame()) {
            auto frame = fixture.decoder->takeFrame(next->presentationTime, false);
            stale = stale || !frame || frame->presentationTime < offset || frame->presentationTime >= offset + 10000000;
            frames++;
        }
        fixture.decoder->flush();
        auto statistics = fixture.decoder->statistics();
        stale = stale || statistics.queuedPackets || statistics.waitingFrames;
    }
    check(!stale, "150 flushes at random moments: no frame from before a flush (" + std::to_string(frames) + " frames taken)");
    auto rest = fixture.play(clip);
    check(rest.size() == 75 && isColour(rest[30], 1), "then the whole clip: " + std::to_string(rest.size()) + " frames");
    // Preroll: frames that are only decoded for the ones after them.
    for (size_t i = 0; i < 10; i++) {
        auto item = packet(clip, i);
        item.isDisplayable = i >= 7;
        fixture.decoder->flush();
        for (size_t j = 0; !i && j < 10; j++) {
            auto one = packet(clip, j);
            one.isDisplayable = j >= 7;
            fixture.decoder->enqueue(std::move(one));
        }
        if (!i)
            break;
    }
    int drained = fixture.count(Event::Drained);
    fixture.decoder->finish();
    check(fixture.waitFor(Event::Drained, drained + 1), "drained");
    check(fixture.decoder->statistics().waitingFrames == 3, "7 of 10 frames not displayable: 3 come out");
}

/** @brief A track's buffer and what WebCore does with it: enqueues again from the sync frame before a time. */
class Track {
public:
    explicit Track(Fixture& fixture)
        : m_fixture(fixture)
    {
    }

    /** @brief Appends samples of a clip, moved by an offset: they replace what is there from the first to the last. */
    void append(const Clip& clip, size_t first, size_t last, int64_t offset = 0)
    {
        const int64_t start = clip.samples[first].presentationTime + offset;
        int64_t end = start;
        for (size_t i = first; i < last; i++)
            end = std::max(end, clip.samples[i].presentationTime + clip.samples[i].duration + offset);
        // With the rest of the group that is cut.
        auto from = std::find_if(m_samples.begin(), m_samples.end(), [&](auto& sample) { return sample.time >= start; });
        auto to = std::find_if(from, m_samples.end(), [&](auto& sample) { return sample.time >= end && sample.isSync(); });
        auto at = m_samples.erase(from, to);
        std::vector<Sample> added;
        for (size_t i = first; i < last; i++)
            added.push_back({ &clip, i, offset, clip.samples[i].presentationTime + offset });
        m_samples.insert(at, added.begin(), added.end());
    }

    void remove(int64_t from, int64_t to)
    {
        std::erase_if(m_samples, [&](auto& sample) { return sample.time >= from && sample.time < to; });
    }

    bool has(int64_t time) const
    {
        return std::any_of(m_samples.begin(), m_samples.end(), [&](auto& sample) { return time >= sample.time && time < sample.time + 40000; });
    }

    void enqueueFrom(int64_t time)
    {
        m_next = m_samples.size();
        m_displayFrom = time;
        for (size_t i = 0; i < m_samples.size(); i++) {
            if (time < m_samples[i].time || time >= m_samples[i].time + 40000)
                continue;
            m_displayFrom = m_samples[i].time;
            m_next = i;
            while (m_next && !m_samples[m_next].isSync())
                m_next--;
            break;
        }
        feed();
    }

    void feed()
    {
        while (m_next < m_samples.size() && m_fixture.decoder->accepts()) {
            auto& sample = m_samples[m_next++];
            auto item = packet(*sample.clip, sample.index, sample.offset);
            item.isDisplayable = sample.time >= m_displayFrom;
            m_fixture.decoder->enqueue(std::move(item));
        }
    }

    /** @brief The flush after an append. */
    void flushReplaced()
    {
        m_fixture.decoder->flushReplaced([this](int64_t time) { return has(time); });
    }

private:
    struct Sample {
        const Clip* clip;
        size_t index;
        int64_t offset;
        int64_t time;
        bool isSync() const { return clip->samples[index].isSync; }
    };
    Fixture& m_fixture;
    std::vector<Sample> m_samples; // Without reordering the fixtures' order is that of the times.
    size_t m_next { 0 };
    int64_t m_displayFrom { 0 };
};

struct Shown {
    std::vector<int64_t> times;
    std::vector<int> widths;
    size_t mostWaiting { 0 };

    void add(const std::shared_ptr<const Frame>& frame)
    {
        if (!frame)
            return;
        times.push_back(frame->presentationTime);
        widths.push_back(frame->displayWidth);
    }
    /** @brief Empty if each time is later than the one before, by one frame, and the width changes once at most. */
    std::string wrong() const
    {
        std::string result;
        int changes = 0;
        for (size_t i = 1; i < times.size(); i++) {
            if (times[i] - times[i - 1] != 40000)
                result += " " + std::to_string(times[i - 1] / 1000) + "->" + std::to_string(times[i] / 1000);
            changes += widths[i] != widths[i - 1];
        }
        return changes > 1 ? result + " " + std::to_string(changes) + " changes of size" : result;
    }
};

/** @brief Plays in steps of 4 ms of media, with some real time for the decoder in each. */
void playOn(Fixture& fixture, Track* track, int64_t to, Shown& shown, int microsecondsPerStep = 2500)
{
    while (*fixture.sourceTime < to) {
        *fixture.sourceTime += 4000;
        if (track)
            track->feed();
        std::this_thread::sleep_for(std::chrono::microseconds(microsecondsPerStep));
        shown.mostWaiting = std::max(shown.mostWaiting, fixture.decoder->statistics().waitingFrames);
        shown.add(fixture.decoder->takeFrame(fixture.clock->time(), false));
    }
}

void waitForFrames(Fixture& fixture, size_t count)
{
    for (int i = 0; i < 5000 && fixture.decoder->statistics().waitingFrames < count; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

void testReplaced()
{
    const Clip small = load("colours-601.mp4"), large = load("colours-709.mp4"); // 75 frames of 40 ms, groups of 10, from 80 ms on
    /** Playing the small one at 620 ms, in the middle of a group, with 8 frames waiting. */
    auto begin = [&](Fixture& fixture, Track& track, Shown& shown) {
        track.append(small, 0, 75);
        *fixture.sourceTime = 80000;
        fixture.clock->setTime(80000);
        fixture.clock->setRunning(true);
        track.enqueueFrom(80000);
        waitForFrames(fixture, 4);
        playOn(fixture, &track, 620000, shown);
        waitForFrames(fixture, 8);
    };
    constexpr int64_t playing = 620000;
    // The frame at 600 ms is on the screen, those from 640 to 920 ms wait.
    {
        Fixture fixture;
        Track track(fixture);
        Shown shown;
        begin(fixture, track, shown);
        track.append(large, 20, 75); // From 880 ms on, where a group begins.
        track.flushReplaced();
        auto statistics = fixture.decoder->statistics();
        check(statistics.kept == 8 && statistics.waitingFrames == 8 && !statistics.queuedPackets, "8 decoded frames are kept");
        track.enqueueFrom(playing);
        playOn(fixture, &track, 1800000, shown);
        auto change = std::find(shown.widths.begin(), shown.widths.end(), 640) - shown.widths.begin();
        statistics = fixture.decoder->statistics();
        check(shown.wrong().empty() && shown.times[change] == 880000 && !statistics.dropped, "a better quality from 880 ms on: every frame once, the new size from " + std::to_string(shown.times[change] / 1000) + " ms on, " + std::to_string(statistics.dropped) + " dropped" + shown.wrong());
        check(shown.mostWaiting <= 8, "never more than " + std::to_string(shown.mostWaiting) + " frames waited");
    }
    {
        // Nothing new comes for a while: the kept ones go on, the rest is missing, and only that counts.
        Fixture fixture;
        Track track(fixture);
        Shown shown;
        begin(fixture, track, shown);
        track.append(large, 20, 75);
        track.flushReplaced();
        playOn(fixture, nullptr, 1100000, shown);
        check(shown.wrong().empty() && shown.times.back() == 920000, "a slow decoder: the kept ones are shown until " + std::to_string(shown.times.back() / 1000) + " ms");
        track.enqueueFrom(playing);
        for (int i = 0; i < 3000 && !fixture.decoder->nextFrame(); i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        playOn(fixture, &track, 1800000, shown);
        const auto dropped = fixture.decoder->statistics().dropped;
        const auto missing = (shown.times.back() - 80000) / 40000 + 1 - static_cast<int64_t>(shown.times.size());
        int wrong = 0;
        for (size_t i = 1; i < shown.times.size(); i++)
            wrong += shown.times[i] <= shown.times[i - 1];
        check(!wrong && missing > 0 && dropped == missing, "  then the new ones: " + std::to_string(missing) + " frames were not shown, " + std::to_string(dropped) + " count as dropped");
    }
    {
        // An append in the middle of a group that is shorter than its rest: that is gone without a replacement.
        Fixture fixture;
        Track track(fixture);
        Shown shown;
        begin(fixture, track, shown);
        track.append(large, 0, 4, 600000); // 680 to 840 ms; what follows of the old group in decoding order goes.
        std::vector<int64_t> gone;
        size_t left = 0;
        for (int64_t time = 640000; time <= 920000; time += 40000) {
            if (track.has(time + 20000))
                left++;
            else
                gone.push_back(time);
        }
        track.flushReplaced();
        check(!gone.empty() && left && fixture.decoder->statistics().waitingFrames == left, "frames whose data is gone without new ones are not kept: " + std::to_string(gone.size()) + " of 8, the first at " + std::to_string(gone.empty() ? 0 : gone[0] / 1000) + " ms");
        playOn(fixture, nullptr, 900000, shown);
        check(std::none_of(gone.begin(), gone.end(), [&](int64_t time) { return std::find(shown.times.begin(), shown.times.end(), time) != shown.times.end(); }), "  and not shown");
    }
    {
        Fixture fixture;
        Track track(fixture);
        Shown shown;
        begin(fixture, track, shown);
        track.remove(600000, 2000000);
        track.flushReplaced();
        check(!fixture.decoder->statistics().waitingFrames && !fixture.decoder->nextFrame(), "all of it gone: none is kept");
        track.append(small, 0, 75);
        track.enqueueFrom(playing);
        waitForFrames(fixture, 8);
        fixture.decoder->flush();
        check(!fixture.decoder->statistics().waitingFrames && !fixture.decoder->statistics().kept, "flush() (seek, removal, another track): none is kept");
        // Back to an earlier time: nothing from before the flush stands in the way.
        fixture.clock->setTime(200000);
        track.enqueueFrom(200000);
        waitForFrames(fixture, 8);
        auto frame = fixture.decoder->takeFrame(210000, true);
        check(frame && frame->presentationTime == 200000, "  and an earlier time can be shown afterwards");
    }
    {
        // While paused the decoder must not wait for the kept ones to be taken, as nobody takes them.
        Fixture fixture;
        Track track(fixture);
        Shown shown;
        begin(fixture, track, shown);
        fixture.clock->setRunning(false);
        track.append(large, 10, 75); // From 480 ms on: also what is on the screen.
        track.flushReplaced();
        track.enqueueFrom(playing);
        for (int i = 0; i < 3000 && fixture.decoder->nextFrame()->displayWidth == 320; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        waitForFrames(fixture, 8);
        auto next = fixture.decoder->nextFrame();
        check(next && next->displayWidth == 640 && next->presentationTime == 600000 && fixture.decoder->statistics().waitingFrames == 8, "paused: the new ones take the place of the kept ones, from the present picture on");
        fixture.clock->setRunning(true);
        playOn(fixture, &track, *fixture.sourceTime + 600000, shown);
        check(shown.widths.back() == 640 && !fixture.decoder->statistics().dropped, "  and playback goes on: nothing dropped");
    }
    {
        // Again and again, at all moments, up and down.
        int wrong = 0, early = 0;
        std::string what;
        uint32_t kept = 0, dropped = 0;
        std::mt19937 random(3);
        for (int round = 0; round < 12; round++) {
            Fixture fixture;
            Track track(fixture);
            Shown shown;
            begin(fixture, track, shown);
            const Clip* clips[] = { &large, &small };
            for (int i = 0; i < 4; i++) {
                const int64_t now = fixture.clock->time();
                // The next group that begins at least one frame later.
                const size_t first = ((now + 40000 - 80000) / 400000 + 1) * 10;
                track.append(*clips[(i + round) % 2], first, 75);
                track.flushReplaced();
                if (random() % 2)
                    playOn(fixture, nullptr, *fixture.sourceTime + random() % 60000, shown);
                track.enqueueFrom(fixture.clock->time());
                playOn(fixture, &track, *fixture.sourceTime + 200000 + random() % 300000, shown);
            }
            auto statistics = fixture.decoder->statistics();
            kept += statistics.kept;
            dropped += statistics.dropped;
            for (size_t i = 1; i < shown.times.size(); i++)
                wrong += shown.times[i] <= shown.times[i - 1];
            const auto missing = (shown.times.back() - shown.times.front()) / 40000 + 1 - static_cast<int64_t>(shown.times.size());
            early += missing != statistics.dropped;
            if (missing != statistics.dropped)
                what += " " + std::to_string(missing) + "/" + std::to_string(statistics.dropped);
            wrong += shown.mostWaiting > 8;
        }
        check(!wrong && !early && kept > 100, "48 switches at random moments: " + std::to_string(kept) + " frames kept, " + std::to_string(dropped) + " missed and counted, none twice or backwards" + what);
    }
}

void testReconfiguration()
{
    Clip small = load("colours-601.mp4"), large = load("colours-709.mp4"), other = load("colours-vp9.webm");
    Fixture fixture;
    std::vector<std::shared_ptr<const Frame>> frames;
    const Clip* clips[] = { &small, &large, &other, &small };
    for (int part = 0; part < 4; part++) {
        auto more = fixture.play(*clips[part], part * 4000000ll, part == 3);
        // Without finish(), the frames the decoder holds back come out with the next part.
        frames.insert(frames.end(), more.begin(), more.end());
    }
    bool right = frames.size() == 300;
    for (size_t i = 0; right && i < frames.size(); i++)
        right = frames[i]->data->width == clips[i / 75]->parameters->width && isColour(frames[i], i % 75 / 25);
    check(right, "H.264 320x240, 640x360, VP9, back: " + std::to_string(frames.size()) + " frames of the right size and colour " + fixture.decoder->errorMessage());
}

void testLate()
{
    Clip clip = load("colours-601.mp4"); // sync frames every 400 ms
    {
        // Playback is always 60 ms ahead of the frame being decoded: too late to show, but not to decode.
        Fixture fixture;
        fixture.clock->setRunning(true);
        for (size_t i = 0; i < 20; i++)
            fixture.decoder->enqueue(packet(clip, i));
        *fixture.sourceTime = 5000000;
        for (size_t i = 20; i < 60; i++)
            fixture.decoder->enqueue(packet(clip, i));
        fixture.decoder->finish();
        check(fixture.waitFor(Event::Drained), "drained");
        auto statistics = fixture.decoder->statistics();
        check(statistics.total == 60, "all 60 frames are counted: " + std::to_string(statistics.total));
        check(statistics.dropped >= 50 && statistics.queued + statistics.dropped == 60, "5 s behind: " + std::to_string(statistics.dropped) + " dropped, " + std::to_string(statistics.queued) + " queued, "
            + std::to_string(statistics.decoded) + " decoded");
        check(statistics.queued >= 1, "a frame comes out all the same");
    }
    {
        Fixture fixture;
        fixture.clock->setTime(700000);
        fixture.play(clip);
        check(!fixture.decoder->statistics().dropped, "a stopped clock makes nothing late");
    }
    {
        // Frames that wait and are passed by.
        Fixture fixture;
        for (size_t i = 0; i < 20; i++)
            fixture.decoder->enqueue(packet(clip, i));
        while (fixture.decoder->statistics().waitingFrames < 4)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto first = fixture.decoder->nextFrame()->presentationTime;
        check(!fixture.decoder->takeFrame(first - 1, false), "no frame before the first one's time");
        auto frame = fixture.decoder->takeFrame(first - 1, true);
        check(frame && frame->presentationTime == first, "but it can be had as the next");
        while (fixture.decoder->statistics().waitingFrames < 4)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        frame = fixture.decoder->takeFrame(first + 130000, false);
        check(frame && frame->presentationTime == first + 120000 && fixture.decoder->statistics().dropped == 2, "the last frame that has begun; the 2 before it count as dropped");
    }
}

/** @brief An owner that refills only when asked to, and one that has too little data for a frame. */
void testEvents()
{
    Clip clip = load("colours-601.mp4");
    {
        Fixture fixture;
        size_t next = 0;
        int asked = 0, taken = 0;
        while (taken < 600) {
            while (fixture.decoder->accepts()) {
                fixture.decoder->enqueue(packet(clip, next % 75, next / 75 * 3000000ll));
                next++;
            }
            fixture.decoder->requestInput();
            asked++;
            // Taking frames as fast as they come, until asked.
            for (int waited = 0; fixture.count(Event::NeedsInput) < asked && waited < 5000;) {
                if (auto next = fixture.decoder->nextFrame()) {
                    fixture.decoder->takeFrame(next->presentationTime, false);
                    taken++;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    waited++;
                }
            }
            if (fixture.count(Event::NeedsInput) < asked)
                break;
        }
        check(taken >= 600, "refilled only on NeedsInput: " + std::to_string(taken) + " frames, asked " + std::to_string(asked) + " times");
        fixture.decoder->flush();
        fixture.decoder->requestInput();
        check(fixture.count(Event::NeedsInput) == asked + 1, "an empty queue asks at once");
    }
    {
        Fixture fixture;
        check(fixture.decoder->isIdle() && !fixture.decoder->hasInput(), "idle and without input at first");
        fixture.decoder->finish();
        check(fixture.decoder->hasInput() && fixture.waitFor(Event::Drained), "finish() alone counts as input, and drains");
        fixture.decoder->flush();
        check(!fixture.decoder->hasInput(), "none after flush()");
        const int drained = fixture.count(Event::Drained), idle = fixture.count(Event::Idle);
        fixture.decoder->enqueue(packet(clip, 0));
        check(fixture.decoder->hasInput() && fixture.waitFor(Event::Idle, idle + 1), "one packet, whatever the decoder holds back: Idle or a frame");
        for (size_t i = 1; i < 10; i++)
            fixture.decoder->enqueue(packet(clip, i));
        fixture.decoder->finish();
        while (!fixture.decoder->nextFrame())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(!fixture.decoder->isIdle(), "not idle while a frame waits");
        while (fixture.count(Event::Drained) == drained) {
            fixture.decoder->takeFrame(INT64_MAX / 2, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        fixture.decoder->takeFrame(INT64_MAX / 2, false);
        const int idleBefore = fixture.count(Event::Idle);
        check(fixture.decoder->isIdle() || fixture.waitFor(Event::Idle, idleBefore + 1), "idle again after the last one");
    }
}

void testLimits()
{
    Clip clip = load("colours-601.mp4");
    {
        Fixture fixture;
        size_t accepted = 0, mostQueued = 0;
        for (int i = 0; i < 100000; i++) {
            if (fixture.decoder->accepts()) {
                fixture.decoder->enqueue(packet(clip, accepted % clip.samples.size(), accepted / clip.samples.size() * 3000000ll));
                accepted++;
            }
            mostQueued = std::max(mostQueued, fixture.decoder->statistics().queuedPackets);
        }
        auto statistics = fixture.decoder->statistics();
        check(mostQueued <= 25 && accepted < 60, "nothing is taken: at most " + std::to_string(mostQueued) + " packets (1 s) queued, " + std::to_string(accepted) + " accepted in all");
        check(statistics.waitingFrames == 8, "8 frames wait: " + std::to_string(statistics.waitingFrames));
        fixture.decoder->requestInput();
        int asked = fixture.count(Event::NeedsInput);
        for (int i = 0; i < 20; i++) {
            while (!fixture.decoder->nextFrame())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            fixture.decoder->takeFrame(fixture.decoder->nextFrame()->presentationTime, false);
        }
        check(fixture.waitFor(Event::NeedsInput, asked + 1), "asks for input when half empty");
        while (fixture.decoder->statistics().waitingFrames < 2)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto held = fixture.decoder->takeFrame(INT64_MAX / 2, true);
        fixture.decoder.reset();
        bool isWhole = held && isColour(held, (held->presentationTime - clip.samples[0].presentationTime) % 3000000 / 1000000);
        check(isWhole, "a frame outlives the decoder");
    }
    {
        // Frames that are held outside do not keep the decoder from making more.
        Clip large = load("colours-709.mp4");
        Fixture fixture;
        std::vector<std::shared_ptr<const Frame>> all;
        for (int64_t i = 0; i < 4; i++) {
            auto more = fixture.play(large, i * 3000000);
            all.insert(all.end(), more.begin(), more.end());
        }
        check(all.size() == 300, "300 frames held at once: " + std::to_string(all.size()));
    }
}

/** @brief Whether nothing but the weak reference is left of a frame, soon. */
bool isFreed(const std::weak_ptr<const Frame>& frame)
{
    for (int i = 0; i < 5000 && !frame.expired(); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return frame.expired();
}

void testTeardown()
{
    Clip clip = load("colours-709.mp4");
    std::mt19937 random(2);
    double longest = 0;
    bool freed = true;
    for (int i = 0; i < 100; i++) {
        Fixture fixture;
        for (size_t j = 0; j < 25; j++)
            fixture.decoder->enqueue(packet(clip, j));
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 5000));
        std::weak_ptr<const Frame> waiting = fixture.decoder->nextFrame();
        auto start = std::chrono::steady_clock::now();
        fixture.decoder.reset();
        longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        freed = freed && isFreed(waiting);
    }
    check(freed, "100 decoders destroyed at random moments: waiting frames freed");
    printf("  destructor at most %.2f ms\n", longest);
}

void testConverter()
{
    Fixture fixture;
    auto frames = fixture.play(load("colours-601.mp4"));
    auto large = Fixture().play(load("colours-709.mp4"));
    if (frames.size() != 75 || large.size() != 75) {
        check(false, "decoding");
        return;
    }
    mostBitmaps = liveBitmaps.load();
    const int before = liveBitmaps;
    {
        // As the presenter does: one on screen, the next one prepared.
        Conversion conversion;
        std::shared_ptr<Converter::Bitmap> screen;
        bool right = true;
        for (int i = 0; i < 300; i++) {
            auto& clip = i / 50 % 2 ? large : frames;
            auto next = conversion.convert(clip[i % 75]);
            right = right && next && isColour(*next, clip[0]->data->width, clip[0]->data->height, i % 75 / 25);
            screen = std::move(next);
        }
        check(right, "300 frames of two sizes, in turns");
        check(mostBitmaps - before <= 3, "bitmaps: at most " + std::to_string(mostBitmaps - before));

        // A request replaces the one before, and cancel() all of them. A result that was on its way has its own number.
        std::mt19937 random(4);
        int right2 = 0, wrong = 0;
        for (int i = 0; i < 400; i++) {
            const int second = i % 3;
            auto number = conversion.converter->convert(frames[(second + 1) % 3 * 25]);
            std::this_thread::sleep_for(std::chrono::microseconds(random() % 300));
            if (i % 2)
                conversion.converter->cancel();
            auto wanted = conversion.converter->convert(frames[second * 25]);
            auto result = conversion.wait(wanted);
            if (wanted != number && result && *result && isColour(**result, 320, 240, second))
                right2++;
            else
                wrong++;
            conversion.forgetResults();
        }
        check(!wrong, "400 replaced or cancelled requests: " + std::to_string(right2) + " times the right picture");
        conversion.converter->convert(frames[0]);
        conversion.converter->cancel();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        conversion.forgetResults();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        check(!conversion.results(), "nothing comes after cancel()");
        check(mostBitmaps - before <= 3, "bitmaps: at most " + std::to_string(mostBitmaps - before));

        // An owner that gives nothing back: the thread waits, and goes on when it does.
        std::vector<std::shared_ptr<Converter::Bitmap>> held;
        screen = nullptr;
        for (int i = 0; i < 3; i++)
            held.push_back(conversion.convert(frames[i]));
        auto number = conversion.converter->convert(frames[30]);
        check(!conversion.wait(number, 100), "a fourth bitmap has to wait");
        held.pop_back();
        auto fourth = conversion.wait(number).value_or(nullptr);
        check(fourth && isColour(*fourth, 320, 240, 1) && mostBitmaps - before <= 3, "it comes when one was given back");
        conversion.converter->convert(frames[31]); // Waits when the converter goes away.
        conversion.converter.reset();
        check(isColour(*fourth, 320, 240, 1), "a bitmap outlives the converter");
    }
    {
        std::mt19937 random(5);
        std::vector<std::weak_ptr<const Frame>> given;
        for (int i = 0; i < 200; i++) {
            Conversion conversion;
            auto frame = std::make_shared<Frame>();
            frame->data.reset(av_frame_clone(large[i % 75]->data.get()));
            frame->colorMatrix = AVCOL_SPC_BT709;
            given.push_back(frame);
            conversion.converter->convert(std::move(frame));
            std::this_thread::sleep_for(std::chrono::microseconds(random() % 1000));
        }
        check(std::all_of(given.begin(), given.end(), isFreed), "200 converters destroyed at random moments: frames freed");
    }
    for (int i = 0; i < 5000 && liveBitmaps != before; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(liveBitmaps == before, "all bitmaps are freed: " + std::to_string(liveBitmaps - before) + " left");

    auto withFormat = [&](int format) {
        auto frame = std::make_shared<Frame>();
        AVFrame* data = av_frame_clone(frames[0]->data.get());
        data->format = format;
        frame->data.reset(data);
        frame->colorMatrix = AVCOL_SPC_BT709;
        return Conversion().convert(frame);
    };
    check(!withFormat(AV_PIX_FMT_VAAPI) && !withFormat(AV_PIX_FMT_NONE), "a hardware format and none at all fail");
    check(!Conversion([](int, int) { return nullptr; }).convert(frames[0]), "no memory for a bitmap: fails");
}

void testBadData()
{
    Clip clip = load("colours-601.mp4");
    std::mt19937 random(3);
    auto damaged = [&](size_t index) {
        auto item = packet(clip, index);
        std::unique_ptr<AVPacket, Decoder::PacketDeleter> bad(av_packet_alloc());
        av_new_packet(bad.get(), item.data->size);
        for (int i = 0; i < bad->size; i++)
            bad->data[i] = random();
        item.data = std::move(bad);
        return item;
    };
    {
        Fixture fixture;
        for (size_t i = 0; i < 60; i++) {
            while (!fixture.decoder->accepts() && !fixture.count(Event::Failed))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            fixture.decoder->enqueue(damaged(i % 50));
        }
        fixture.decoder->finish();
        check(fixture.waitFor(Event::Failed), "only garbage: fails (" + fixture.decoder->errorMessage() + ")");
        check(!fixture.decoder->accepts() && fixture.count(Event::Failed) == 1, "once, and accepts nothing more");
    }
    {
        Fixture fixture;
        size_t shown = 0;
        for (size_t i = 0; i < 75 && !fixture.count(Event::Failed); i++) {
            while (!fixture.decoder->accepts()) {
                if (fixture.decoder->nextFrame())
                    shown += !!fixture.decoder->takeFrame(fixture.decoder->nextFrame()->presentationTime, false);
            }
            fixture.decoder->enqueue(i % 10 == 5 ? damaged(i) : packet(clip, i));
        }
        fixture.decoder->finish();
        while (!fixture.count(Event::Drained) && !fixture.count(Event::Failed)) {
            if (fixture.decoder->nextFrame())
                shown += !!fixture.decoder->takeFrame(fixture.decoder->nextFrame()->presentationTime, false);
        }
        shown += fixture.decoder->statistics().waitingFrames;
        check(!fixture.count(Event::Failed) && shown >= 50 && fixture.decoder->statistics().corrupted, "every tenth packet is garbage: " + std::to_string(shown) + " frames shown, "
            + std::to_string(fixture.decoder->statistics().corrupted) + " counted as corrupted");
    }
    {
        Clip huge = load("huge.mp4");
            Fixture fixture;
        fixture.play(huge);
        check(fixture.waitFor(Event::Failed) && !fixture.decoder->statistics().decoded, "5120x2880: fails without a frame (" + fixture.decoder->errorMessage() + ")");
    }
    auto withParameters = [&](const char* what, auto change) {
        AVCodecParameters* parameters = avcodec_parameters_alloc();
        avcodec_parameters_copy(parameters, clip.parameters.get());
        change(*parameters);
        Clip changed = clip;
        changed.parameters = { parameters, [](const AVCodecParameters* p) {
            auto* parameters = const_cast<AVCodecParameters*>(p);
            avcodec_parameters_free(&parameters);
        } };
        Fixture fixture;
        auto frames = fixture.play(changed);
        check(fixture.count(Event::Failed) == 1 || frames.size() == 75, std::string(what) + ": " + (fixture.count(Event::Failed) ? "fails (" + fixture.decoder->errorMessage() + ")" : "plays"));
    };
    withParameters("random extradata", [&](auto& parameters) {
        for (int i = 0; i < parameters.extradata_size; i++)
            parameters.extradata[i] = random();
    });
    withParameters("no extradata", [](auto& parameters) { parameters.extradata_size = 0; });
    withParameters("negative size", [](auto& parameters) { parameters.width = -5; });
    withParameters("wrong size in the container", [](auto& parameters) { parameters.width = 100000; parameters.height = 100000; });
    withParameters("wrong codec", [](auto& parameters) { parameters.codec_id = AV_CODEC_ID_VP9; });
    withParameters("no such decoder", [](auto& parameters) { parameters.codec_id = AV_CODEC_ID_NONE; });
    // Damaged streams: whatever happens, it ends, with frames or a failure.
    bool ended = true;
    size_t frames = 0;
    int failed = 0;
    const char* files[] = { "colours-601.mp4", "colours-vp9.webm", "colours-vp8.webm", "colours-10bit.webm" };
    for (int round = 0; round < 60; round++) {
        Clip damagedClip = load(files[round % 4]);
        for (auto& sample : damagedClip.samples) {
            if (random() % 3)
                continue;
            std::shared_ptr<AVPacket> copy(av_packet_clone(sample.packet.get()), [](AVPacket* p) { av_packet_free(&p); });
            av_packet_make_writable(copy.get());
            for (int i = 1 + random() % 5; i && copy->size; i--)
                copy->data[random() % copy->size] = random();
            if (!(random() % 4) && copy->size > 4)
                av_shrink_packet(copy.get(), 1 + random() % (copy->size - 1));
            sample.packet = copy;
        }
        Fixture fixture;
        frames += fixture.play(damagedClip).size();
        failed += fixture.count(Event::Failed);
        ended = ended && (fixture.count(Event::Failed) || fixture.count(Event::Drained));
    }
    check(ended, "60 damaged streams: all end; " + std::to_string(frames) + " frames, " + std::to_string(failed) + " failures");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
        return 2;
    fixtures = argv[1];
    av_log_set_level(AV_LOG_QUIET);
    const std::pair<const char*, void (*)()> tests[] = { { "clock", testClock }, { "stall", testStall }, { "smooth-limits", testSmoothLimits }, { "paint-counter", testPaintCounter }, { "colours", testColours }, { "flush", testFlush }, { "replaced", testReplaced }, { "reconfiguration", testReconfiguration },
        { "late", testLate }, { "events", testEvents }, { "limits", testLimits }, { "teardown", testTeardown }, { "converter", testConverter }, { "bad-data", testBadData } };
    int failed = 0;
    for (auto& [name, test] : tests) {
        if (argc > 2 && strcmp(argv[2], name))
            continue;
        printf("== %s\n", name);
        failures = 0;
        test();
        printf("%s\n", failures ? "FAILED" : "PASSED");
        failed += !!failures;
        fflush(stdout);
    }
    return failed;
}
