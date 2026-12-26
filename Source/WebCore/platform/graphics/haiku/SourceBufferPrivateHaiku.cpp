/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "SourceBufferPrivateHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "AudioTrackPrivate.h"
#include "Logging.h"
#include "MIMEType.h"
#include "MediaDescription.h"
#include "MediaPlayerPrivateHaikuMSE.h"
#include "MediaSample.h"
#include "MediaSourcePrivateHaiku.h"
#include "SharedBuffer.h"
#include "VideoTrackPrivate.h"
#include <wtf/NativePromise.h>
#include <wtf/TZoneMallocInlines.h>

extern "C" {
#include <libavcodec/packet.h>
}

namespace WebCore {

namespace {

MediaTime toMediaTime(int64_t value, decltype(MediaSourceDemuxerHaiku::Sample::timeBase) timeBase)
{
    return MediaTime(value * timeBase.numerator, timeBase.denominator);
}

/**
 * @brief A coded frame from MediaSourceDemuxerHaiku: timestamps as MediaTime plus the AVPacket (shared with copies
 * through av_packet_clone(), which only takes a reference to the payload).
 */
class MediaSampleHaiku final : public MediaSample {
public:
    static Ref<MediaSampleHaiku> create(MediaSourceDemuxerHaiku::Sample&& sample, const FloatSize& presentationSize)
    {
        return adoptRef(*new MediaSampleHaiku(sample.trackID, toMediaTime(sample.presentationTime, sample.timeBase), toMediaTime(sample.decodeTime, sample.timeBase),
            toMediaTime(sample.duration, sample.timeBase), sample.isSync ? IsSync : None, presentationSize, WTF::move(sample.packet)));
    }

    /** @brief The coded frame, for the decoder (milestone 2). */
    const AVPacket& packet() const { return *m_packet; }

private:
    MediaSampleHaiku(TrackID trackID, const MediaTime& presentationTime, const MediaTime& decodeTime, const MediaTime& duration, SampleFlags flags, const FloatSize& presentationSize, MediaSourceDemuxerHaiku::PacketPtr&& packet)
        : m_trackID(trackID)
        , m_presentationTime(presentationTime)
        , m_decodeTime(decodeTime)
        , m_duration(duration)
        , m_flags(flags)
        , m_presentationSize(presentationSize)
        , m_packet(WTF::move(packet))
    {
    }

    MediaTime presentationTime() const final { return m_presentationTime; }
    MediaTime decodeTime() const final { return m_decodeTime; }
    MediaTime duration() const final { return m_duration; }
    TrackID trackID() const final { return m_trackID; }
    size_t sizeInBytes() const final { return sizeof(*this) + m_packet->size; }
    FloatSize presentationSize() const final { return m_presentationSize; }
    SampleFlags flags() const final { return m_flags; }
    Type type() const final { return Type::None; }

    // There is no PlatformSample alternative for Haiku; nothing outside this file asks for one.
    PlatformSample platformSample() const final { return PlatformSample { static_cast<const MockSampleBox*>(nullptr) }; }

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
        return adoptRef(*new MediaSampleHaiku(m_trackID, m_presentationTime, m_decodeTime, m_duration, static_cast<SampleFlags>(m_flags | IsNonDisplaying), m_presentationSize, clonePacket()));
    }

    Ref<MediaSample> createCopyWithAdjustedStartTime(const MediaTime& offset) const final
    {
        MediaTime clampedOffset = std::max(MediaTime::zeroTime(), std::min(offset, m_duration));
        return adoptRef(*new MediaSampleHaiku(m_trackID, m_presentationTime + clampedOffset, m_decodeTime + clampedOffset, m_duration - clampedOffset, m_flags, m_presentationSize, clonePacket()));
    }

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
    const MediaSourceDemuxerHaiku::PacketPtr m_packet;
};

class MediaDescriptionHaiku final : public MediaDescription {
public:
    static Ref<MediaDescriptionHaiku> create(const MediaSourceDemuxerHaiku::Track& track) { return adoptRef(*new MediaDescriptionHaiku(track)); }

    bool isVideo() const final { return m_kind == MediaSourceDemuxerHaiku::Track::Kind::Video; }
    bool isAudio() const final { return m_kind == MediaSourceDemuxerHaiku::Track::Kind::Audio; }
    bool isText() const final { return false; }

private:
    explicit MediaDescriptionHaiku(const MediaSourceDemuxerHaiku::Track& track)
        : MediaDescription(String::fromLatin1(track.codec.c_str()))
        , m_kind(track.kind)
    {
    }

    const MediaSourceDemuxerHaiku::Track::Kind m_kind;
};

class AudioTrackPrivateHaiku final : public AudioTrackPrivate {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(AudioTrackPrivateHaiku);
public:
    static Ref<AudioTrackPrivateHaiku> create(const MediaSourceDemuxerHaiku::Track& track) { return adoptRef(*new AudioTrackPrivateHaiku(track)); }

