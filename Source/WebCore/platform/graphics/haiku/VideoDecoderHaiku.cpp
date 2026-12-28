/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "VideoDecoderHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "VideoThreadHaiku.h"
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <map>
#include <thread>
#include <utility>
#include <vector>
#include <wtf/StdLibExtras.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace WebCore {

namespace {

constexpr int64_t skipNonReferenceAfter = 100000;
constexpr int64_t skipToSyncAfter = 1000000;
constexpr int64_t longestWithoutPicture = 250000;
constexpr int maximumExtradataSize = 1024 * 1024;

std::string errorString(int error)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = { };
    av_strerror(error, buffer, sizeof(buffer));
    return buffer;
}

struct ContextDeleter {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};

/** @brief Whether a decoder opened for @a a can go on with @a b. */
bool isSameConfiguration(const AVCodecParameters& a, const AVCodecParameters& b)
{
    return a.codec_id == b.codec_id && a.width == b.width && a.height == b.height && a.format == b.format
        && a.extradata_size == b.extradata_size && std::equal(a.extradata, a.extradata + a.extradata_size, b.extradata);
}

} // namespace

void VideoFrameHaiku::Deleter::operator()(const AVFrame* shared) const
{
    auto* frame = const_cast<AVFrame*>(shared);
    av_frame_free(&frame);
}

void VideoDecoderHaiku::PacketDeleter::operator()(AVPacket* packet) const
{
    av_packet_free(&packet);
}

/** @brief What the owner and the decoder thread share. */
struct VideoDecoderHaiku::State {
    State(std::shared_ptr<const MediaClockHaiku>&& clock, EventHandler&& handler)
        : clock(WTF::move(clock))
        , handler(WTF::move(handler))
    {
    }

    const std::shared_ptr<const MediaClockHaiku> clock;
    const EventHandler handler;

    std::mutex lock; // For everything below.
    std::condition_variable changed;
    std::deque<Packet> packets; // One without data stands for finish().
    int64_t queuedDuration { 0 };
    std::deque<std::shared_ptr<const VideoFrameHaiku>> frames; // In presentation order.
    uint64_t generation { 0 }; // Counts the flushes.
    bool isEnding { false };
    bool isDecoding { false }; // The thread works on a packet.
    bool hasInput { false };
    bool inputRequested { false };
    bool hasFailed { false };
    bool announceNextFrame { true };
    std::string error;
    Statistics statistics;

    bool isHalfEmpty() const { return packets.size() < maximumQueuedPackets / 2 && queuedDuration < maximumQueuedDuration / 2; }
    bool isIdle() const { return packets.empty() && frames.empty() && !isDecoding; }
};

/** @brief The decoder thread's own state. */
class VideoDecoderHaiku::Worker {
public:
    explicit Worker(std::shared_ptr<State>&& state)
        : m_state(WTF::move(state))
    {
    }

    void run()
    {
        std::unique_lock locker { m_state->lock };
        while (true) {
            m_state->changed.wait(locker, [&] {
                return m_state->isEnding || m_generation != m_state->generation || !m_state->packets.empty();
            });
            if (m_state->isEnding)
                return;
            if (m_generation != m_state->generation) {
                m_generation = m_state->generation;
                locker.unlock();
                reset();
                locker.lock();
                continue;
            }
            if (skipToSync())
                continue;
            Packet packet = WTF::move(m_state->packets.front());
            m_state->packets.pop_front();
            m_state->queuedDuration -= packet.duration;
            m_state->isDecoding = true;
            bool needsInput = m_state->inputRequested && m_state->isHalfEmpty();
            if (needsInput)
                m_state->inputRequested = false;
            locker.unlock();

            if (needsInput)
                m_state->handler(Event::NeedsInput);
            if (packet.data)
                decode(WTF::move(packet));
            else
                drain(Event::Drained);

            locker.lock();
            m_state->isDecoding = false;
            if (m_state->isIdle() && !m_state->isEnding) {
                locker.unlock();
                m_state->handler(Event::Idle);
                locker.lock();
            }
        }
    }

private:
    struct PendingFrame {
        int64_t presentationTime;
        int64_t duration;
        bool isDisplayable;
    };

