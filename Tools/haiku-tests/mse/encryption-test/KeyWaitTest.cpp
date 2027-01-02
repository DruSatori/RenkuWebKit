/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Host test of how VideoDecoderHaiku, AudioDecoderHaiku and AudioRendererHaiku wait for keys (PacketDecryptionHaiku). See
// run-key-wait.sh, which also builds it with ThreadSanitizer. KeyWaitTest FIXTURES, those of make-fixtures.sh.

#include "config.h"
#include "AudioRendererHaiku.h"
#include "ClearKeyDecryptorHaiku.h"
#include "MediaSourceDemuxerHaiku.h"
#include "VideoDecoderHaiku.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/mathematics.h>
}

using namespace WebCore;
using Demuxer = MediaSourceDemuxerHaiku;
using Bytes = std::vector<uint8_t>;
using Keys = std::vector<std::pair<Bytes, Bytes>>;

namespace {

std::string fixtures;
int failures = 0;

void check(bool condition, const std::string& what)
{
    printf("  %s: %s\n", condition ? "ok" : "FAIL", what.c_str());
    failures += !condition;
}

void sleepFor(int milliseconds) { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }

template<typename Condition> bool until(Condition condition, int milliseconds = 20000)
{
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds); std::chrono::steady_clock::now() < end; sleepFor(1)) {
        if (condition())
            return true;
    }
    return condition();
}

