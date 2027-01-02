/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "AudioRendererHaiku.h"
#include "MediaClockHaiku.h"
#include "MediaSourceDemuxerHaiku.h"
#include "MediaSourcePrivate.h"
#include "VideoDecoderHaiku.h"
#include <wtf/LoggerHelper.h>
#include <wtf/WeakPtr.h>

namespace WebCore {

class FloatSize;
class MediaPlayerPrivateHaikuMSE;

/**
 * @brief MediaSourcePrivate of the Haiku MSE engine: creates SourceBufferPrivateHaiku objects and connects them to
 * MediaPlayerPrivateHaikuMSE. It has the playback clock, which the player and the audio renderer control and the decoders read. Main thread
 * only (the base class's dispatcher is the main WorkQueue), as MockMediaSourcePrivate.
 */
class MediaSourcePrivateHaiku final
    : public MediaSourcePrivate
#if !RELEASE_LOG_DISABLED
    , private LoggerHelper
#endif
{
public:
    static Ref<MediaSourcePrivateHaiku> create(MediaPlayerPrivateHaikuMSE&, MediaSourcePrivateClient&);
    virtual ~MediaSourcePrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }

    RefPtr<MediaPlayerPrivateInterface> player() const final;
    void setPlayer(MediaPlayerPrivateInterface*) final;

    const std::shared_ptr<MediaClockHaiku>& clock() const LIFETIME_BOUND { return m_clock; }

    /** @brief The decoder of the selected video track, if there is one. */
    std::shared_ptr<VideoDecoderHaiku> videoDecoder() const { return m_videoDecoder.lock(); }

    /** @brief The renderer of the enabled audio track, if there is one. */
    std::shared_ptr<AudioRendererHaiku> audioRenderer() const { return m_audioRenderer.lock(); }

    /** @brief What decrypts for the decoders of all SourceBuffers; null while the element has no MediaKeys. */
    const std::shared_ptr<SampleDecryptorHaiku>& decryptor() const LIFETIME_BOUND { return m_decryptor; }
    void setDecryptor(std::shared_ptr<SampleDecryptorHaiku>);

    // Called by SourceBufferPrivateHaiku.
    void initializationDataEncountered(const MediaSourceDemuxerHaiku::InitData&);
    /** @brief An initialization segment has a video track. */
    void videoTrackSizeChanged(const FloatSize&);
    /** @brief A video track was selected, or none is any more. The SourceBuffer owns the decoder. */
    void setVideoDecoder(const std::shared_ptr<VideoDecoderHaiku>&);
    void videoDecoderDidFlush();
    void videoDecoderDidSendEvent(VideoDecoderHaiku::Event);
    /** @brief False while the page is hidden: video is not decoded then. */
    bool shouldDecodeVideo() const;
    /** @brief An audio track was enabled, or none is any more. The SourceBuffer owns the renderer. */
    void setAudioRenderer(const std::shared_ptr<AudioRendererHaiku>&);
    void audioRendererDidSendEvent(AudioRendererHaiku::Event);
    /** @brief The media time in microseconds from which the renderer needs audio after a flush. */
    int64_t audioStartTime(const AudioRendererHaiku&) const;

#if !RELEASE_LOG_DISABLED
    const Logger& logger() const final { return m_logger.get(); }
    ASCIILiteral logClassName() const final { return "MediaSourcePrivateHaiku"_s; }
    uint64_t logIdentifier() const final { return m_logIdentifier; }
    WTFLogChannel& logChannel() const final;

    uint64_t nextSourceBufferLogIdentifier() { return childLogIdentifier(m_logIdentifier, ++m_nextSourceBufferID); }
#endif

private:
    MediaSourcePrivateHaiku(MediaPlayerPrivateHaikuMSE&, MediaSourcePrivateClient&);

    AddStatus addSourceBuffer(const MIMEType&, const MediaSourceConfiguration&, RefPtr<SourceBufferPrivate>&) final;
    void durationChanged(const MediaTime&) final;
    void bufferedChanged(PlatformTimeRanges&&) final;
    void notifyActiveSourceBuffersChanged() final;

    WeakPtr<MediaPlayerPrivateHaikuMSE> m_player;
    const std::shared_ptr<MediaClockHaiku> m_clock { std::make_shared<MediaClockHaiku>() };
    std::shared_ptr<SampleDecryptorHaiku> m_decryptor;
    std::weak_ptr<VideoDecoderHaiku> m_videoDecoder;
    std::weak_ptr<AudioRendererHaiku> m_audioRenderer;
#if !RELEASE_LOG_DISABLED
    const Ref<const Logger> m_logger;
    const uint64_t m_logIdentifier;
    uint64_t m_nextSourceBufferID { 0 };
#endif
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaSourcePrivateHaiku)
static bool isType(const WebCore::MediaSourcePrivate& mediaSource) { return mediaSource.platformType() == WebCore::MediaPlatformType::Haiku; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