    /** @brief The time playback has reached if frames can be late now. */
    std::optional<int64_t> now() const { return m_state->clock->runningTime(); }

    /** @brief More than a second behind: drops queued packets up to the next sync frame, if there is one. With the lock. */
    bool skipToSync()
    {
        auto& packets = m_state->packets;
        auto time = now();
        if (!time || !packets.front().data || *time - packets.front().presentationTime - packets.front().duration < skipToSyncAfter)
            return false;
        auto sync = std::find_if(packets.begin() + 1, packets.end(), [](auto& packet) { return packet.isSync; });
        if (sync == packets.end())
            return false;
        for (auto packet = packets.begin(); packet != sync; ++packet) {
            m_state->queuedDuration -= packet->duration;
            m_state->statistics.total += packet->isDisplayable;
            m_state->statistics.dropped += packet->isDisplayable;
        }
        packets.erase(packets.begin(), sync);
        m_needsFlush = true;
        return true;
    }

    /** @brief After a flush. */
    void reset()
    {
        m_pending.clear();
        m_needsFlush = true;
        m_consecutiveErrors = 0;
        m_packetsWithoutFrame = 0;
        m_packetsSinceReset = 0;
        m_framesSinceReset = 0;
    }

    void fail(std::string&& message)
    {
        {
            std::lock_guard locker { m_state->lock };
            if (m_state->hasFailed || m_state->isEnding)
                return;
            m_state->hasFailed = true;
            m_state->error = WTF::move(message);
            m_state->packets.clear();
            m_state->queuedDuration = 0;
        }
        m_state->handler(Event::Failed);
    }

    void countError(const std::string& message)
    {
        {
            std::lock_guard locker { m_state->lock };
            m_state->statistics.corrupted++;
        }
        if (++m_consecutiveErrors >= maximumConsecutiveErrors)
            fail("video: " + std::to_string(m_consecutiveErrors) + " bad frames in a row, last: " + message);
    }

    bool open(const std::shared_ptr<const AVCodecParameters>& parameters)
    {
        m_context.reset();
        m_parameters = parameters;
        // As the player's supportsType(): libavcodec's own AV1 decoder needs a hardware accelerator.
        const AVCodec* codec = parameters->codec_id == AV_CODEC_ID_AV1 ? avcodec_find_decoder_by_name("libdav1d") : avcodec_find_decoder(parameters->codec_id);
        if (!codec || parameters->codec_type != AVMEDIA_TYPE_VIDEO || parameters->extradata_size < 0 || parameters->extradata_size > maximumExtradataSize) {
            fail("video: no decoder for this configuration");
            return false;
        }
        m_context.reset(avcodec_alloc_context3(codec));
        int error = m_context ? avcodec_parameters_to_context(m_context.get(), parameters.get()) : AVERROR(ENOMEM);
        if (error >= 0) {
            m_context->max_pixels = maximumPixels;
            m_context->thread_count = std::clamp<int>(std::thread::hardware_concurrency(), 1, 4);
            error = avcodec_open2(m_context.get(), codec, nullptr);
        }
        if (error < 0) {
            m_context.reset();
            fail("video: cannot open the decoder: " + errorString(error));
            return false;
        }
        return true;
    }

