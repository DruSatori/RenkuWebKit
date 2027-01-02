/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "AudioDecoderHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "AudioTempoHaiku.h"
#include "PacketDecryptionHaiku.h"
#include "VideoThreadHaiku.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>
#include <wtf/StdLibExtras.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace WebCore {

namespace {

constexpr int maximumExtradataSize = 1024 * 1024;
constexpr AVRational microseconds { 1, 1000000 };
// Far beyond any media, and far from overflow. Times come from the stream.
constexpr int64_t latestTime = 1ll << 52;

std::string errorString(int error)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = { };
    av_strerror(error, buffer, sizeof(buffer));
    return buffer;
}

struct ContextDeleter {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};
struct FrameDeleter {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
struct ResamplerDeleter {
    void operator()(SwrContext* context) const { swr_free(&context); }
};

bool isSameConfiguration(const AVCodecParameters& a, const AVCodecParameters& b)
{
    return a.codec_id == b.codec_id && a.sample_rate == b.sample_rate && a.ch_layout.nb_channels == b.ch_layout.nb_channels
        && a.extradata_size == b.extradata_size && std::equal(a.extradata, a.extradata + a.extradata_size, b.extradata);
}

} // namespace

void AudioRingHaiku::yield()
{
    std::this_thread::yield();
}

void AudioDecoderHaiku::PacketDeleter::operator()(AVPacket* packet) const
{
    av_packet_free(&packet);
}

/** @brief What the owner and the decoder thread share. */
struct AudioDecoderHaiku::State {
    State(std::shared_ptr<AudioRingHaiku>&& ring, EventHandler&& handler)
        : ring(WTF::move(ring))
        , handler(WTF::move(handler))
    {
    }

    const std::shared_ptr<AudioRingHaiku> ring;
    const EventHandler handler;

    std::mutex lock; // For everything below.
    std::condition_variable changed;
    std::deque<Packet> packets; // One without data stands for finish().
    int64_t queuedDuration { 0 };
    int64_t startTime { 0 };
    double speed { 1 };
    bool preservesPitch { true };
    uint32_t generation { 0 }; // The ring's, of the last flush.
    bool isEnding { false };
    bool isDecoding { false };
    bool inputRequested { false };
    bool isBeingRead { false };
    bool hasFailed { false };
    std::string error;
    Statistics statistics;
    PacketDecryptionHaiku decryption;

    bool isHalfEmpty() const { return packets.size() < maximumQueuedPackets / 2 && queuedDuration < maximumQueuedDuration / 2; }
};

/** @brief The decoder thread's own state. */
class AudioDecoderHaiku::Worker {
public:
    explicit Worker(std::shared_ptr<State>&& state)
        : m_state(WTF::move(state))
        , m_ring(*m_state->ring)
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
                m_startTime = m_state->startTime;
                m_speed = m_state->speed;
                m_preservesPitch = m_state->preservesPitch;
                locker.unlock();
                reset();
                locker.lock();
                continue;
            }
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
                finish();

            locker.lock();
            m_state->isDecoding = false;
        }
    }

