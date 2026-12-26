/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "FloatSize.h"
#include "MediaSourceDemuxerHaiku.h"
#include "SourceBufferPrivate.h"
#include <wtf/StdUnorderedMap.h>

namespace WebCore {

class MediaSourcePrivateHaiku;

/**
 * @brief SourceBufferPrivate of the Haiku MSE engine.
 *
 * appendInternal() runs the appended bytes through a MediaSourceDemuxerHaiku synchronously, on the base class's
 * dispatcher (the main thread, as MockSourceBufferPrivate): initialization segments become
 * didReceiveInitializationSegment() (audio and video tracks; text tracks are not supported yet) and coded frames
 * become MediaSampleHaiku objects (an AVPacket each) for didReceiveSample(). Everything else, i.e. the coded frame
 * processing, sample maps, buffered ranges, remove(), eviction and re-enqueueing, is WebCore's generic
 * SourceBufferPrivate. Parsing is only container demuxing (no decoding), so a multi-megabyte append takes
 * milliseconds.
 *
 * Milestone 1: enqueueSample() has no decoder to feed and drops the frames it is given; the player reports the
 * media as not playable. changeType() is supported within the same container only.
 */
class SourceBufferPrivateHaiku final
    : public SourceBufferPrivate
    , private MediaSourceDemuxerHaiku::Client {
public:
    static Ref<SourceBufferPrivateHaiku> create(MediaSourcePrivateHaiku&, MediaSourceDemuxerHaiku::Container);
    virtual ~SourceBufferPrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }

private:
    SourceBufferPrivateHaiku(MediaSourcePrivateHaiku&, MediaSourceDemuxerHaiku::Container);

    // SourceBufferPrivate
    Ref<MediaPromise> appendInternal(Ref<SharedBuffer>&&) final;
    void resetParserStateInternal() final;
    bool canSwitchToType(const MIMEType&) final;
    bool isReadyForMoreSamples(TrackID) final { return true; }
    void enqueueSample(Ref<MediaSample>&&, TrackID) final { }

    // MediaSourceDemuxerHaiku::Client
    void demuxerDidParseInitializationSegment(MediaSourceDemuxerHaiku::InitializationSegment&&) final;
    void demuxerDidParseSample(MediaSourceDemuxerHaiku::Sample&&) final;

#if !RELEASE_LOG_DISABLED
    const Logger& logger() const final { return m_logger.get(); }
    ASCIILiteral logClassName() const final { return "SourceBufferPrivateHaiku"_s; }
    uint64_t logIdentifier() const final { return m_logIdentifier; }
    WTFLogChannel& logChannel() const final;

    const Logger& sourceBufferLogger() const final { return m_logger.get(); }
    uint64_t sourceBufferLogIdentifier() final { return logIdentifier(); }
#endif

    const MediaSourceDemuxerHaiku::Container m_container;
    MediaSourceDemuxerHaiku m_demuxer;
    StdUnorderedMap<TrackID, FloatSize> m_videoTrackSizes; /**< Presentation size of the video tracks. */

#if !RELEASE_LOG_DISABLED
    const Ref<const Logger> m_logger;
    const uint64_t m_logIdentifier;
#endif
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::SourceBufferPrivateHaiku)
static bool isType(const WebCore::SourceBufferPrivate& sourceBuffer) { return sourceBuffer.platformType() == WebCore::MediaPlatformType::Haiku; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
