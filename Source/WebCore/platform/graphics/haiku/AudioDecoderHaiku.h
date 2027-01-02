/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "AudioRingHaiku.h"
#include "SampleEncryptionHaiku.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

struct AVCodecParameters;
struct AVPacket;

namespace WebCore {

class SampleDecryptorHaiku;

/**
 * @brief Decodes one audio track with libavcodec into an AudioRingHaiku, on a thread of its own.
 *
 * Threads, ownership and the packet queue are those of VideoDecoderHaiku: the owner (the main thread) enqueues coded frames
 * in decode order and never waits; all shared state is in State under a lock that is only held to move entries in and out
 * of the queue; the libavcodec and libswresample contexts belong to the decoder thread; the destructor does not wait for it.
 *
 * What comes out: stereo float at the rate of the first frame ever decoded. Later frames of another rate, format or channel
 * count are converted, so that the output need not change; more than two channels are mixed down, one goes to both.
 *
 * Where a frame belongs: at its MediaSample's time, to the sample. The first frame after flush() starts at the time given
 * there: what is before it is cut, what is missing is silence. After that the frames simply follow one another while their
 * times agree to timestampTolerance (containers round them); if they do not, the gap is filled with silence or the overlap is
 * cut. What the container says is encoder delay or padding is cut by libavcodec, in the middle of the stream too.
 *
 * Speed: at another speed than 1 the samples go through AudioTempoHaiku on their way into the ring; everything before that
 * counts in frames of media. A new speed begins with a flush, like a new start time.
 *
 * Limits: accepts() is false once a second or 200 coded frames are queued; decoded audio waits in the ring, which holds half
 * a second. Sample rates outside 4 to 192 kHz, more than 8 channels, frames of more than maximumFrameSamples and more than a
 * MiB of extradata are refused before anything is allocated for them.
 *
 * Encrypted packets are decrypted as by VideoDecoderHaiku. While the thread waits for a key, isIdle() is false.
 *
 * Bad data is counted and skipped; the rule for giving up is the video decoder's.
 *
 * Only uses FFmpeg and the C++ standard library, for Tools/haiku-tests/mse/audio-test.
 */
class AudioDecoderHaiku {
public:
    static constexpr size_t maximumQueuedPackets = 200;
    static constexpr int64_t maximumQueuedDuration = 1000000;
    static constexpr int minimumRate = 4000;
    static constexpr int maximumRate = 192000;
    static constexpr int maximumChannels = 8;
    static constexpr int maximumFrameSamples = 65536;
    static constexpr unsigned maximumConsecutiveErrors = 10;
    static constexpr unsigned maximumPacketsWithoutFrame = 150;
    static constexpr int64_t timestampTolerance = 10000;

    struct PacketDeleter {
        void operator()(AVPacket*) const;
    };

    struct Packet {
        std::unique_ptr<AVPacket, PacketDeleter> data;
        std::shared_ptr<const AVCodecParameters> parameters; /**< Of its track; may change from packet to packet. */
        int64_t presentationTime { 0 }; /**< Microseconds. */
        int64_t duration { 0 };
        std::shared_ptr<const SampleEncryptionHaiku> encryption { }; /**< Null for a clear one. */
    };

    enum class Event : uint8_t {
        NeedsInput, /**< Asked for with requestInput(). */
        KeyWaitChanged, /**< keyWaitTime() did. */
        Failed,
    };
    /** @brief As VideoDecoderHaiku::EventHandler. */
    using EventHandler = std::function<void(Event)>;

    struct Statistics {
        uint32_t decoded { 0 }; /**< Frames of the codec. */
        uint32_t corrupted { 0 };
        uint64_t silence { 0 }; /**< Samples per channel put in for gaps. */
        uint64_t cut { 0 }; /**< Samples per channel cut as overlaps, or before the start. */
        size_t queuedPackets { 0 };
    };

    AudioDecoderHaiku(std::shared_ptr<AudioRingHaiku>, EventHandler&&);
    ~AudioDecoderHaiku();
    AudioDecoderHaiku(const AudioDecoderHaiku&) = delete;
    AudioDecoderHaiku& operator=(const AudioDecoderHaiku&) = delete;

    /** @brief What encrypted packets are decrypted with from now on; null if there is nothing any more. */
    void setDecryptor(std::shared_ptr<SampleDecryptorHaiku>);
    /** @brief The presentation time of the packet that waits for its key, if one does. */
    std::optional<int64_t> keyWaitTime() const;

    bool accepts() const;
    void requestInput();
    void enqueue(Packet&&);
    /** @brief No packets follow: write what the decoder still holds and mark the ring complete. */
    void finish();
    /** @brief Forgets the queue and the ring's content. What is decoded from now on begins at @a startTime. */
    void flush(int64_t startTime);
    /** @brief As above, and what follows is made to be played at that speed, within AudioTempoHaiku's limits. */
    void flush(int64_t startTime, double speed, bool preservesPitch);
    /** @brief Whether something reads from the ring. If not, the thread sleeps while it is full, rather than look now and then. */
    void setIsBeingRead(bool);
    /** @brief Nothing is queued or being decoded: no more audio comes without more packets. */
    bool isIdle() const;

    Statistics statistics() const;
    std::string errorMessage() const;

private:
    struct State;
    class Worker;
    static void* threadMain(void*);
    void flush(int64_t startTime, std::optional<double> speed, bool preservesPitch);

    std::shared_ptr<State> m_state;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