private:
    /** @brief After a flush. */
    void reset()
    {
        m_needsFlush = true;
        m_resampler.reset();
        m_consecutiveErrors = 0;
        m_packetsWithoutFrame = 0;
        m_framesSinceReset = 0;
        m_packetsSinceReset = 0;
        m_next = 0;
        m_isAnchored = false;
        if (m_rate)
            restartRing();
    }

    void openTempo()
    {
        m_tempo.reset();
        if (m_speed == 1)
            return;
        m_tempo = AudioTempoHaiku::create(m_rate, m_speed, m_preservesPitch);
        if (!m_tempo)
            m_tempo = AudioTempoHaiku::create(m_rate, m_speed, false); // Better than nothing.
    }

    void restartRing()
    {
        openTempo();
        m_ring.restart(m_startTime, m_rate, m_generation, m_tempo ? m_tempo->speed() : m_speed);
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
            fail("audio: " + std::to_string(m_consecutiveErrors) + " bad frames in a row, last: " + message);
    }

    bool open(const std::shared_ptr<const AVCodecParameters>& parameters)
    {
        m_context.reset();
        m_parameters = parameters;
        const AVCodec* codec = avcodec_find_decoder(parameters->codec_id);
        if (!codec || parameters->codec_type != AVMEDIA_TYPE_AUDIO || parameters->extradata_size < 0 || parameters->extradata_size > maximumExtradataSize
            || parameters->ch_layout.nb_channels < 0 || parameters->ch_layout.nb_channels > maximumChannels || parameters->sample_rate < 0 || parameters->sample_rate > maximumRate) {
            fail("audio: no decoder for this configuration");
            return false;
        }
        m_context.reset(avcodec_alloc_context3(codec));
        int error = m_context ? avcodec_parameters_to_context(m_context.get(), parameters.get()) : AVERROR(ENOMEM);
        if (error >= 0) {
            m_context->pkt_timebase = microseconds; // For cutting encoder delay and padding.
            m_context->max_samples = maximumFrameSamples;
            m_context->thread_count = 1;
            error = avcodec_open2(m_context.get(), codec, nullptr);
        }
        if (error < 0) {
            m_context.reset();
            fail("audio: cannot open the decoder: " + errorString(error));
            return false;
        }
        return true;
    }

    /** @brief Waits as long as it takes. @return false if the packet is not to be decoded. */
    bool decrypt(Packet& packet)
    {
        auto isCurrent = [&] {
            return isCurrentWithLock();
        };
        auto waitingChanged = [&] {
            m_state->handler(Event::KeyWaitChanged);
        };
        if (PacketDecryptionHaiku::decrypt(m_state, packet, isCurrent, [] { }, waitingChanged))
            return true;
        if (packet.data)
            countError("cannot be decrypted");
        return false;
    }

    void decode(Packet&& packet)
    {
        if (packet.encryption && !decrypt(packet))
            return;
        if (!m_context || (packet.parameters != m_parameters && !isSameConfiguration(*packet.parameters, *m_parameters))) {
            if (m_context && !m_needsFlush)
                drainDecoder();
            if (!isCurrent() || !open(packet.parameters))
                return;
            m_needsFlush = false;
        }
        if (std::exchange(m_needsFlush, false))
            avcodec_flush_buffers(m_context.get());
        m_ring.setComplete(false); // More comes after finish().

        packet.data->pts = std::clamp(packet.presentationTime, -latestTime, latestTime);
        packet.data->dts = AV_NOPTS_VALUE;
        packet.data->duration = std::clamp<int64_t>(packet.duration, 0, latestTime);
        m_packetsSinceReset++;
        int error = avcodec_send_packet(m_context.get(), packet.data.get());
        if (error == AVERROR(EAGAIN)) {
            // Does not happen as receive() takes all there is, but the API allows it.
            receive();
            error = avcodec_send_packet(m_context.get(), packet.data.get());
        }
        if (error < 0)
            countError(errorString(error));
        unsigned framesBefore = m_framesSinceReset;
        receive();
        if (m_framesSinceReset != framesBefore)
            m_packetsWithoutFrame = 0;
        else if (++m_packetsWithoutFrame >= maximumPacketsWithoutFrame)
            fail("audio: the decoder gives no frames");
    }

    void drainDecoder()
    {
        avcodec_send_packet(m_context.get(), nullptr);
        receive();
        m_needsFlush = true; // Before it takes packets again.
    }

    void finish()
    {
        if (m_context && !m_needsFlush)
            drainDecoder();
        drainResampler();
        if (!isCurrent() || !drainTempo())
            return;
        if (m_packetsSinceReset && !m_framesSinceReset) {
            fail("audio: no frame could be decoded");
            return;
        }
        if (!m_rate)
            m_ring.restart(m_startTime, 48000, m_generation); // Complete, but empty: the rate does not matter.
        m_ring.setComplete(true);
    }

    void receive()
    {
        std::unique_ptr<AVFrame, FrameDeleter> frame(av_frame_alloc());
        while (frame) {
            int error = avcodec_receive_frame(m_context.get(), frame.get());
            if (error == AVERROR(EAGAIN) || error == AVERROR_EOF)
                return;
            if (error < 0) {
                countError(errorString(error));
                return;
            }
            m_framesSinceReset++;
            {
                std::lock_guard locker { m_state->lock };
                m_state->statistics.decoded++;
                m_state->statistics.corrupted += !!frame->decode_error_flags;
            }
            if (!convert(*frame))
                return;
            av_frame_unref(frame.get());
        }
        countError("out of memory");
    }

    /** @brief Brings a frame into the ring's format and writes it. @return false if the rest does not matter any more. */
    bool convert(const AVFrame& frame)
    {
        const int channels = frame.ch_layout.nb_channels;
        if (frame.nb_samples <= 0 || frame.nb_samples > maximumFrameSamples || channels < 1 || channels > maximumChannels || frame.sample_rate < minimumRate || frame.sample_rate > maximumRate) {
            countError("frame of " + std::to_string(frame.nb_samples) + " samples, " + std::to_string(channels) + " channels, " + std::to_string(frame.sample_rate) + " Hz");
            return true;
        }
        if (!m_rate) {
            m_rate = frame.sample_rate;
            restartRing();
        }
        if (!m_resampler || m_inputRate != frame.sample_rate || m_inputFormat != frame.format || m_inputChannels != channels) {
            drainResampler();
            if (!openResampler(frame)) {
                countError("cannot convert the samples");
                return true;
            }
        }
        m_consecutiveErrors = 0;

        // The resampler holds back samples of earlier frames: what it gives out now begins that much earlier.
        const int64_t delay = swr_get_delay(m_resampler.get(), m_rate);
        const int64_t room = av_rescale_rnd(frame.nb_samples, m_rate, frame.sample_rate, AV_ROUND_UP) + delay + 32;
        m_samples.resize(room * AudioRingHaiku::channels);
        auto* out = reinterpret_cast<uint8_t*>(m_samples.data());
        int converted = swr_convert(m_resampler.get(), &out, static_cast<int>(room), const_cast<const uint8_t**>(frame.extended_data), frame.nb_samples);
        if (converted < 0) {
            countError(errorString(converted));
            return true;
        }
        std::optional<int64_t> position;
        if (frame.pts != AV_NOPTS_VALUE)
            position = av_rescale(std::clamp(frame.pts, -2 * latestTime, 2 * latestTime) - std::clamp(m_startTime, -latestTime, latestTime), m_rate, 1000000) - delay;
        return write(converted, position);
    }

    bool openResampler(const AVFrame& frame)
    {
        m_resampler.reset();
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        AVChannelLayout input = { };
        // A layout the stream made up: count on the usual one for that many channels.
        if (frame.ch_layout.order != AV_CHANNEL_ORDER_NATIVE || !av_channel_layout_check(&frame.ch_layout))
            av_channel_layout_default(&input, frame.ch_layout.nb_channels);
        else if (av_channel_layout_copy(&input, &frame.ch_layout) < 0)
            return false;
        SwrContext* context = nullptr;
        int error = swr_alloc_set_opts2(&context, &stereo, AV_SAMPLE_FMT_FLT, m_rate, &input, static_cast<AVSampleFormat>(frame.format), frame.sample_rate, 0, nullptr);
        m_resampler.reset(context);
        av_channel_layout_uninit(&input);
        if (error < 0)
            return false;
        av_opt_set_double(context, "rematrix_maxval", 1, 0); // Mixing down does not make it louder than full scale.
        if (frame.ch_layout.nb_channels == 1) {
            const double same[2] = { 1, 1 }; // One channel at full level to both; the default is 3 dB less.
            if (swr_set_matrix(context, same, 1) < 0)
                return false;
        }
        if (swr_init(context) < 0)
            return false;
        m_inputRate = frame.sample_rate;
        m_inputFormat = frame.format;
        m_inputChannels = frame.ch_layout.nb_channels;
        return true;
    }

    /** @brief Writes what the resampler still holds. */
    void drainResampler()
    {
        if (!m_resampler)
            return;
        const int64_t room = swr_get_delay(m_resampler.get(), m_rate) + 32;
        m_samples.resize(room * AudioRingHaiku::channels);
        auto* out = reinterpret_cast<uint8_t*>(m_samples.data());
        int converted = m_inputRate == m_rate ? 0 : swr_convert(m_resampler.get(), &out, static_cast<int>(room), nullptr, 0);
        if (converted > 0)
            write(converted, std::nullopt);
        m_resampler.reset();
    }

    /** @brief Writes the first @a frames of m_samples where they belong. */
    bool write(int64_t frames, std::optional<int64_t> position)
    {
        int64_t cut = 0;
        if (position) {
            const int64_t difference = *position - m_next;
            const int64_t tolerance = m_isAnchored ? timestampTolerance * m_rate / 1000000 : 0;
            if (difference > tolerance) {
                {
                    std::lock_guard locker { m_state->lock };
                    m_state->statistics.silence += difference;
                }
                if (!writeToRing(nullptr, difference))
                    return false;
            } else if (difference < -tolerance)
                cut = std::min(-difference, frames);
        }
        if (cut) {
            std::lock_guard locker { m_state->lock };
            m_state->statistics.cut += cut;
        }
        if (cut == frames) {
            m_isAnchored = false; // Exactly to the end of the overlap, not to the tolerance.
            return true;
        }
        m_isAnchored = true;
        return writeToRing(m_samples.data() + cut * AudioRingHaiku::channels, frames - cut);
    }

    /** @brief Writes frames of media, silence if @a samples is null. @return false if flushed or ended meanwhile. */
    bool writeToRing(const float* samples, int64_t frames)
    {
        if (m_speed == 1) {
            m_next += frames;
            return waitAndWrite(samples, frames);
        }
        // In small parts: a gap can be long.
        while (frames) {
            const int64_t part = std::min<int64_t>(frames, m_rate / 10);
            m_next += part;
            frames -= part;
            m_stretched.clear();
            if (m_tempo && !m_tempo->process(samples, part, m_stretched)) {
                countError("cannot change the speed");
                m_stretched.clear();
            }
            if (samples)
                samples += part * AudioRingHaiku::channels;
            if (!waitAndWrite(m_stretched.data(), m_stretched.size() / AudioRingHaiku::channels))
                return false;
        }
        return true;
    }

    /** @brief Before the end: writes what is left in there. If more follows after all, a new one goes on exactly from here. */
    bool drainTempo()
    {
        if (!m_tempo)
            return true;
        m_stretched.clear();
        m_tempo->finish(m_stretched);
        const bool isGood = waitAndWrite(m_stretched.data(), m_stretched.size() / AudioRingHaiku::channels);
        openTempo();
        return isGood;
    }

    /** @brief Waits for room as needed. @return false if flushed or ended meanwhile. */
    bool waitAndWrite(const float* samples, int64_t frames)
    {
        while (frames) {
            size_t written = m_ring.write(samples, static_cast<size_t>(std::min<int64_t>(frames, m_rate)));
            frames -= written;
            if (samples)
                samples += written * AudioRingHaiku::channels;
            if (!frames)
                break;
            // The reader cannot wake anybody, it runs in real time. The ring lasts five times as long as this.
            std::unique_lock locker { m_state->lock };
            if (m_state->isBeingRead) {
                m_state->changed.wait_for(locker, std::chrono::milliseconds(written ? 0 : 100), [&] {
                    return !isCurrentWithLock();
                });
            } else {
                m_state->changed.wait(locker, [&] {
                    return !isCurrentWithLock() || m_state->isBeingRead;
                });
            }
            if (!isCurrentWithLock())
                return false;
        }
        return true;
    }

    bool isCurrentWithLock() const { return !m_state->isEnding && !m_state->hasFailed && m_generation == m_state->generation; }

    bool isCurrent() const
    {
        std::lock_guard locker { m_state->lock };
        return isCurrentWithLock();
    }

    const std::shared_ptr<State> m_state;
    AudioRingHaiku& m_ring;
    std::unique_ptr<AVCodecContext, ContextDeleter> m_context;
    std::shared_ptr<const AVCodecParameters> m_parameters; // m_context was opened with them.
    std::unique_ptr<SwrContext, ResamplerDeleter> m_resampler;
    int m_inputRate { 0 }; // m_resampler's.
    int m_inputFormat { 0 };
    int m_inputChannels { 0 };
    std::vector<float> m_samples;
    std::unique_ptr<AudioTempoHaiku> m_tempo; // Between m_samples and the ring; none at speed 1.
    std::vector<float> m_stretched; // What comes out of it.
    double m_speed { 1 };
    bool m_preservesPitch { true };
    int m_rate { 0 }; // The ring's; of the first frame, for good.
    int64_t m_startTime { 0 };
    int64_t m_next { 0 }; // Frames of media written since m_startTime.
    bool m_isAnchored { false }; // A frame was written since the flush.
    uint32_t m_generation { 0 };
    bool m_needsFlush { false };
    unsigned m_consecutiveErrors { 0 };
    unsigned m_packetsWithoutFrame { 0 };
    unsigned m_packetsSinceReset { 0 };
    unsigned m_framesSinceReset { 0 };
};