    void decode(Packet&& packet)
    {
        if (!m_context || (packet.parameters != m_parameters && !isSameConfiguration(*packet.parameters, *m_parameters))) {
            if (m_context && !m_needsFlush)
                drain({ });
            if (!isCurrent() || !open(packet.parameters))
                return;
            m_needsFlush = false;
            m_pending.clear();
        }
        if (std::exchange(m_needsFlush, false)) {
            avcodec_flush_buffers(m_context.get());
            dropPending(); // Nothing after an owner's flush(), which reset() has dealt with.
        }

        auto time = now();
        bool isLate = time && *time - packet.presentationTime - packet.duration > skipNonReferenceAfter;
        m_context->skip_frame = isLate ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;

        int64_t serial = m_nextSerial++;
        m_pending[serial] = { packet.presentationTime, packet.duration, packet.isDisplayable };
        packet.data->pts = serial;
        packet.data->dts = AV_NOPTS_VALUE;
        if (packet.isDisplayable) {
            std::lock_guard locker { m_state->lock };
            m_state->statistics.total++;
        }
        m_packetsSinceReset++;

        int64_t start = MediaClockHaiku::systemTime();
        int error = avcodec_send_packet(m_context.get(), packet.data.get());
        addDecodeTime(start);
        if (error == AVERROR(EAGAIN)) {
            // Does not happen as receive() takes all there is, but the API allows it.
            receive();
            error = avcodec_send_packet(m_context.get(), packet.data.get());
        }
        if (error < 0) {
            m_pending.erase(serial);
            countError(errorString(error));
        }
        unsigned framesBefore = m_framesSinceReset;
        receive();
        forgetOldPending();
        if (m_framesSinceReset != framesBefore || isLate)
            m_packetsWithoutFrame = 0;
        else if (++m_packetsWithoutFrame >= maximumPacketsWithoutFrame)
            fail("video: the decoder gives no frames");
    }

    void dropPending()
    {
        for (auto& [serial, pending] : m_pending) {
            if (pending.isDisplayable)
                countDropped();
        }
        m_pending.clear();
    }

    /** @brief Packets that will not give a frame any more: skipped or damaged ones. */
    void forgetOldPending()
    {
        // More than any codec reorders (16) and frame threads hold back.
        constexpr size_t mostHeldBack = 64;
        while (m_pending.size() > mostHeldBack) {
            if (m_pending.begin()->second.isDisplayable)
                countDropped();
            m_pending.erase(m_pending.begin());
        }
    }

    void drain(std::optional<Event> event)
    {
        if (m_context && !m_needsFlush) {
            avcodec_send_packet(m_context.get(), nullptr);
            receive();
            m_needsFlush = true; // Before it takes packets again.
            dropPending(); // Not decoded, to catch up.
        }
        if (!event || !isCurrent())
            return;
        if (m_packetsSinceReset && !m_framesSinceReset) {
            fail("video: no frame could be decoded");
            return;
        }
        m_state->handler(*event);
    }

    /** @brief Takes all frames the decoder has ready. */
    void receive()
    {
        while (true) {
            std::unique_ptr<AVFrame, VideoFrameHaiku::Deleter> frame(av_frame_alloc());
            if (!frame) {
                countError("out of memory");
                return;
            }
            int64_t start = MediaClockHaiku::systemTime();
            int error = avcodec_receive_frame(m_context.get(), frame.get());
            addDecodeTime(start);
            if (error == AVERROR(EAGAIN) || error == AVERROR_EOF)
                return;
            if (error < 0) {
                countError(errorString(error));
                return;
            }
            m_framesSinceReset++;
            auto pending = m_pending.find(frame->pts);
            if (pending == m_pending.end())
                continue; // A second frame for one packet, or one from before the last flush.
            PendingFrame info = pending->second;
            m_pending.erase(pending);
            {
                std::lock_guard locker { m_state->lock };
                m_state->statistics.decoded++;
                m_state->statistics.corrupted += !!frame->decode_error_flags;
            }
            if (!info.isDisplayable) {
                m_consecutiveErrors = 0;
                continue;
            }
            if (!queue(WTF::move(frame), info))
                return;
        }
    }

