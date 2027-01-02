/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "AudioRendererHaiku.h"
#include "MediaSourceDemuxerHaiku.h"
#include "SourceBufferPrivate.h"
#include "VideoDecoderHaiku.h"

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
 * The frames of the selected video track go to this object's VideoDecoderHaiku, which decodes them on its own thread;
 * the player takes the pictures from there. The decoder's events come back here through the dispatcher, holding only a
 * weak reference. While the page is hidden nothing is enqueued; when it is shown again, decoding starts at the current
 * time.
 *
 * Those of the enabled audio track go to this object's AudioRendererHaiku in the same way, whether the page is hidden or not.
 * While there is no sound, for lack of an output or because of an extreme playback rate, they are dropped as if they had been
 * played, and when there is some again it starts at the current time. One audio track plays at a time in the whole
 * MediaSource: the one that was enabled last. Frames of all other tracks are dropped.
 *
 * Encrypted frames are kept as they are and decrypted by the decoders, with the MediaSource's decryptor. Without Encrypted Media
 * Extensions (EncryptedMediaSwitchHaiku.h) appending one is an error.
 *
 * changeType() is supported within the same container only.
 */
class SourceBufferPrivateHaiku final
    : public SourceBufferPrivate {
public:
    static Ref<SourceBufferPrivateHaiku> create(MediaSourcePrivateHaiku&, MediaSourceDemuxerHaiku::Container);
    virtual ~SourceBufferPrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }

    /** @brief MediaSourcePrivateHaiku::shouldDecodeVideo() changed. */
    void shouldDecodeVideoChanged();
    /** @brief The playback rate changed, or whether the pitch is to stay. */
    void playbackRateChanged(double rate, bool preservesPitch);
    /** @brief MediaSourcePrivateHaiku::decryptor() changed. */
    void decryptorChanged();
    /** @brief Tries again to get an audio output, if that failed. */
    void retryAudioOutput();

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
    void flush(TrackID) final;
    void flushReplacedSamples(TrackID, TrackBuffer&) final;
    bool isReadyForMoreSamples(TrackID) final;
    void notifyClientWhenReadyForMoreSamples(TrackID) final;
    void enqueueSample(Ref<MediaSample>&&, TrackID) final;
    void allSamplesInTrackEnqueued(TrackID) final;

    RefPtr<MediaSourcePrivateHaiku> mediaSource() const;
    bool isDecodedVideo(TrackID trackID) const { return m_videoDecoder && trackID == m_videoTrackID; }
    bool isDecodedAudio(TrackID trackID) const { return m_audioRenderer && trackID == m_audioTrackID; }
    void flushVideo();
    void videoTrackSelectedChanged(TrackID, bool isSelected);
    void videoDecoderDidSendEvent(VideoDecoderHaiku::Event);
    bool shouldDecodeVideo() const;
    void flushAudio();
    void stopAudio();
    void audioTrackEnabledChanged(TrackID, bool isEnabled);
    void audioRendererDidSendEvent(AudioRendererHaiku::Event);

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
    std::shared_ptr<VideoDecoderHaiku> m_videoDecoder WTF_GUARDED_BY_CAPABILITY(m_dispatcher.get()); /**< Made when a video track is first selected. */
    std::optional<TrackID> m_videoTrackID WTF_GUARDED_BY_CAPABILITY(m_dispatcher.get()); /**< The selected video track. */
    std::shared_ptr<AudioRendererHaiku> m_audioRenderer WTF_GUARDED_BY_CAPABILITY(m_dispatcher.get()); /**< While m_audioTrackID is set. */
    std::optional<TrackID> m_audioTrackID WTF_GUARDED_BY_CAPABILITY(m_dispatcher.get()); /**< The audio track that plays. */
    unsigned m_audioRendererID WTF_GUARDED_BY_CAPABILITY(m_dispatcher.get()) { 0 }; /**< Tells a former renderer's last events from the present one's. */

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
