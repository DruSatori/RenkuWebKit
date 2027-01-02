/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "AudioRendererHaiku.h"
#include "MediaPlayerPrivate.h"
#include "MediaSourceDemuxerHaiku.h"
#include "PlaybackStallHaiku.h"
#include "VideoDecoderHaiku.h"
#include "VideoPresenterHaiku.h"
#include <wtf/MediaTime.h>
#include <wtf/RefCounted.h>
#include <wtf/RunLoop.h>
#include <wtf/WeakPtr.h>

namespace WebCore {

class MediaSourcePrivateHaiku;
class SampleDecryptorHaiku;

/**
 * @brief Media engine for Media Source Extensions on Haiku (MediaPlayerEnums::MediaEngineIdentifier::HaikuMSE).
 *
 * A separate engine from the progressive MediaPlayerPrivate (MediaPlayerPrivateHaiku.cpp), as on the other ports
 * (GStreamerMSE, AVFoundationMSE, MockMSE): that one is built around one BMediaFile and its reader threads, this
 * one around MediaSourcePrivateHaiku / SourceBufferPrivateHaiku, which demux appended fMP4 and WebM with FFmpeg
 * (MediaSourceDemuxerHaiku) into WebCore's generic SourceBufferPrivate sample store. This class runs on the main
 * thread only; decoding (VideoDecoderHaiku), getting pictures ready for the screen (VideoPresenterHaiku) and everything about
 * sound (AudioRendererHaiku) do not.
 *
 * Playback: MediaSourcePrivateHaiku's MediaClockHaiku is the current time. update() decides whether it runs: while
 * playing, not seeking, with data ahead, and once there is a picture to begin with. It shows the frame that is due and
 * sets a timer for whichever comes first: the next frame, or the time at which the buffered data ends. There the clock
 * holds. At the end of an ended MediaSource playback has ended; else it waits for about a second of data (PlaybackStallHaiku),
 * and readyState() says so to the page meanwhile ("waiting"), whatever the MediaSource thinks. Everything
 * that can change the decision calls update(); it can be called at any time. It never waits for another thread.
 *
 * Frames: the presenter gets the frame that is due, and, once that one is on the screen, the next one, to have it ready in
 * time. So a frame that is late is dropped before anything is done to its pixels, except for that next one. A frame that is
 * not ready when it is due is shown when it is, and then the one that is due by then: slow conversion lowers the frame rate
 * and never stops the picture.
 *
 * Seeking: once the target is buffered, the SourceBuffers enqueue again from the sync frame before it. The seek
 * completes with the first picture, or when there cannot be one yet; the old one stays until then.
 *
 * Audio: if a track is enabled, the renderer starts and holds the clock as update() wants it, but may let it wait: for the
 * first sound, for half a second at the most, or for decoding that fell behind. It says so with an event. That is not
 * "waiting" for WebCore, and timeIsProgressing() stays true. Without a usable output everything goes on silently by the
 * system's clock, and play() tries again to get one. Rates below 0.5 or above 4 are silent; a negative one holds the clock.
 * Volume and mute are applied to the samples.
 *
 * Encrypted media: the CDM instance that the element attaches gives the decoders their decryptor. They decode ahead, so one that
 * misses a key is not yet a reason to stop. Only when the current time reaches the frame that waits (keyWaitTime()) is the clock
 * held, and the page hears "waitingforkey". It goes on by itself when the key is there. A seek's target, or the first picture,
 * that waits for its key counts as reached too.
 *
 * With WEBKIT_MSE=0 in the environment, isMediaSourceEnabledByDefault() turns MSE off: window.MediaSource does not exist and
 * supportsType() answers IsNotSupported for everything, so that sites use their progressive fallback.
 */
class MediaPlayerPrivateHaikuMSE final
    : public MediaPlayerPrivateInterface
    , public RefCounted<MediaPlayerPrivateHaikuMSE>
    , public CanMakeWeakPtr<MediaPlayerPrivateHaikuMSE> {
public:
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    explicit MediaPlayerPrivateHaikuMSE(MediaPlayer&);
    virtual ~MediaPlayerPrivateHaikuMSE();

    static void registerMediaEngine(MediaEngineRegistrar);
    static MediaPlayer::SupportsType supportsType(const MediaEngineSupportParameters&);

    constexpr MediaPlayerType mediaPlayerType() const final { return MediaPlayerType::HaikuMSE; }

    // Called by MediaSourcePrivateHaiku.
    void updateDuration(const MediaTime&);
    void bufferedChanged();
    void videoTrackSizeChanged(const FloatSize&);
    void initializationDataEncountered(const MediaSourceDemuxerHaiku::InitData&);
    void videoDecoderChanged();
    void videoDecoderDidFlush();
    void videoDecoderDidSendEvent(VideoDecoderHaiku::Event);
    void audioRendererChanged();
    void audioRendererDidSendEvent(AudioRendererHaiku::Event);
    bool isVisible() const { return m_isVisible; }
    int64_t audioStartTime(const AudioRendererHaiku&) const;
    void notifyActiveSourceBuffersChanged() final;

#if !RELEASE_LOG_DISABLED
    uint64_t mediaPlayerLogIdentifier();
    const Logger& mediaPlayerLogger();
#endif

private:
    void load(const String&) final;
    void load(const URL&, const LoadOptions&, MediaSourcePrivateClient&) final;
#if ENABLE(MEDIA_STREAM)
    void load(MediaStreamPrivate&) final;
#endif
    void cancelLoad() final;
    void play() final;
    void pause() final;
    FloatSize naturalSize() const final { return m_naturalSize; }
    bool hasVideo() const final;
    bool hasAudio() const final;
    void setPageIsVisible(bool) final;
    MediaTime duration() const final;
    MediaTime currentTime() const final;
    bool timeIsProgressing() const final;
    void setRateDouble(double) final;
    double rate() const final { return m_rate; }
    void setPreservesPitch(bool) final { playbackRateChanged(); }
    void setVolumeDouble(double) final { updateVolume(); }
    void setMuted(bool) final { updateVolume(); }
    Ref<MediaTimePromise> seekToTarget(const SeekTarget&) final;
    bool paused() const final { return !m_isPlaying; }
    MediaPlayer::NetworkState networkState() const final { return m_networkState; }
    MediaPlayer::ReadyState readyState() const final;
    void readyStateFromMediaSourceChanged() final;
    void characteristicsFromMediaSourceChanged() final;
    void seekableRangesFromMediaSourceChanged() final;
    void mediaSourceHasRetrievedAllData() final;
    MediaTime maxTimeSeekable() const final { return duration(); }
    const PlatformTimeRanges& buffered() const final;
    bool didLoadingProgress() const final { return false; }
    void paint(GraphicsContext&, const FloatRect&) final;
    void paintCurrentFrameInContext(GraphicsContext&, const FloatRect&) final;
    ColorSpace colorSpace() final;
    bool hasAvailableVideoFrame() const final { return m_hasPicture; }
    std::optional<bool> isCrossOrigin(const SecurityOrigin&) const final { return false; } // Scripts supplied all the data.
    std::optional<VideoPlaybackQualityMetrics> videoPlaybackQualityMetrics() final;
#if ENABLE(ENCRYPTED_MEDIA)
    void cdmInstanceAttached(CDMInstance&) final;
    void cdmInstanceDetached(CDMInstance&) final;
    bool waitingForKey() const final { return m_isWaitingForKey; }
#endif

    void setNetworkState(MediaPlayer::NetworkState);
    void setNaturalSize(const FloatSize&);
    void update();
    void showDueFrame();
    void didShowFrame(const VideoFrameHaiku*);
    bool isWaitingForFrame() const;
    bool isWaitingForInput() const;
    MediaTime keyWaitTime(const MediaTime&);
    void setWaitingForKey(bool);
    void logStatistics() const;
    /** @brief What the counters were when logInterval() logged them last. */
    struct Logged {
        int64_t time { 0 };
        VideoPresenterHaiku::Statistics presenter;
        uint32_t missed { 0 };
        uint32_t decoderDropped { 0 };
    };
    Logged restartInterval();
    void logInterval(ASCIILiteral reason);
    void rejectSeek(PlatformMediaError);
    void updateVolume();
    void playbackRateChanged();
    void setClockRunning(bool);
    void notifyPlayerSoon(Function<void(MediaPlayer&)>&&);

    ThreadSafeWeakPtr<MediaPlayer> m_player;
    RefPtr<MediaSourcePrivateHaiku> m_mediaSourcePrivate;
    RunLoop::Timer m_timer; /**< For the next time update() has something to do. */
    double m_rate { 1 };
    bool m_isPlaying { false }; /**< As the element wants it; the clock may hold. */
    bool m_isRunning { false }; /**< As update() wants the clock; the audio renderer may let it wait a moment. */
    bool m_isVisible { false };
    bool m_hasFailed { false };
    MediaTime m_holdTime { MediaTime::positiveInfiniteTime() }; /**< The current time does not go past it: the end of the data. */
    bool m_hasReportedEnd { false };
    std::optional<int64_t> m_reachedKeyWaitTime; /**< See keyWaitTime(). */
    bool m_isWaitingForKey { false }; /**< The current time has reached a frame whose key is missing. */
#if ENABLE(ENCRYPTED_MEDIA)
    std::shared_ptr<SampleDecryptorHaiku> m_decryptor;
#endif
    PlaybackStallHaiku m_stall;

    const Ref<VideoPresenterHaiku> m_presenter;
    bool m_hasPicture { false };
    bool m_needsFrame { true }; /**< Show the next frame even before its time: at the beginning and after a seek. */
    bool m_isShowingFrame { false }; /**< The presenter has one to show that is not on the screen yet. */
    bool m_isUpdating { false };
    unsigned m_consecutiveShowErrors { 0 };
    uint32_t m_shownFrames { 0 };
    uint32_t m_showErrors { 0 };
    int64_t m_nextStatistics { 0 }; /**< MediaClockHaiku::systemTime(): when to log them while playing. */
    Logged m_logged;
    MediaPlayer::ReadyState m_reportedReadyState { MediaPlayer::ReadyState::HaveNothing };
    std::optional<int64_t> m_inputDeadline; /**< MediaClockHaiku::systemTime(); see isWaitingForInput(). Set while there is data for the current time. */

    std::optional<SeekTarget> m_lastSeekTarget; /**< Set while seeking. */
    bool m_isSeekEnqueued { false }; /**< The SourceBuffers go on from the target: its frame can come. */
    uint64_t m_seekID { 0 };
    std::optional<MediaTimePromise::AutoRejectProducer> m_seekPromise;
    MediaPlayer::NetworkState m_networkState { MediaPlayer::NetworkState::Empty };
    FloatSize m_naturalSize;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaPlayerPrivateHaikuMSE)
static bool isType(const WebCore::MediaPlayerPrivateInterface& player) { return player.mediaPlayerType() == WebCore::MediaPlayerType::HaikuMSE; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
