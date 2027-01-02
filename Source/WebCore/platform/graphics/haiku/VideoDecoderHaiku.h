/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "MediaClockHaiku.h"
#include "SampleEncryptionHaiku.h"
#include "VideoFrameHaiku.h"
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
 * @brief Decodes one video track with libavcodec, on a thread of its own.
 *
 * The owner (the main thread) enqueues coded frames in decode order and takes decoded ones, as they are, by presentation
 * time.
 *
 * Threads and ownership: all state is in State, shared by this object and the decoder thread, which holds nothing else.
 * libavcodec's context belongs to the decoder thread alone; what both use is under one lock, which is only ever held to
 * move entries in and out of the queues, never while decoding, allocating or calling out. So no function here waits for the decoder. The destructor tells the thread to end and does not wait for it either.
 *
 * Limits: accepts() is false once a second or 60 coded frames are queued. At most 8 decoded frames, and at most 64 MB of
 * them (but always one), wait to be taken; the thread stops until there is room. That is 8 frames of 1080p (about 3 MB
 * each in 8-bit 4:2:0) and 5 of 2160p. Frames that wait or are in use do not starve the decoder: libavcodec's software
 * decoders take their pictures from a pool that grows (avcodec_default_get_buffer2()). A hardware decoder's would not.
 * Larger frames than maximumPixels are refused, by libavcodec before it allocates.
 *
 * Which coded frame a decoded one belongs to: each packet goes in with a serial number as its pts, which libavcodec
 * hands out again with the frame, however it reorders them. The presentation time, duration and whether to show the frame
 * are looked up by that number, so they are those of the MediaSample (with timestampOffset), not the container's.
 *
 * Too slow: frames that are over when they come out of the decoder are not queued. More than 100 ms behind, frames nothing
 * depends on are not decoded; more than 1 s behind, decoding goes on at the next sync frame in the queue. One frame every
 * 250 ms is queued all the same, so that there is something to see. What is skipped counts as dropped.
 *
 * Replaced data: after flush() decoding has to begin again at the sync frame before the present, which can take longer than a
 * frame lasts. So flushReplaced() keeps the decoded frames that wait, if their data is still there. They are shown until the
 * first new frame comes that is not older than the last one taken; that one and those after it take the place of the kept
 * ones from its time on. So the time and the size of what is shown never go back and forth. New frames for times that were
 * shown already are dropped without counting: nobody missed them. Kept frames count for the limits like all others.
 *
 * Encrypted packets: the thread has each decrypted right before it is decoded (PacketDecryptionHaiku), and waits there as long as
 * its key is missing. What was decoded before can be taken meanwhile, and if the missing one is a sync frame, also what the
 * decoder had held back. isIdle() is false all the time.
 *
 * Bad data: a packet the decoder rejects or a frame of an impossible size is skipped and counted. After
 * maximumConsecutiveErrors of them without a good frame in between, if the decoder takes maximumPacketsWithoutFrame packets
 * without giving a frame, or if it cannot be opened, it fails: it reports Event::Failed once and does nothing any more.
 *
 * Only uses FFmpeg and the C++ standard library, so that it can be tested on the build host
 * (Tools/haiku-tests/mse/video-test), also with ThreadSanitizer.
 */
class VideoDecoderHaiku {
public:
    static constexpr size_t maximumQueuedPackets = 60;
    static constexpr int64_t maximumQueuedDuration = 1000000;
    static constexpr size_t maximumWaitingFrames = 8;
    static constexpr size_t maximumWaitingBytes = 64 * 1024 * 1024;
    static constexpr int maximumDimension = 8192;
    static constexpr int64_t maximumPixels = 4096 * 2304; // H.264 level 5.2
    static constexpr unsigned maximumConsecutiveErrors = 10;
    static constexpr unsigned maximumPacketsWithoutFrame = 150;

    struct PacketDeleter {
        void operator()(AVPacket*) const;
    };

