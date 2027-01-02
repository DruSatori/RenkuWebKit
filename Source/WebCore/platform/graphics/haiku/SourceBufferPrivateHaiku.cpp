/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "SourceBufferPrivateHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "AudioOutputSoundPlayerHaiku.h"
#include "AudioTrackPrivate.h"
#include "EncryptedMediaSwitchHaiku.h"
#include "Logging.h"
#include "MIMEType.h"
#include "MediaDescription.h"
#include "MediaPlayerPrivateHaikuMSE.h"
#include "MediaSampleHaiku.h"
#include "MediaSourcePrivateHaiku.h"
#include "SharedBuffer.h"
#include "TrackBuffer.h"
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

    Vector<Variant<MediaSourceDemuxerHaiku::InitializationSegment, MediaSourceDemuxerHaiku::InitData, Ref<MediaSampleHaiku>>> events;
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
        m_hasRefusedSample = false;
        if (!m_demuxer.append(data, *this))
            append.error = m_demuxer.errorMessage();
        else if (m_hasRefusedSample)
            append.error = "encrypted media is not supported";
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
        // Without EME nobody could give a key. What is clear in front of it can be played.
        m_hasRefusedSample = m_hasRefusedSample || (sample.encryption && !acceptsEncryptedMedia());
        if (!m_hasRefusedSample)
            m_append->events.append(MediaSampleHaiku::create(WTF::move(sample)));
    }

    void demuxerDidParseInitData(MediaSourceDemuxerHaiku::InitData&& initData) final
    {
        assertIsCurrent(m_queue.get());
        if (acceptsEncryptedMedia())
            m_append->events.append(WTF::move(initData));
    }

    static bool acceptsEncryptedMedia()
    {
#if ENABLE(ENCRYPTED_MEDIA)
        return isEncryptedMediaEnabledByDefault();
#else
        return false;
#endif
    }

    const Ref<WorkQueue> m_queue;
    MediaSourceDemuxerHaiku m_demuxer WTF_GUARDED_BY_CAPABILITY(m_queue.get());
    ParsedAppend* m_append WTF_GUARDED_BY_CAPABILITY(m_queue.get()) { nullptr };
    bool m_hasRefusedSample WTF_GUARDED_BY_CAPABILITY(m_queue.get()) { false }; // In the append being parsed.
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
            [&](MediaSourceDemuxerHaiku::InitData& initData) {
                if (RefPtr mediaSource = this->mediaSource())
                    mediaSource->initializationDataEncountered(initData);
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
    if (auto trackID = m_videoTrackID)
        videoTrackSelectedChanged(*trackID, false);
    m_videoDecoder.reset();
    stopAudio();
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
            Ref videoTrack = VideoTrackPrivateHaiku::create(track);
            videoTrack->setSelectedChangedCallback([weakThis = ThreadSafeWeakPtr { *this }](auto& track, bool isSelected) {
                if (RefPtr protectedThis = weakThis)
                    protectedThis->videoTrackSelectedChanged(track.id(), isSelected);
            });
            segment.videoTracks.append({ MediaDescriptionHaiku::create(track), WTF::move(videoTrack) });
        } else if (track.kind == MediaSourceDemuxerHaiku::Track::Kind::Audio) {
            Ref audioTrack = AudioTrackPrivateHaiku::create(track);
            audioTrack->setEnabledChangedCallback([weakThis = ThreadSafeWeakPtr { *this }](auto& track, bool isEnabled) {
                if (RefPtr protectedThis = weakThis)
                    protectedThis->audioTrackEnabledChanged(track.id(), isEnabled);
            });
            segment.audioTracks.append({ MediaDescriptionHaiku::create(track), WTF::move(audioTrack) });
        }
    }
    if (RefPtr mediaSource = this->mediaSource(); mediaSource && firstVideoSize)
        mediaSource->videoTrackSizeChanged(*firstVideoSize);
    didReceiveInitializationSegment(WTF::move(segment));
}