    /** @brief Queues a frame for the owner. @return false if the rest does not matter any more (flushed, ended). */
    bool queue(std::unique_ptr<AVFrame, VideoFrameHaiku::Deleter>&& data, const PendingFrame& info)
    {
        auto time = now();
        int64_t systemTime = MediaClockHaiku::systemTime();
        if (time && info.presentationTime + info.duration <= *time && systemTime - m_lastPicture < longestWithoutPicture) {
            countDropped();
            return true;
        }
        if (data->width <= 0 || data->height <= 0 || data->width > maximumDimension || data->height > maximumDimension || int64_t(data->width) * data->height > maximumPixels) {
            countError("frame of " + std::to_string(data->width) + "x" + std::to_string(data->height));
            return true;
        }
        m_consecutiveErrors = 0;

        size_t bytes = 1;
        for (auto* buffer : data->buf)
            bytes += buffer ? buffer->size : 0;
        auto frame = std::make_shared<VideoFrameHaiku>();
        frame->displayWidth = data->width;
        frame->displayHeight = data->height;
        if (auto ratio = data->sample_aspect_ratio; ratio.num > 0 && ratio.den > 0)
            frame->displayWidth = static_cast<int>(std::clamp<int64_t>(av_rescale(data->width, ratio.num, ratio.den), 1, 4 * maximumDimension));
        frame->colorMatrix = data->colorspace;
        if (data->colorspace == AVCOL_SPC_UNSPECIFIED || data->colorspace == AVCOL_SPC_RESERVED)
            frame->colorMatrix = data->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M; // What encoders assume.
        // The deprecated formats say it by themselves.
        frame->isFullRange = data->color_range == AVCOL_RANGE_JPEG || data->format == AV_PIX_FMT_YUVJ420P || data->format == AV_PIX_FMT_YUVJ422P || data->format == AV_PIX_FMT_YUVJ444P;
        frame->presentationTime = info.presentationTime;
        frame->duration = info.duration;
        frame->data = WTF::move(data);

        bool announce;
        {
            std::unique_lock locker { m_state->lock };
            const size_t limit = std::clamp<size_t>(maximumWaitingBytes / bytes, 1, maximumWaitingFrames);
            m_state->changed.wait(locker, [&] {
                return m_state->isEnding || m_generation != m_state->generation || m_state->frames.size() < limit;
            });
            if (m_state->isEnding || m_generation != m_state->generation)
                return false;
            m_state->statistics.queued++;
            // Decoders give frames in presentation order; a timestampOffset can still put one before the last.
            auto position = std::upper_bound(m_state->frames.begin(), m_state->frames.end(), frame->presentationTime, [](int64_t time, auto& other) {
                return time < other->presentationTime;
            });
            m_state->frames.insert(position, WTF::move(frame));
            announce = std::exchange(m_state->announceNextFrame, false);
        }
        m_lastPicture = systemTime;
        if (announce)
            m_state->handler(Event::FrameAvailable);
        return true;
    }

    void addDecodeTime(int64_t start)
    {
        int64_t time = MediaClockHaiku::systemTime() - start;
        std::lock_guard locker { m_state->lock };
        m_state->statistics.decodeTime += time;
    }

    void countDropped()
    {
        std::lock_guard locker { m_state->lock };
        m_state->statistics.dropped++;
    }

    bool isCurrent() const
    {
        std::lock_guard locker { m_state->lock };
        return !m_state->isEnding && !m_state->hasFailed && m_generation == m_state->generation;
    }

    const std::shared_ptr<State> m_state;
    std::unique_ptr<AVCodecContext, ContextDeleter> m_context;
    std::shared_ptr<const AVCodecParameters> m_parameters; // m_context was opened with them.
    std::map<int64_t, PendingFrame> m_pending; // By serial number.
    int64_t m_nextSerial { 0 };
    uint64_t m_generation { 0 };
    bool m_needsFlush { false };
    unsigned m_consecutiveErrors { 0 };
    unsigned m_packetsWithoutFrame { 0 };
    unsigned m_packetsSinceReset { 0 };
    unsigned m_framesSinceReset { 0 };
    int64_t m_lastPicture { 0 };
};

VideoDecoderHaiku::VideoDecoderHaiku(std::shared_ptr<const MediaClockHaiku> clock, EventHandler&& handler)
    : m_state(std::make_shared<State>(WTF::move(clock), WTF::move(handler)))
{
    auto* argument = new std::shared_ptr<State>(m_state);
    if (!startVideoThread(threadMain, argument)) {
        delete argument;
        {
            std::lock_guard locker { m_state->lock };
            m_state->hasFailed = true;
            m_state->error = "video: cannot start the decoder thread";
        }
        m_state->handler(Event::Failed);
        return;
    }
}

