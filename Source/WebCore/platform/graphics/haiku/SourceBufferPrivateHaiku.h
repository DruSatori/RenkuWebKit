/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "MediaSourceDemuxerHaiku.h"
#include "SourceBufferPrivate.h"

namespace WebCore {

class MediaSourcePrivateHaiku;

/**
 * @brief SourceBufferPrivate of the Haiku MSE engine.
 *
 * appendInternal() has the bytes parsed by a MediaSourceDemuxerHaiku on a serial WorkQueue and hands the results to
 * the base class on its dispatcher (the main thread) before the append's promise settles: initialization segments become
 * didReceiveInitializationSegment() (audio and video tracks; text tracks are not supported yet) and coded frames
 * become MediaSampleHaiku objects (an AVPacket each) for didReceiveSample(). Everything else, i.e. the coded frame
 * processing, sample maps, buffered ranges, remove(), eviction and re-enqueueing, is WebCore's generic
 * SourceBufferPrivate.
 *
 * Threads: Parser (the demuxer and its queue) belongs to the parse queue, everything else to the dispatcher. There is
 * one queue per SourceBuffer, as in SourceBufferPrivateAVFObjC: audio and video parse in parallel, and a large or
 * hostile stream only delays its own SourceBuffer. The base class runs one append at a time. An abort (abort(),
 * changeType(), removal) while an append is being parsed only marks it; when the parse ends, its results are dropped
 * and the demuxer goes back to its state before that append. The queue's tasks hold the Parser, never this object, so
 * this object can go away at any time and nothing waits for the queue.
 *
 * Milestone 1: enqueueSample() has no decoder to feed and drops the frames it is given; the player reports the
 * media as not playable. changeType() is supported within the same container only.
 */
class SourceBufferPrivateHaiku final
    : public SourceBufferPrivate {
public:
    static Ref<SourceBufferPrivateHaiku> create(MediaSourcePrivateHaiku&, MediaSourceDemuxerHaiku::Container);
    virtual ~SourceBufferPrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }

private:
    class ParsedAppend;
    class Parser;

    SourceBufferPrivateHaiku(MediaSourcePrivateHaiku&, MediaSourceDemuxerHaiku::Container);

    // SourceBufferPrivate
    Ref<MediaPromise> appendInternal(Ref<SharedBuffer>&&) final;
    void resetParserState() final;
    void resetParserStateInternal() final;
    void removedFromMediaSource() final;
    void processInitializationSegment(std::optional<InitializationSegment>&&) final;
    bool canSwitchToType(const MIMEType&) final;
    bool isReadyForMoreSamples(TrackID) final { return true; }
    void enqueueSample(Ref<MediaSample>&&, TrackID) final { }

    Ref<MediaPromise> didParse(ParsedAppend&);
    void didParseInitializationSegment(MediaSourceDemuxerHaiku::InitializationSegment&&);
    void abortParsing();
    void discardLastAppendInParser();

#if !RELEASE_LOG_DISABLED
    const Logger& logger() const final { return m_logger.get(); }
    ASCIILiteral logClassName() const final { return "SourceBufferPrivateHaiku"_s; }
    uint64_t logIdentifier() const final { return m_logIdentifier; }
    WTFLogChannel& logChannel() const final;

    const Logger& sourceBufferLogger() const final { return m_logger.get(); }
    uint64_t sourceBufferLogIdentifier() final { return logIdentifier(); }
#endif

    const MediaSourceDemuxerHaiku::Container m_container;
    const Ref<Parser> m_parser;
    RefPtr<ParsedAppend> m_append WTF_GUARDED_BY_CAPABILITY(m_dispatcher.get()); /**< The append being parsed. */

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