AudioDecoderHaiku::AudioDecoderHaiku(std::shared_ptr<AudioRingHaiku> ring, EventHandler&& handler)
    : m_state(std::make_shared<State>(WTF::move(ring), WTF::move(handler)))
{
    m_state->generation = m_state->ring->invalidate();
    auto* argument = new std::shared_ptr<State>(m_state);
    if (!startVideoThread(threadMain, argument)) {
        delete argument;
        {
            std::lock_guard locker { m_state->lock };
            m_state->hasFailed = true;
            m_state->error = "audio: cannot start the decoder thread";
        }
        m_state->handler(Event::Failed);
    }
}

AudioDecoderHaiku::~AudioDecoderHaiku()
{
    std::deque<Packet> packets; // Freed without the lock.
    {
        std::lock_guard locker { m_state->lock };
        m_state->isEnding = true;
        packets.swap(m_state->packets);
    }
    m_state->changed.notify_all();
}

void* AudioDecoderHaiku::threadMain(void* argument)
{
    std::unique_ptr<std::shared_ptr<State>> state(static_cast<std::shared_ptr<State>*>(argument));
    Worker(WTF::move(*state)).run();
    return nullptr;
}

void AudioDecoderHaiku::setDecryptor(std::shared_ptr<SampleDecryptorHaiku> decryptor)
{
    PacketDecryptionHaiku::setDecryptor(m_state, WTF::move(decryptor));
}