VideoDecoderHaiku::~VideoDecoderHaiku()
{
    std::deque<Packet> packets;
    std::deque<std::shared_ptr<const VideoFrameHaiku>> frames;
    {
        std::lock_guard locker { m_state->lock };
        m_state->isEnding = true;
        packets.swap(m_state->packets);
        frames.swap(m_state->frames);
    }
    m_state->changed.notify_all();
}

void* VideoDecoderHaiku::threadMain(void* argument)
{
    std::unique_ptr<std::shared_ptr<State>> state(static_cast<std::shared_ptr<State>*>(argument));
    Worker(WTF::move(*state)).run();
    return nullptr;
}

bool VideoDecoderHaiku::accepts() const
{
    std::lock_guard locker { m_state->lock };
    return !m_state->hasFailed && m_state->packets.size() < maximumQueuedPackets && m_state->queuedDuration < maximumQueuedDuration;
}

void VideoDecoderHaiku::requestInput()
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->hasFailed)
            return;
        // The thread only looks when it takes a packet, and it may just have taken the last one.
        m_state->inputRequested = !m_state->isHalfEmpty();
        if (m_state->inputRequested)
            return;
    }
    m_state->handler(Event::NeedsInput);
}

bool VideoDecoderHaiku::hasInput() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->hasInput;
}

bool VideoDecoderHaiku::isIdle() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->isIdle();
}

void VideoDecoderHaiku::enqueue(Packet&& packet)
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->hasFailed)
            return;
        packet.duration = std::max<int64_t>(packet.duration, 0);
        m_state->queuedDuration += packet.duration;
        m_state->packets.push_back(WTF::move(packet));
        m_state->hasInput = true;
    }
    m_state->changed.notify_all();
}

void VideoDecoderHaiku::finish()
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->hasFailed || (!m_state->packets.empty() && !m_state->packets.back().data))
            return;
        m_state->packets.emplace_back();
        m_state->hasInput = true;
    }
    m_state->changed.notify_all();
}

void VideoDecoderHaiku::flush()
{
    std::deque<Packet> packets; // Freed without the lock.
    std::deque<std::shared_ptr<const VideoFrameHaiku>> frames;
    {
        std::lock_guard locker { m_state->lock };
        packets.swap(m_state->packets);
        frames.swap(m_state->frames);
        m_state->queuedDuration = 0;
        m_state->generation++;
        m_state->hasInput = false;
        m_state->inputRequested = false;
        m_state->announceNextFrame = true;
    }
    m_state->changed.notify_all();
}

std::shared_ptr<const VideoFrameHaiku> VideoDecoderHaiku::takeFrame(int64_t time, bool orNext)
{
    std::shared_ptr<const VideoFrameHaiku> result;
    std::vector<std::shared_ptr<const VideoFrameHaiku>> passed; // Freed without the lock.
    {
        std::lock_guard locker { m_state->lock };
        auto& frames = m_state->frames;
        while (!frames.empty() && (frames.front()->presentationTime <= time || (orNext && !result))) {
            if (result) {
                m_state->statistics.dropped++;
                passed.push_back(WTF::move(result));
            }
            result = WTF::move(frames.front());
            frames.pop_front();
        }
        if (frames.empty())
            m_state->announceNextFrame = true;
    }
    if (result)
        m_state->changed.notify_all();
    return result;
}

std::shared_ptr<const VideoFrameHaiku> VideoDecoderHaiku::nextFrame() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->frames.empty() ? nullptr : m_state->frames.front();
}

VideoDecoderHaiku::Statistics VideoDecoderHaiku::statistics() const
{
    std::lock_guard locker { m_state->lock };
    Statistics statistics = m_state->statistics;
    statistics.queuedPackets = m_state->packets.size();
    statistics.waitingFrames = m_state->frames.size();
    return statistics;
}

std::string VideoDecoderHaiku::errorMessage() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->error;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