/** @brief The key of period @a index in the fixtures with a rotation; 0 is that of all others. */
Keys keyOf(int index)
{
    Bytes id { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
    Bytes key { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10 };
    std::rotate(id.begin(), id.begin() + index, id.end());
    std::rotate(key.begin(), key.begin() + index, key.end());
    return { { id, key } };
}

struct Clip final : Demuxer::Client {
    explicit Clip(const std::string& name)
    {
        std::ifstream file(fixtures + "/" + name, std::ios::binary);
        const Bytes data { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        Demuxer demuxer(name.ends_with(".webm") ? Demuxer::Container::WebM : Demuxer::Container::Mp4);
        if (!demuxer.append(data, *this) || samples.empty()) {
            fprintf(stderr, "cannot demux %s\n", name.c_str());
            exit(2);
        }
    }
    void demuxerDidParseInitializationSegment(Demuxer::InitializationSegment&&) final { }
    void demuxerDidParseSample(Demuxer::Sample&& sample) final { samples.push_back(std::move(sample)); }

    template<typename Decoder> typename Decoder::Packet packet(size_t index) const
    {
        auto& sample = samples[index];
        auto time = [&](int64_t value) { return av_rescale(value, 1000000ll * sample.timeBase.numerator, sample.timeBase.denominator); };
        typename Decoder::Packet packet;
        packet.data.reset(av_packet_clone(sample.packet.get()));
        packet.parameters = sample.parameters;
        packet.presentationTime = time(sample.presentationTime);
        packet.duration = time(sample.duration);
        packet.encryption = sample.encryption;
        if constexpr (requires { packet.isSync; })
            packet.isSync = sample.isSync;
        return packet;
    }

    std::vector<Demuxer::Sample> samples;
};

/** @brief Answers from another thread and after a while, as one would that asks another process; or never. */
class SlowDecryptor final : public SampleDecryptorHaiku {
public:
    explicit SlowDecryptor(bool answers = true)
        : m_answers(answers)
    {
    }
    ~SlowDecryptor()
    {
        for (auto& thread : m_threads)
            thread.join();
    }
    void decrypt(PacketPtr&& packet, std::shared_ptr<const SampleEncryptionHaiku> encryption, Callback&& callback) final
    {
        calls++;
        if (!m_answers)
            return;
        std::lock_guard locker { m_lock };
        m_threads.emplace_back([this, packet = std::make_shared<PacketPtr>(std::move(packet)), encryption, callback = std::move(callback)]() mutable {
            sleepFor(2);
            clearKey.decrypt(std::move(*packet), encryption, std::move(callback));
        });
    }
    void addObserver(std::weak_ptr<Observer> observer) final { clearKey.addObserver(std::move(observer)); }

    ClearKeyDecryptorHaiku clearKey;
    std::atomic<int> calls { 0 };

private:
    const bool m_answers;
    std::mutex m_lock;
    std::vector<std::thread> m_threads;
};

/** @brief A video decoder whose frames are taken as they come, and what they look like. */
class Video {
public:
    Video()
        : m_events(std::make_shared<Events>())
        , decoder(std::make_unique<VideoDecoderHaiku>(std::make_shared<MediaClockHaiku>(), [events = m_events](auto event) {
            std::lock_guard locker { events->lock };
            events->counts[event]++;
        }))
    {
    }

    int count(VideoDecoderHaiku::Event event)
    {
        std::lock_guard locker { m_events->lock };
        return m_events->counts[event];
    }

    /** @brief Enqueues the rest of the clip and takes frames until @a condition. */
    template<typename Condition> bool play(const Clip& clip, Condition condition, int milliseconds = 20000)
    {
        return until([&] {
            while (next < clip.samples.size() && decoder->accepts())
                decoder->enqueue(clip.packet<VideoDecoderHaiku>(next++));
            if (next == clip.samples.size() && !isFinished) {
                decoder->finish();
                isFinished = true;
            }
            while (auto frame = decoder->nextFrame()) {
                decoder->takeFrame(frame->presentationTime, false);
                uint64_t hash = 14695981039346656037ull;
                for (int y = 0; y < frame->data->height; y++) {
                    for (int x = 0; x < frame->data->width; x++)
                        hash = (hash ^ frame->data->data[0][y * ptrdiff_t(frame->data->linesize[0]) + x]) * 1099511628211ull;
                }
                pictures[frame->presentationTime] = hash;
            }
            return condition();
        }, milliseconds);
    }

    std::map<int64_t, uint64_t> pictures; // By presentation time.
    size_t next { 0 };
    bool isFinished { false };

private:
    struct Events {
        std::mutex lock;
        std::map<VideoDecoderHaiku::Event, int> counts;
    };
    std::shared_ptr<Events> m_events;

public:
    std::unique_ptr<VideoDecoderHaiku> decoder;
};
using Event = VideoDecoderHaiku::Event;

std::map<int64_t, uint64_t> picturesOf(const Clip& clip)
{
    Video video;
    video.play(clip, [&] { return video.count(Event::Drained) > 0; });
    return video.pictures;
}

void testVideo()
{
    const auto expected = picturesOf(Clip("avc-clear.mp4"));
    check(expected.size() == 100, "the clear clip has 100 pictures");
    const Clip lead("avc-lead.mp4");
    const int64_t start = expected.begin()->first;
    {
        Video video;
        check(video.play(lead, [&] { return video.decoder->keyWaitTime().has_value() && video.pictures.size() == 50; }), "without a decryptor: the 50 clear pictures, also those the decoder held back: " + std::to_string(video.pictures.size()));
        check(video.decoder->keyWaitTime().value_or(-1) - start == 2000000, "it waits for the key of the picture at 2 s");
        check(!video.decoder->isIdle() && video.count(Event::KeyWaitChanged) == 1, "not idle, one event");
        auto decryptor = std::make_shared<ClearKeyDecryptorHaiku>();
        video.decoder->setDecryptor(decryptor);
        decryptor->setKeys(keyOf(3));
        check(!video.play(lead, [&] { return video.pictures.size() > 50; }, 1500) && video.decoder->keyWaitTime() && video.count(Event::KeyWaitChanged) == 1, "with a decryptor that has only another key: still waits, no more events");
        decryptor->setKeys(keyOf(0));
        check(video.play(lead, [&] { return video.count(Event::Drained) > 0; }) && video.pictures == expected, "the key comes: all pictures are those of the clear clip");
        auto statistics = video.decoder->statistics();
        check(!statistics.dropped && !statistics.corrupted && !video.decoder->keyWaitTime() && video.count(Event::KeyWaitChanged) == 2, "none dropped or corrupted, does not wait any more");
    }
    for (const char* name : { "avc-rotation.mp4", "av1-rotation.mp4" }) {
        const auto clear = picturesOf(Clip(std::string(name).substr(0, 3) + "-clear.mp4"));
        const Clip clip(name);
        Video video;
        auto decryptor = std::make_shared<ClearKeyDecryptorHaiku>();
        video.decoder->setDecryptor(decryptor);
        Keys keys;
        int waits = 0;
        for (int i = 0; i < 6 && !video.count(Event::Drained); i++) {
            video.play(clip, [&] { return video.count(Event::Drained) > 0 || video.decoder->keyWaitTime(); });
            if (!video.decoder->keyWaitTime())
                break;
            waits++;
            keys.push_back(keyOf(i)[0]);
            decryptor->setKeys(keys);
            until([&] { return !video.decoder->keyWaitTime(); });
        }
        check(waits >= 3 && video.play(clip, [&] { return video.count(Event::Drained) > 0; }) && video.pictures == clear, std::string(name) + ": " + std::to_string(waits) + " keys, each comes when it is missed");
    }
    {
        // A key goes: what was decoded stays, the next one waits.
        Video video;
        auto decryptor = std::make_shared<ClearKeyDecryptorHaiku>();
        decryptor->setKeys(keyOf(0));
        video.decoder->setDecryptor(decryptor);
        const Clip clip("avc-cenc.mp4");
        video.play(clip, [&] { return video.pictures.size() >= 30; });
        video.decoder->setDecryptor(nullptr);
        check(video.play(clip, [&] { return video.decoder->keyWaitTime().has_value(); }) && !video.count(Event::Drained), "the decryptor is taken away while playing: waits, after " + std::to_string(video.pictures.size()) + " pictures");
        auto other = std::make_shared<ClearKeyDecryptorHaiku>();
        other->setKeys(keyOf(0));
        video.decoder->setDecryptor(other);
        check(video.play(clip, [&] { return video.count(Event::Drained) > 0; }) && video.pictures == expected, "another one goes on exactly there");
    }
    {
        // A seek while it waits: to the clear part, and back.
        Video video;
        video.play(lead, [&] { return video.decoder->keyWaitTime().has_value(); });
        video.decoder->flush();
        check(until([&] { return !video.decoder->keyWaitTime(); }), "flush() ends the waiting");
        video.next = 0;
        video.isFinished = false;
        video.pictures.clear();
        check(video.play(lead, [&] { return video.decoder->keyWaitTime() && video.pictures.size() == 50; }), "from the beginning again, up to the same place");
        video.decoder->flush();
        video.next = 50;
        check(video.play(lead, [&] { return video.decoder->keyWaitTime().has_value(); }) && video.pictures.size() == 50, "into the encrypted part: waits without a picture");
    }
    {
        Video video;
        auto slow = std::make_shared<SlowDecryptor>();
        slow->clearKey.setKeys(keyOf(0));
        video.decoder->setDecryptor(slow);
        check(video.play(Clip("avc-cbcs.mp4"), [&] { return video.count(Event::Drained) > 0; }) && video.pictures == expected, "answers from another thread, later");
    }
    {
        auto silent = std::make_shared<SlowDecryptor>(false);
        {
            Video video;
            video.decoder->setDecryptor(silent);
            const Clip clip("avc-cenc.mp4");
            video.play(clip, [&] { return silent->calls == 1; });
            check(!video.decoder->keyWaitTime(), "an answer that does not come is no missing key");
            video.decoder->flush();
            video.next = 0;
            check(video.play(clip, [&] { return silent->calls == 2; }), "flush() ends that, too");
        }
        check(until([&] { return silent.use_count() == 1; }), "and so does the end of the decoder");
    }
    {
        // All parts are there, but they do not fit: as a damaged frame.
        Video video;
        auto decryptor = std::make_shared<ClearKeyDecryptorHaiku>();
        decryptor->setKeys(keyOf(0));
        video.decoder->setDecryptor(decryptor);
        const Clip clip("avc-cenc.mp4");
        for (int i = 0; i < 20; i++) {
            auto packet = clip.packet<VideoDecoderHaiku>(i);
            auto wrong = std::make_shared<SampleEncryptionHaiku>(*packet.encryption);
            wrong->subsamples = { { 1, 1 } };
            packet.encryption = wrong;
            video.decoder->enqueue(std::move(packet));
        }
        check(until([&] { return video.count(Event::Failed) == 1; }), "ten frames in a row that cannot be decrypted: " + video.decoder->errorMessage());
    }
}

void testAnyOrder()
{
    std::mt19937 random(5);
    const Clip clips[] { Clip("avc-lead.mp4"), Clip("avc-rotation.mp4"), Clip("avc-clear.mp4") };
    auto shared = std::make_shared<ClearKeyDecryptorHaiku>();
    std::atomic<bool> isDone { false };
    std::thread keys([&] {
        std::mt19937 random(6);
        while (!isDone) {
            Keys some;
            for (int i = 0; i < 5; i++) {
                if (random() % 2)
                    some.push_back(keyOf(i)[0]);
            }
            shared->setKeys(some);
            sleepFor(random() % 5);
        }
    });
    size_t pictures = 0;
    for (int round = 0; round < 60; round++) {
        Video video;
        auto& clip = clips[random() % 3];
        for (int step = 0; step < 8; step++) {
            switch (random() % 5) {
            case 0:
                video.decoder->setDecryptor(random() % 3 ? std::shared_ptr<SampleDecryptorHaiku>(shared) : nullptr);
                break;
            case 1:
                video.decoder->flush();
                video.next = random() % clip.samples.size();
                video.isFinished = false;
                break;
            case 2:
                video.decoder->flushReplaced([](int64_t) { return true; });
                video.next = video.next / 25 * 25;
                video.isFinished = false;
                break;
            default:
                video.play(clip, [] { return false; }, random() % 20);
            }
        }
        pictures += video.pictures.size();
    } // Each ends in some state or other.
    isDone = true;
    keys.join();
    check(pictures > 0, "60 decoders in any order of events, " + std::to_string(pictures) + " pictures");
}

/** @brief Asks for 10 ms of sound every 10 ms, on a thread of its own, and keeps it. */
class FakeOutput final : public AudioOutputHaiku {
public:
    struct Sound {
        std::mutex lock;
        std::vector<float> samples; // One channel, without leading and trailing silence of a buffer being left out.
    };
    FakeOutput(int rate, Fill&& fill, std::shared_ptr<Sound> sound)
        : m_rate(rate)
        , m_fill(std::move(fill))
        , m_sound(std::move(sound))
    {
    }
    ~FakeOutput() { stop(); }
    bool start() final
    {
        m_isRunning = true;
        m_thread = std::thread([this] {
            std::vector<float> buffer(m_rate / 100 * 2);
            auto next = std::chrono::steady_clock::now();
            while (m_isRunning) {
                m_fill(buffer.data(), buffer.size() / 2);
                {
                    std::lock_guard locker { m_sound->lock };
                    for (size_t i = 0; i < buffer.size(); i += 2)
                        m_sound->samples.push_back(buffer[i]);
                }
                std::this_thread::sleep_until(next += std::chrono::milliseconds(10));
            }
        });
        return true;
    }
    void stop() final
    {
        m_isRunning = false;
        if (m_thread.joinable())
            m_thread.join();
    }
    int64_t latency() final { return 20000; }
    void willBeDestroyed() final { }

private:
    const int m_rate;
    const Fill m_fill;
    const std::shared_ptr<Sound> m_sound;
    std::atomic<bool> m_isRunning { false };
    std::thread m_thread;
};

void testAudio()
{
    const Clip lead("aac-lead.mp4"); // 4 s, encrypted from 2 s on
    auto clock = std::make_shared<MediaClockHaiku>();
    auto sound = std::make_shared<FakeOutput::Sound>();
    std::atomic<int> waits { 0 }, failed { 0 };
    AudioRendererHaiku renderer(clock, [sound](int rate, AudioOutputHaiku::Fill&& fill) { return std::make_unique<FakeOutput>(rate, std::move(fill), sound); }, [&](auto event) {
        waits += event == AudioRendererHaiku::Event::KeyWaitChanged;
        failed += event == AudioRendererHaiku::Event::Failed || event == AudioRendererHaiku::Event::OutputFailed;
    }, false);
    size_t next = 0;
    bool isFinished = false;
    auto feed = [&] {
        while (next < lead.samples.size() && renderer.decoder().accepts())
            renderer.decoder().enqueue(lead.packet<AudioDecoderHaiku>(next++));
        if (next == lead.samples.size() && !std::exchange(isFinished, true))
            renderer.decoder().finish();
    };
    renderer.setRunning(true);
    check(until([&] { feed(); return renderer.decoder().keyWaitTime() && clock->time() > 1900000; }), "the clear half is played, then it waits for the key at " + std::to_string(renderer.decoder().keyWaitTime().value_or(-1)));
    sleepFor(1500); // Three times as long as the renderer waits for anything else.
    const int64_t held = clock->time();
    sleepFor(1000);
    check(clock->time() == held && std::abs(held - renderer.decoder().keyWaitTime().value_or(0)) < 50000, "the clock is held at " + std::to_string(held) + ", for as long as it takes");
    check(waits == 1 && !failed, "one event");
    auto decryptor = std::make_shared<ClearKeyDecryptorHaiku>();
    renderer.decoder().setDecryptor(decryptor);
    decryptor->setKeys(keyOf(0));
    check(until([&] { feed(); return clock->time() > 3900000; }, 5000), "the key comes: it plays to the end");
    check(waits == 2 && !failed && !renderer.statistics().decoder.corrupted, "one more event, no bad frame");
    renderer.setRunning(false);
    sleepFor(100);
    // A tone of 440 Hz crosses zero 880 times a second; noise or holes would give other numbers.
    std::lock_guard locker { sound->lock };
    int crossings = 0;
    float previous = 0;
    for (float sample : sound->samples) {
        if (std::abs(sample) < 0.001)
            continue;
        crossings += previous && (sample > 0) != (previous > 0);
        previous = sample;
    }
    check(std::abs(crossings - 4 * 880) < 120, std::to_string(crossings) + " zero crossings, 4 s of 440 Hz have 3520");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    fixtures = argv[1];
    av_log_set_level(AV_LOG_QUIET);
    for (auto [name, test] : { std::pair { "video", testVideo }, { "any order", testAnyOrder }, { "audio", testAudio } }) {
        printf("== %s\n", name);
        test();
    }
    printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