RefPtr<MediaSourcePrivateHaiku> SourceBufferPrivateHaiku::mediaSource() const
{
    RefPtr mediaSource = m_mediaSource;
    return downcast<MediaSourcePrivateHaiku>(WTF::move(mediaSource));
}

/** @brief WebCore selected or deselected a video track, possibly of a new initialization segment. */
void SourceBufferPrivateHaiku::videoTrackSelectedChanged(TrackID trackID, bool isSelected)
{
    assertIsCurrent(m_dispatcher.get());
    // Each initialization segment has new track objects; WebCore selects the one that replaces the selected track.
    if (isSelected == (m_videoTrackID == trackID))
        return;
    RefPtr mediaSource = this->mediaSource();
    if (!mediaSource)
        return;
    if (!isSelected) {
        m_videoTrackID.reset();
        flushVideo();
        if (mediaSource->videoDecoder() == m_videoDecoder)
            mediaSource->setVideoDecoder(nullptr);
        return;
    }

    m_videoTrackID = trackID;
    if (!m_videoDecoder) {
        m_videoDecoder = std::make_shared<VideoDecoderHaiku>(mediaSource->clock(), [weakThis = ThreadSafeWeakPtr { *this }, dispatcher = m_dispatcher](auto event) {
            dispatcher->dispatch([weakThis, event] {
                if (RefPtr protectedThis = weakThis)
                    protectedThis->videoDecoderDidSendEvent(event);
            });
        });
        m_videoDecoder->setDecryptor(mediaSource->decryptor());
    }
    if (mediaSource->videoDecoder() != m_videoDecoder)
        mediaSource->setVideoDecoder(m_videoDecoder);
    // Does nothing if this is the same track with another ID: the base class gets to know the new one next. Decoding goes
    // on then.
    reenqueSamples(trackID);
}

void SourceBufferPrivateHaiku::videoDecoderDidSendEvent(VideoDecoderHaiku::Event event)
{
    assertIsCurrent(m_dispatcher.get());
    if (!m_videoDecoder || !m_videoTrackID)
        return;
    if (event == VideoDecoderHaiku::Event::NeedsInput) {
        provideMediaData(*m_videoTrackID);
        return;
    }
    if (RefPtr mediaSource = this->mediaSource(); mediaSource && mediaSource->videoDecoder() == m_videoDecoder)
        mediaSource->videoDecoderDidSendEvent(event);
}

bool SourceBufferPrivateHaiku::shouldDecodeVideo() const
{
    RefPtr mediaSource = this->mediaSource();
    return mediaSource && mediaSource->shouldDecodeVideo();
}

void SourceBufferPrivateHaiku::shouldDecodeVideoChanged()
{
    assertIsCurrent(m_dispatcher.get());
    if (!m_videoDecoder || !m_videoTrackID)
        return;
    if (shouldDecodeVideo())
        reenqueSamples(*m_videoTrackID);
    else
        flushVideo();
}

/** @brief WebCore enabled or disabled an audio track, possibly of a new initialization segment. */
void SourceBufferPrivateHaiku::audioTrackEnabledChanged(TrackID trackID, bool isEnabled)
{
    assertIsCurrent(m_dispatcher.get());
    if (isEnabled == (m_audioTrackID == trackID))
        return;
    if (!isEnabled)
        return stopAudio();
    RefPtr mediaSource = this->mediaSource();
    if (!mediaSource)
        return;

    m_audioTrackID = trackID;
    if (!m_audioRenderer) {
        for (Ref sourceBuffer : mediaSource->sourceBuffers()) {
            if (sourceBuffer.ptr() != this)
                downcast<SourceBufferPrivateHaiku>(sourceBuffer).stopAudio();
        }
        m_audioRenderer = std::make_shared<AudioRendererHaiku>(mediaSource->clock(), AudioOutputSoundPlayerHaiku::create, [weakThis = ThreadSafeWeakPtr { *this }, dispatcher = m_dispatcher, id = ++m_audioRendererID](auto event) {
            dispatcher->dispatch([weakThis, id, event] {
                RefPtr protectedThis = weakThis;
                if (!protectedThis)
                    return;
                assertIsCurrent(protectedThis->m_dispatcher.get());
                if (id == protectedThis->m_audioRendererID)
                    protectedThis->audioRendererDidSendEvent(event);
            });
        });
        m_audioRenderer->decoder().setDecryptor(mediaSource->decryptor());
        flushAudio(); // To begin at the current time, also if there is no data yet.
        mediaSource->setAudioRenderer(m_audioRenderer);
    }
    reenqueSamples(trackID); // As in videoTrackSelectedChanged().
}