    TrackID id() const final { return m_id; }
    String language() const final { return m_language; }

private:
    explicit AudioTrackPrivateHaiku(const MediaSourceDemuxerHaiku::Track& track)
        : m_id(track.id)
        , m_language(String::fromUTF8(track.language.c_str()))
    {
        PlatformAudioTrackConfiguration configuration;
        configuration.codec = String::fromLatin1(track.codec.c_str());
        configuration.sampleRate = track.sampleRate;
        configuration.numberOfChannels = track.channels;
        setConfiguration(WTF::move(configuration));
    }

    const TrackID m_id;
    const String m_language;
};

class VideoTrackPrivateHaiku final : public VideoTrackPrivate {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(VideoTrackPrivateHaiku);
public:
    static Ref<VideoTrackPrivateHaiku> create(const MediaSourceDemuxerHaiku::Track& track) { return adoptRef(*new VideoTrackPrivateHaiku(track)); }

    TrackID id() const final { return m_id; }
    String language() const final { return m_language; }

private:
    explicit VideoTrackPrivateHaiku(const MediaSourceDemuxerHaiku::Track& track)
        : m_id(track.id)
        , m_language(String::fromUTF8(track.language.c_str()))
    {
        PlatformVideoTrackConfiguration configuration;
        configuration.codec = String::fromLatin1(track.codec.c_str());
        configuration.width = track.width;
        configuration.height = track.height;
        setConfiguration(WTF::move(configuration));
    }

    const TrackID m_id;
    const String m_language;
};

} // namespace

Ref<SourceBufferPrivateHaiku> SourceBufferPrivateHaiku::create(MediaSourcePrivateHaiku& mediaSource, MediaSourceDemuxerHaiku::Container container)
{
    return adoptRef(*new SourceBufferPrivateHaiku(mediaSource, container));
}

SourceBufferPrivateHaiku::SourceBufferPrivateHaiku(MediaSourcePrivateHaiku& mediaSource, MediaSourceDemuxerHaiku::Container container)
    : SourceBufferPrivate(mediaSource)
    , m_container(container)
    , m_demuxer(container)
#if !RELEASE_LOG_DISABLED
    , m_logger(mediaSource.logger())
    , m_logIdentifier(mediaSource.nextSourceBufferLogIdentifier())
#endif
{
}

SourceBufferPrivateHaiku::~SourceBufferPrivateHaiku() = default;

Ref<MediaPromise> SourceBufferPrivateHaiku::appendInternal(Ref<SharedBuffer>&& data)
{
    if (!m_demuxer.append(data->span(), *this)) {
        ERROR_LOG(LOGIDENTIFIER, "parse error: ", m_demuxer.errorMessage().c_str());
        return MediaPromise::createAndReject(PlatformMediaError::ParsingError);
    }
    return MediaPromise::createAndResolve();
}

void SourceBufferPrivateHaiku::resetParserStateInternal()
{
    m_demuxer.resetParserState();
}

bool SourceBufferPrivateHaiku::canSwitchToType(const MIMEType& mimeType)
{
    MediaEngineSupportParameters parameters {
        .platformType = PlatformMediaDecodingType::MediaSource,
        .type = mimeType
    };
    if (MediaPlayerPrivateHaikuMSE::supportsType(parameters) == MediaPlayer::SupportsType::IsNotSupported)
        return false;
    // The demuxer is per container.
    bool isWebM = mimeType.essence().endsWith("/webm"_s);
    return isWebM == (m_container == MediaSourceDemuxerHaiku::Container::WebM);
}

void SourceBufferPrivateHaiku::demuxerDidParseInitializationSegment(MediaSourceDemuxerHaiku::InitializationSegment&& demuxed)
{
    InitializationSegment segment;
    segment.duration = demuxed.durationMicroseconds >= 0 ? MediaTime(demuxed.durationMicroseconds, 1000000) : MediaTime::invalidTime();
    std::optional<FloatSize> firstVideoSize;
    for (auto& track : demuxed.tracks) {
        if (track.kind == MediaSourceDemuxerHaiku::Track::Kind::Video) {
            FloatSize size(track.width, track.height);
            m_videoTrackSizes[track.id] = size;
            if (!firstVideoSize)
                firstVideoSize = size;
            segment.videoTracks.append({ MediaDescriptionHaiku::create(track), VideoTrackPrivateHaiku::create(track) });
        } else if (track.kind == MediaSourceDemuxerHaiku::Track::Kind::Audio)
            segment.audioTracks.append({ MediaDescriptionHaiku::create(track), AudioTrackPrivateHaiku::create(track) });
    }
    if (RefPtr mediaSource = m_mediaSource; mediaSource && firstVideoSize)
        downcast<MediaSourcePrivateHaiku>(*mediaSource).videoTrackSizeChanged(*firstVideoSize);
    didReceiveInitializationSegment(WTF::move(segment));
}

void SourceBufferPrivateHaiku::demuxerDidParseSample(MediaSourceDemuxerHaiku::Sample&& sample)
{
    // Video samples carry their track's size: the generic code uses a non-empty size to recognize video frames.
    auto size = m_videoTrackSizes.find(sample.trackID);
    didReceiveSample(MediaSampleHaiku::create(WTF::move(sample), size != m_videoTrackSizes.end() ? size->second : FloatSize()));
}

#if !RELEASE_LOG_DISABLED
WTFLogChannel& SourceBufferPrivateHaiku::logChannel() const
{
    return LogMediaSource;
}
#endif

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
