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
#include "MediaSampleHaiku.h"
#include "MediaSourcePrivateHaiku.h"
#include "SharedBuffer.h"
#include "VideoTrackPrivate.h"
#include <wtf/NativePromise.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/Variant.h>
#include <wtf/WorkQueue.h>

namespace WebCore {

namespace {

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

/**
 * @brief What parsing one append produced, in stream order.
 *
 * Filled on the parse queue, read on the dispatcher once the parse has settled; isAborted belongs to the dispatcher.
 */
class SourceBufferPrivateHaiku::ParsedAppend final : public ThreadSafeRefCounted<ParsedAppend> {
public:
    static Ref<ParsedAppend> create() { return adoptRef(*new ParsedAppend); }

    Vector<Variant<MediaSourceDemuxerHaiku::InitializationSegment, Ref<MediaSampleHaiku>>> events;
    std::string error; // Empty if the append was parsed.
    bool isAborted { false };

private:
    ParsedAppend() = default;
};

/**
 * @brief Owns the demuxer. All of its state belongs to the parse queue; the reference count may drop anywhere.
 */
class SourceBufferPrivateHaiku::Parser final : public ThreadSafeRefCounted<Parser>, private MediaSourceDemuxerHaiku::Client {
public:
    static Ref<Parser> create(MediaSourceDemuxerHaiku::Container container) { return adoptRef(*new Parser(container)); }

    /** @brief Runs @a function(parser) on the parse queue, after everything dispatched before. */
    void dispatch(Function<void(Parser&)>&& function)
    {
        m_queue->dispatch([protectedThis = Ref { *this }, function = WTF::move(function)] {
            function(protectedThis);
        });
    }

    Ref<GenericPromise> parse(Ref<SharedBuffer>&& data, ParsedAppend& append)
    {
        return invokeAsync(m_queue, [protectedThis = Ref { *this }, data = WTF::move(data), append = Ref { append }] mutable {
            Ref ensureDestroyedOnQueue = WTF::move(data);
            protectedThis->parseOnQueue(ensureDestroyedOnQueue->span(), append);
        });
    }

    void reset()
    {
        assertIsCurrent(m_queue.get());
        m_demuxer.resetParserState();
    }

    void discardLastAppend()
    {
        assertIsCurrent(m_queue.get());
        m_demuxer.discardLastAppend();
    }

private:
    explicit Parser(MediaSourceDemuxerHaiku::Container container)
        : m_queue(WorkQueue::create("MSE parser"_s))
        , m_demuxer(container)
    {
    }

    void parseOnQueue(std::span<const uint8_t> data, ParsedAppend& append)
    {
        assertIsCurrent(m_queue.get());
        m_append = &append;
        if (!m_demuxer.append(data, *this))
            append.error = m_demuxer.errorMessage();
        m_append = nullptr;
    }

    // MediaSourceDemuxerHaiku::Client, during parseOnQueue()
    void demuxerDidParseInitializationSegment(MediaSourceDemuxerHaiku::InitializationSegment&& segment) final
    {
        assertIsCurrent(m_queue.get());
        m_append->events.append(WTF::move(segment));
    }

    void demuxerDidParseSample(MediaSourceDemuxerHaiku::Sample&& sample) final
    {
        assertIsCurrent(m_queue.get());
        m_append->events.append(MediaSampleHaiku::create(WTF::move(sample)));
    }

