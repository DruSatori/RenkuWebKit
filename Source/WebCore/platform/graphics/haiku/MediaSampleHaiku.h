/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "MediaSample.h"
#include "MediaSourceDemuxerHaiku.h"

extern "C" {
#include <libavcodec/packet.h>
}

namespace WebCore {

/**
 * @brief A coded frame from MediaSourceDemuxerHaiku: timestamps as MediaTime plus the AVPacket (shared with copies
 * through av_packet_clone(), which only takes a reference to the payload).
 */
class MediaSampleHaiku final : public MediaSample {
public:
    static Ref<MediaSampleHaiku> create(MediaSourceDemuxerHaiku::Sample&& sample)
    {
        auto toMediaTime = [&](int64_t value) {
            return MediaTime(value * sample.timeBase.numerator, sample.timeBase.denominator);
        };
        // Only video samples have a size: the generic code uses a non-empty one to recognize video frames.
        return adoptRef(*new MediaSampleHaiku(sample.trackID, toMediaTime(sample.presentationTime), toMediaTime(sample.decodeTime), toMediaTime(sample.duration),
            sample.isSync ? IsSync : None, FloatSize(sample.width, sample.height), WTF::move(sample.parameters), WTF::move(sample.encryption), WTF::move(sample.packet)));
    }

    /** @brief The coded frame. Its own timestamps are the container's: use the sample's, which have the
     * SourceBuffer's timestampOffset applied. */
    const AVPacket& packet() const { return *m_packet; }

    /** @brief The decoder configuration of its track in the initialization segment it came with. */
    const std::shared_ptr<const AVCodecParameters>& parameters() const { return m_parameters; }

    /** @brief How the frame is encrypted; null for a clear one. */
    const std::shared_ptr<const SampleEncryptionHaiku>& encryption() const { return m_encryption; }

private:
    MediaSampleHaiku(TrackID trackID, const MediaTime& presentationTime, const MediaTime& decodeTime, const MediaTime& duration, SampleFlags flags, const FloatSize& presentationSize, std::shared_ptr<const AVCodecParameters>&& parameters, std::shared_ptr<const SampleEncryptionHaiku>&& encryption, MediaSourceDemuxerHaiku::PacketPtr&& packet)
        : m_trackID(trackID)
        , m_presentationTime(presentationTime)
        , m_decodeTime(decodeTime)
        , m_duration(duration)
        , m_flags(flags)
        , m_presentationSize(presentationSize)
        , m_parameters(WTF::move(parameters))
        , m_encryption(WTF::move(encryption))
        , m_packet(WTF::move(packet))
    {
    }

    MediaTime presentationTime() const final { return m_presentationTime; }
    MediaTime decodeTime() const final { return m_decodeTime; }
    MediaTime duration() const final { return m_duration; }
    TrackID trackID() const final { return m_trackID; }
    size_t sizeInBytes() const final { return sizeof(*this) + m_packet->size + (m_encryption ? m_encryption->sizeInBytes() : 0); }
    FloatSize presentationSize() const final { return m_presentationSize; }
    SampleFlags flags() const final { return m_flags; }
    Type type() const final { return Type::AVPacket; }
    PlatformSample platformSample() const final { return PlatformSample { static_cast<const AVPacket*>(m_packet.get()) }; }

    void offsetTimestampsBy(const MediaTime& offset) final
    {
        m_presentationTime += offset;
        m_decodeTime += offset;
    }

    void setTimestamps(const MediaTime& presentationTime, const MediaTime& decodeTime) final
    {
        m_presentationTime = presentationTime;
        m_decodeTime = decodeTime;
    }

    Ref<MediaSample> createNonDisplayingCopy() const final
    {
        return adoptRef(*new MediaSampleHaiku(m_trackID, m_presentationTime, m_decodeTime, m_duration, static_cast<SampleFlags>(m_flags | IsNonDisplaying), m_presentationSize, copyParameters(), copyEncryption(), clonePacket()));
    }

    Ref<MediaSample> createCopyWithAdjustedStartTime(const MediaTime& offset) const final
    {
        MediaTime clampedOffset = std::max(MediaTime::zeroTime(), std::min(offset, m_duration));
        return adoptRef(*new MediaSampleHaiku(m_trackID, m_presentationTime + clampedOffset, m_decodeTime + clampedOffset, m_duration - clampedOffset, m_flags, m_presentationSize, copyParameters(), copyEncryption(), clonePacket()));
    }

    std::shared_ptr<const AVCodecParameters> copyParameters() const { return m_parameters; }
    std::shared_ptr<const SampleEncryptionHaiku> copyEncryption() const { return m_encryption; }

    MediaSourceDemuxerHaiku::PacketPtr clonePacket() const
    {
        MediaSourceDemuxerHaiku::PacketPtr packet(av_packet_clone(m_packet.get()));
        RELEASE_ASSERT(packet);
        return packet;
    }

    const TrackID m_trackID;
    MediaTime m_presentationTime;
    MediaTime m_decodeTime;
    const MediaTime m_duration;
    const SampleFlags m_flags;
    const FloatSize m_presentationSize;
    const std::shared_ptr<const AVCodecParameters> m_parameters;
    const std::shared_ptr<const SampleEncryptionHaiku> m_encryption;
    const MediaSourceDemuxerHaiku::PacketPtr m_packet;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaSampleHaiku)
static bool isType(const WebCore::MediaSample& sample) { return sample.type() == WebCore::MediaSample::Type::AVPacket; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