    struct Packet {
        std::unique_ptr<AVPacket, PacketDeleter> data;
        std::shared_ptr<const AVCodecParameters> parameters; /**< Of its track; may change from packet to packet. */
        int64_t presentationTime { 0 }; /**< Microseconds. */
        int64_t duration { 0 };
        bool isSync { false };
        bool isDisplayable { true }; /**< False: only decoded because later frames depend on it. */
        std::shared_ptr<const SampleEncryptionHaiku> encryption { }; /**< Null for a clear one. */
    };

    enum class Event : uint8_t {
        FrameAvailable, /**< The first frame after a flush, or after there was none to take. */
        NeedsInput, /**< Asked for with requestInput(). */
        Drained, /**< Every frame before the end of the stream has come out. */
        Idle, /**< isIdle() became true. */
        KeyWaitChanged, /**< keyWaitTime() did. */
        Failed,
    };
    /** @brief Called without a lock, on the decoder thread or in the constructor or requestInput(). It may be called once
     * more after the decoder is gone. */
    using EventHandler = std::function<void(Event)>;

    struct Statistics {
        uint32_t total { 0 }; /**< Frames to show that were given to the decoder or skipped. */
        uint32_t dropped { 0 };
        uint32_t corrupted { 0 };
        size_t queuedPackets { 0 };
        size_t waitingFrames { 0 };
        int64_t decodeTime { 0 }; /**< Microseconds in all, for the frames below. */
        uint32_t decoded { 0 };
        uint32_t queued { 0 }; /**< Of the decoded ones: not dropped at once. */
        uint32_t kept { 0 }; /**< By flushReplaced(). */
    };

    VideoDecoderHaiku(std::shared_ptr<const MediaClockHaiku>, EventHandler&&);
    ~VideoDecoderHaiku();
    VideoDecoderHaiku(const VideoDecoderHaiku&) = delete;
    VideoDecoderHaiku& operator=(const VideoDecoderHaiku&) = delete;

    /** @brief What encrypted packets are decrypted with from now on; null if there is nothing any more. */
    void setDecryptor(std::shared_ptr<SampleDecryptorHaiku>);
    /** @brief The presentation time of the packet that waits for its key, if one does. Nothing after it in decoding order is decoded before. */
    std::optional<int64_t> keyWaitTime() const;

    bool accepts() const;
    /** @brief Asks for Event::NeedsInput once the packet queue is half empty, which may be at once. */
    void requestInput();
    void enqueue(Packet&&);
    /** @brief No packets follow: have the decoder give out the frames it still holds. */
    void finish();
    /** @brief Forgets all queued packets and waiting frames; nothing decoded from them appears any more. */
    void flush();
    /**
     * @brief As flush(), but for the same track, whose data was replaced around or after the present: keeps the waiting frames
     * for whose time (microseconds, in their middle) @a isStillThere, until new ones come. It is called without a lock.
     */
    void flushReplaced(const std::function<bool(int64_t)>& isStillThere);

    /**
     * @brief Takes the frame to show at @a time: the last one that has begun. Those before it count as dropped.
     * @param orNext if none has begun, take the next one all the same.
     * @return null if there is no such frame (yet); go on showing the previous one.
     */
    std::shared_ptr<const VideoFrameHaiku> takeFrame(int64_t time, bool orNext);
    /**
     * @brief No frame waits, and none will come without more packets.
     *
     * The decoder may still hold frames back then: it gives them out when it knows that none comes before them.
     */
    bool isIdle() const;
    /** @brief A packet or finish() has come since the last flush(). */
    bool hasInput() const;
    /** @brief The next waiting frame, which stays in the queue. */
    std::shared_ptr<const VideoFrameHaiku> nextFrame() const;

    Statistics statistics() const;
    /** @brief Why the decoder failed. */
    std::string errorMessage() const;

private:
    struct State;
    class Worker;
    static void* threadMain(void*);

    std::shared_ptr<State> m_state;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