std::optional<int64_t> AudioDecoderHaiku::keyWaitTime() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->decryption.keyWaitTime();
}

bool AudioDecoderHaiku::accepts() const
{
    std::lock_guard locker { m_state->lock };
    return !m_state->hasFailed && m_state->packets.size() < maximumQueuedPackets && m_state->queuedDuration < maximumQueuedDuration;
}

void AudioDecoderHaiku::requestInput()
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

void AudioDecoderHaiku::enqueue(Packet&& packet)
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->hasFailed)
            return;
        packet.duration = std::clamp<int64_t>(packet.duration, 0, maximumQueuedDuration);
        m_state->queuedDuration += packet.duration;
        m_state->packets.push_back(WTF::move(packet));
    }
    m_state->changed.notify_all();
}

void AudioDecoderHaiku::finish()
{
    {
        std::lock_guard locker { m_state->lock };
        if (m_state->hasFailed || (!m_state->packets.empty() && !m_state->packets.back().data))
            return;
        m_state->packets.emplace_back();
    }
    m_state->changed.notify_all();
}

void AudioDecoderHaiku::flush(int64_t startTime)
{
    flush(startTime, std::nullopt, true);
}

void AudioDecoderHaiku::flush(int64_t startTime, double speed, bool preservesPitch)
{
    flush(startTime, std::make_optional(std::clamp(speed, AudioTempoHaiku::minimumSpeed, AudioTempoHaiku::maximumSpeed)), preservesPitch);
}

