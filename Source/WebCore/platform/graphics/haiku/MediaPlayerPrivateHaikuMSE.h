/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "MediaPlayerPrivate.h"
#include <wtf/MediaTime.h>
#include <wtf/RefCounted.h>
#include <wtf/WeakPtr.h>

namespace WebCore {

class MediaSourcePrivateHaiku;

/**
 * @brief Media engine for Media Source Extensions on Haiku (MediaPlayerEnums::MediaEngineIdentifier::HaikuMSE).
 *
 * A separate engine from the progressive MediaPlayerPrivate (MediaPlayerPrivateHaiku.cpp), as on the other ports
 * (GStreamerMSE, AVFoundationMSE, MockMSE): that one is built around one BMediaFile and its reader threads, this
 * one around MediaSourcePrivateHaiku / SourceBufferPrivateHaiku, which demux appended fMP4 and WebM with FFmpeg
 * (MediaSourceDemuxerHaiku) into WebCore's generic SourceBufferPrivate sample store. Everything runs on the main
 * thread.
 *
 * Milestone 1: SourceBuffer parsing, buffered ranges, duration, remove() and eviction work; decoding and rendering
 * do not exist yet. play() therefore fails the element with a decode error ("not playable yet") instead of
 * pretending to play; readyState still follows the buffered data, and seeking within it completes.
 *
 * Until playback works, isMediaSourceEnabledByDefault() turns MSE off: window.MediaSource does not exist and supportsType()
 * answers IsNotSupported for everything, so that sites keep using their progressive fallback.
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
    void setNaturalSize(const FloatSize&);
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
    void setPageIsVisible(bool) final { }
    MediaTime duration() const final;
    MediaTime currentTime() const final;
    bool timeIsProgressing() const final { return false; }
    Ref<MediaTimePromise> seekToTarget(const SeekTarget&) final;
    bool paused() const final { return true; }
    MediaPlayer::NetworkState networkState() const final { return m_networkState; }
    MediaPlayer::ReadyState readyState() const final;
    void readyStateFromMediaSourceChanged() final;
    void characteristicsFromMediaSourceChanged() final;
    void seekableRangesFromMediaSourceChanged() final;
    void mediaSourceHasRetrievedAllData() final;
    MediaTime maxTimeSeekable() const final { return duration(); }
    const PlatformTimeRanges& buffered() const final;
    bool didLoadingProgress() const final { return false; }
    void paint(GraphicsContext&, const FloatRect&) final { }
    ColorSpace colorSpace() final;

    void setNetworkState(MediaPlayer::NetworkState);

    ThreadSafeWeakPtr<MediaPlayer> m_player;
    RefPtr<MediaSourcePrivateHaiku> m_mediaSourcePrivate;
    MediaTime m_currentTime { MediaTime::zeroTime() };
    std::optional<SeekTarget> m_lastSeekTarget;
    std::optional<MediaTimePromise::AutoRejectProducer> m_seekPromise;
    MediaPlayer::NetworkState m_networkState { MediaPlayer::NetworkState::Empty };
    FloatSize m_naturalSize;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaPlayerPrivateHaikuMSE)
static bool isType(const WebCore::MediaPlayerPrivateInterface& player) { return player.mediaPlayerType() == WebCore::MediaPlayerType::HaikuMSE; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