void SourceBufferPrivateHaiku::stopAudio()
{
    assertIsCurrent(m_dispatcher.get());
    m_audioTrackID.reset();
    if (!m_audioRenderer)
        return;
    // First, so that it leaves the clock alone when the player takes that over.
    m_audioRenderer.reset();
    if (RefPtr mediaSource = this->mediaSource())
        mediaSource->setAudioRenderer(nullptr);
}

void SourceBufferPrivateHaiku::audioRendererDidSendEvent(AudioRendererHaiku::Event event)
{
    assertIsCurrent(m_dispatcher.get());
    if (!m_audioRenderer || !m_audioTrackID)
        return;
    if (event == AudioRendererHaiku::Event::NeedsInput || event == AudioRendererHaiku::Event::OutputFailed)
        provideMediaData(*m_audioTrackID); // In the second case they are dropped.
    if (event == AudioRendererHaiku::Event::NeedsInput)
        return;
    if (RefPtr mediaSource = this->mediaSource())
        mediaSource->audioRendererDidSendEvent(event);
}

void SourceBufferPrivateHaiku::playbackRateChanged(double rate, bool preservesPitch)
{
    assertIsCurrent(m_dispatcher.get());
    if (!m_audioRenderer || !m_audioTrackID)
        return;
    switch (m_audioRenderer->setPlaybackRate(rate, preservesPitch)) {
    case AudioRendererHaiku::RateChange::None:
        break;
    case AudioRendererHaiku::RateChange::NeedsAudio:
        reenqueSamples(*m_audioTrackID, NeedsFlush::No); // It has flushed itself, to the right start time.
        break;
    case AudioRendererHaiku::RateChange::Silent:
        provideMediaData(*m_audioTrackID); // Drops them.
        break;
    }
}

void SourceBufferPrivateHaiku::decryptorChanged()
{
    assertIsCurrent(m_dispatcher.get());
    RefPtr mediaSource = this->mediaSource();
    auto decryptor = mediaSource ? mediaSource->decryptor() : nullptr;
    if (m_videoDecoder)
        m_videoDecoder->setDecryptor(decryptor);
    if (m_audioRenderer)
        m_audioRenderer->decoder().setDecryptor(decryptor);
}

void SourceBufferPrivateHaiku::retryAudioOutput()
{
    assertIsCurrent(m_dispatcher.get());
    if (!m_audioRenderer || !m_audioTrackID || m_audioRenderer->isUsable())
        return;
    flushAudio();
    if (m_audioRenderer->retryOutput())
        reenqueSamples(*m_audioTrackID);
}

/** @brief Forgets the audio that was not handed to the output yet; what comes next continues it, or begins at a seek's target. */
void SourceBufferPrivateHaiku::flushAudio()
{
    assertIsCurrent(m_dispatcher.get());
    if (RefPtr mediaSource = this->mediaSource())
        m_audioRenderer->flush(mediaSource->audioStartTime(*m_audioRenderer));
}

void SourceBufferPrivateHaiku::flush(TrackID trackID)
{
    assertIsCurrent(m_dispatcher.get());
    if (isDecodedVideo(trackID))
        flushVideo();
    else if (isDecodedAudio(trackID))
        flushAudio();
}