    const Ref<WorkQueue> m_queue;
    MediaSourceDemuxerHaiku m_demuxer WTF_GUARDED_BY_CAPABILITY(m_queue.get());
    ParsedAppend* m_append WTF_GUARDED_BY_CAPABILITY(m_queue.get()) { nullptr };
};

Ref<SourceBufferPrivateHaiku> SourceBufferPrivateHaiku::create(MediaSourcePrivateHaiku& mediaSource, MediaSourceDemuxerHaiku::Container container)
{
    return adoptRef(*new SourceBufferPrivateHaiku(mediaSource, container));
}

SourceBufferPrivateHaiku::SourceBufferPrivateHaiku(MediaSourcePrivateHaiku& mediaSource, MediaSourceDemuxerHaiku::Container container)
    : SourceBufferPrivate(mediaSource)
    , m_container(container)
    , m_parser(Parser::create(container))
#if !RELEASE_LOG_DISABLED
    , m_logger(mediaSource.logger())
    , m_logIdentifier(mediaSource.nextSourceBufferLogIdentifier())
#endif
{
}

SourceBufferPrivateHaiku::~SourceBufferPrivateHaiku() = default;

Ref<MediaPromise> SourceBufferPrivateHaiku::appendInternal(Ref<SharedBuffer>&& data)
{
    assertIsCurrent(m_dispatcher.get());
    ASSERT(!m_append);
    Ref append = ParsedAppend::create();
    m_append = append.copyRef();
    return m_parser->parse(WTF::move(data), append)->whenSettled(m_dispatcher, [weakThis = ThreadSafeWeakPtr { *this }, append](auto&&) {
        RefPtr protectedThis = weakThis;
        if (!protectedThis)
            return MediaPromise::createAndReject(PlatformMediaError::BufferRemoved);
        return protectedThis->didParse(append);
    });
}

/**
 * @brief Hands a parsed append to SourceBufferPrivate, unless it was aborted meanwhile.
 *
 * The base class only drops what was aborted before or after this point: it takes the abort count for the samples
 * reported here once they have been reported.
 */
Ref<MediaPromise> SourceBufferPrivateHaiku::didParse(ParsedAppend& append)
{
    assertIsCurrent(m_dispatcher.get());
    m_append = nullptr;
    if (append.isAborted) {
        // Before the reset that the abort queued behind this append, and before the next append.
        discardLastAppendInParser();
        return MediaPromise::createAndResolve();
    }

    for (auto& event : append.events) {
        WTF::switchOn(event,
            [&](MediaSourceDemuxerHaiku::InitializationSegment& segment) {
                didParseInitializationSegment(WTF::move(segment));
            },
            [&](Ref<MediaSampleHaiku>& sample) {
                didReceiveSample(WTF::move(sample));
            });
    }
    if (!append.error.empty()) {
        ERROR_LOG(LOGIDENTIFIER, "parse error: ", append.error.c_str());
        return MediaPromise::createAndReject(PlatformMediaError::ParsingError);
    }
    return MediaPromise::createAndResolve();
}

/** @brief Marks the append being parsed, if any, so that didParse() drops its results. */
void SourceBufferPrivateHaiku::abortParsing()
{
    assertIsCurrent(m_dispatcher.get());
    if (RefPtr append = std::exchange(m_append, nullptr))
        append->isAborted = true;
}

void SourceBufferPrivateHaiku::resetParserState()
{
    // Called by SourceBuffer's abort(), changeType() and append error algorithm, at once; resetParserStateInternal()
    // follows when the running append has settled.
    abortParsing();
    SourceBufferPrivate::resetParserState();
}

void SourceBufferPrivateHaiku::removedFromMediaSource()
{
    abortParsing();
    SourceBufferPrivate::removedFromMediaSource();
}

/** @brief Called during an append for each initialization segment; without one if it was not accepted. */
void SourceBufferPrivateHaiku::processInitializationSegment(std::optional<InitializationSegment>&& segment)
{
    // Aborted between didParse() and here, or invalid: the demuxer must not go on with tracks WebCore does not have.
    if (!segment)
        discardLastAppendInParser();
}

void SourceBufferPrivateHaiku::discardLastAppendInParser()
{
    m_parser->dispatch([](auto& parser) {
        parser.discardLastAppend();
    });
}

void SourceBufferPrivateHaiku::resetParserStateInternal()
{
    m_parser->dispatch([](auto& parser) {
        parser.reset();
    });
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

void SourceBufferPrivateHaiku::didParseInitializationSegment(MediaSourceDemuxerHaiku::InitializationSegment&& demuxed)
{
    InitializationSegment segment;
    segment.duration = demuxed.durationMicroseconds >= 0 ? MediaTime(demuxed.durationMicroseconds, 1000000) : MediaTime::invalidTime();
    std::optional<FloatSize> firstVideoSize;
    for (auto& track : demuxed.tracks) {
        if (track.kind == MediaSourceDemuxerHaiku::Track::Kind::Video) {
            FloatSize size(track.width, track.height);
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

#if !RELEASE_LOG_DISABLED
WTFLogChannel& SourceBufferPrivateHaiku::logChannel() const
{
    return LogMediaSource;
}
#endif

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