void AudioDecoderHaiku::flush(int64_t startTime, std::optional<double> speed, bool preservesPitch)
{
    std::deque<Packet> packets; // Freed without the lock.
    {
        std::lock_guard locker { m_state->lock };
        packets.swap(m_state->packets);
        m_state->queuedDuration = 0;
        m_state->startTime = startTime;
        if (speed) {
            m_state->speed = *speed;
            m_state->preservesPitch = preservesPitch;
        }
        m_state->generation = m_state->ring->invalidate();
        m_state->inputRequested = false;
    }
    m_state->changed.notify_all();
}

void AudioDecoderHaiku::setIsBeingRead(bool isBeingRead)
{
    {
        std::lock_guard locker { m_state->lock };
        if (std::exchange(m_state->isBeingRead, isBeingRead) == isBeingRead)
            return;
    }
    m_state->changed.notify_all();
}

bool AudioDecoderHaiku::isIdle() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->packets.empty() && !m_state->isDecoding;
}

AudioDecoderHaiku::Statistics AudioDecoderHaiku::statistics() const
{
    std::lock_guard locker { m_state->lock };
    Statistics statistics = m_state->statistics;
    statistics.queuedPackets = m_state->packets.size();
    return statistics;
}

std::string AudioDecoderHaiku::errorMessage() const
{
    std::lock_guard locker { m_state->lock };
    return m_state->error;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