/**
 * @brief Appended frames took the place of enqueued ones, mostly those of a better or worse quality a little ahead.
 *
 * The only flush that lets the player go on with frames that are decoded already. What the presenter is about to show stays
 * too. A frame whose data the append only removed (the rest of a group that it cut) has no sample any more.
 */
void SourceBufferPrivateHaiku::flushReplacedSamples(TrackID trackID, TrackBuffer& trackBuffer)
{
    assertIsCurrent(m_dispatcher.get());
    if (!isDecodedVideo(trackID) || !shouldDecodeVideo()) {
        flush(trackID);
        return;
    }
    auto& samples = trackBuffer.samples().presentationOrder();
    m_videoDecoder->flushReplaced([&](int64_t time) {
        return samples.findSampleContainingPresentationTime(MediaTime(time, 1000000)) != samples.end();
    });
}

/** @brief Forgets every frame that was enqueued, up to those on their way to the screen. */
void SourceBufferPrivateHaiku::flushVideo()
{
    assertIsCurrent(m_dispatcher.get());
    m_videoDecoder->flush();
    if (RefPtr mediaSource = this->mediaSource(); mediaSource && mediaSource->videoDecoder() == m_videoDecoder)
        mediaSource->videoDecoderDidFlush();
}

bool SourceBufferPrivateHaiku::isReadyForMoreSamples(TrackID trackID)
{
    assertIsCurrent(m_dispatcher.get());
    if (isDecodedVideo(trackID))
        return shouldDecodeVideo() && m_videoDecoder->accepts();
    return !isDecodedAudio(trackID) || !m_audioRenderer->isUsable() || m_audioRenderer->decoder().accepts();
}

void SourceBufferPrivateHaiku::notifyClientWhenReadyForMoreSamples(TrackID trackID)
{
    assertIsCurrent(m_dispatcher.get());
    if (isDecodedVideo(trackID)) {
        if (shouldDecodeVideo()) // Else shouldDecodeVideoChanged() goes on.
            m_videoDecoder->requestInput();
    } else if (isDecodedAudio(trackID))
        m_audioRenderer->decoder().requestInput();
}

void SourceBufferPrivateHaiku::enqueueSample(Ref<MediaSample>&& sample, TrackID trackID)
{
    assertIsCurrent(m_dispatcher.get());
    const bool isAudio = isDecodedAudio(trackID) && m_audioRenderer->isUsable();
    if (!isAudio && !isDecodedVideo(trackID))
        return;
    Ref haikuSample = downcast<MediaSampleHaiku>(sample);
    auto* packet = av_packet_clone(&haikuSample->packet());
    RELEASE_ASSERT(packet); // Out of memory for a few bytes.
    auto microseconds = [](const MediaTime& time) {
        return time.toTimeScale(1000000).timeValue();
    };
    if (isAudio) {
        m_audioRenderer->decoder().enqueue({ std::unique_ptr<AVPacket, AudioDecoderHaiku::PacketDeleter>(packet), haikuSample->parameters(), microseconds(sample->presentationTime()), microseconds(sample->duration()), haikuSample->encryption() });
        return;
    }
    m_videoDecoder->enqueue({ std::unique_ptr<AVPacket, VideoDecoderHaiku::PacketDeleter>(packet), haikuSample->parameters(), microseconds(sample->presentationTime()), microseconds(sample->duration()),
        sample->isSync(), !sample->isNonDisplaying(), haikuSample->encryption() });
}

void SourceBufferPrivateHaiku::allSamplesInTrackEnqueued(TrackID trackID)
{
    assertIsCurrent(m_dispatcher.get());
    if (isDecodedVideo(trackID)) {
        if (shouldDecodeVideo())
            m_videoDecoder->finish();
    } else if (isDecodedAudio(trackID) && m_audioRenderer->isUsable())
        m_audioRenderer->decoder().finish();
}

#if !RELEASE_LOG_DISABLED
WTFLogChannel& SourceBufferPrivateHaiku::logChannel() const
{
    return LogMediaSource;
}
#endif

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
