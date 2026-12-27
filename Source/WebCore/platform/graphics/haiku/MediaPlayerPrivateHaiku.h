/*
 * Copyright (C) 2014 Haiku, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * aint with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#ifndef MediaPlayerPrivateHaiku_h
#define MediaPlayerPrivateHaiku_h
#if ENABLE(VIDEO)

#include "MediaPlayerPrivate.h"

#include <wtf/WeakPtr.h>

#include <Locker.h>
#include <ObjectList.h>
#include <private/netservices/UrlProtocolAsynchronousListener.h>

class BBitmap;
class BDataIO;
class BMediaFile;
class BMediaTrack;
class BSoundPlayer;
struct media_raw_audio_format;

namespace WebCore {

class MediaPlayerFactoryHaiku;

/**
 * @brief Media Kit backend for HTMLMediaElement.
 *
 * Threading: each load() creates a Pipeline (MediaPlayerPrivateHaiku.cpp), a ThreadSafeRefCounted object that owns
 * the BMediaFile, tracks, BSoundPlayer and frame bitmap, and is shared by:
 * - the main thread: everything in this class; reaches the pipeline only through m_pipeline;
 * - "media loader": opens the file (can block on the network for tens of seconds) and publishes the tracks;
 * - "video decoder": decodes frames into the frame bitmap and keeps the clock without audio;
 * - the BSoundPlayer node thread: Pipeline::playCallback, which decodes audio and owns the clock with audio;
 * - "media seek": started by seekToTarget() when none runs; performs the latest requested seek, settles its promise
 *   through seekCompleted() and exits when no request is left;
 * - "media audio": started on the first play() when the BSoundPlayer failed at load; tries once more to create one;
 * - "media teardown": started by cancelLoad(), joins the other threads and frees the Media Kit objects. Process-wide,
 *   a new BSoundPlayer waits up to 2 s for those of aborted pipelines to be deleted, so that they rarely overlap.
 *
 * cancelLoad() (also run by load() and the destructor) only sets the pipeline's abort flag and hands its reference to
 * "media teardown", so the main thread never waits for a thread, a network read or the BSoundPlayer to stop. The media
 * threads never touch this object: they post to the main thread, which checks that the player still exists and still
 * uses the same pipeline.
 *
 * Locks (Pipeline): mediaLock covers the audio track's reads and seeks; videoLock covers the video track and the
 * frame bitmap's contents; controlLock covers the BSoundPlayer pointer and the paused flag's handshake with it;
 * seekLock covers the seek request. Lock order: mediaLock, then videoLock. controlLock and seekLock are never held
 * together with another lock, never taken by playCallback and never held across a Media Kit read, so play(), pause()
 * and seekToTarget() on the main thread cannot wait for the network. mediaLock and videoLock can be held across
 * network reads; the main thread never takes them.
 * No lock is held while stopping or deleting the BSoundPlayer or waiting for a thread, and playCallback only
 * try-locks mediaLock.
 *
 * A failed read before the end of a network stream is a stall, not the end: the element goes to HaveCurrentData and
 * Loading (`waiting`), the track is sought back and read again every second, and HaveEnoughData and Loaded return
 * once a read succeeds (`playing`). After 30 s of failures of the track driving playback (audio if any, else video) it
 * becomes a NetworkError; a stalled video track beside working audio keeps retrying. See Pipeline::handleReadError.
 *
 * Diagnostics: set WEBKIT_MEDIA_DEBUG=1 to log opens, tracks, read errors, stalls and teardowns to stderr.
 */
class MediaPlayerPrivate
    : public MediaPlayerPrivateInterface
    , public CanMakeWeakPtr<MediaPlayerPrivate>
    , public RefCounted<MediaPlayerPrivate>
{
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(MediaPlayerPrivate);
public:
        void ref() const final { RefCounted::ref(); }
        void deref() const final { RefCounted::deref(); }


        friend class MediaPlayerFactoryHaiku;

        static void registerMediaEngine(MediaEngineRegistrar);

        MediaPlayerPrivate(MediaPlayer&);
        MediaPlayerPrivate() = delete;

        ~MediaPlayerPrivate();

        void load(const String& url) override;
#if ENABLE(MEDIA_SOURCE)
        void load(const URL& url, const LoadOptions&, MediaSourcePrivateClient&) override;
#endif
        void cancelLoad() override;

        void prepareToPlay() override;

        void play() override;
        void pause() override;

        FloatSize naturalSize() const override;
        bool hasAudio() const override;
        bool hasVideo() const override;

        void setPageIsVisible(bool) override;

        WTF::MediaTime duration() const override;
        WTF::MediaTime currentTime() const override;

        Ref<MediaTimePromise> seekToTarget(const SeekTarget&) final;
        bool paused() const override;

        void setVolume(float) override;
        void setMuted(bool) override;

        MediaPlayer::NetworkState networkState() const override;
        MediaPlayer::ReadyState readyState() const override;

        WTF::MediaTime maxTimeSeekable() const override { return duration(); }

        PlatformTimeRanges& buffered() const override;
        bool didLoadingProgress() const override;

        void paint(GraphicsContext&, const FloatRect&) override;
        ColorSpace colorSpace() override;

    constexpr MediaPlayerType mediaPlayerType() const final { return MediaPlayerType::Haiku; }
private:
    private:
        class Pipeline;

        // engine support
        static void getSupportedTypes(WTF::HashSet<WTF::String>&);
        static MediaPlayer::SupportsType supportsType(const MediaEngineSupportParameters&);

        void updateStallState(Pipeline&);
        void seekCompleted(uint64_t id, std::optional<float> reached);

        // All members are main-thread only.
        mutable bool m_didReceiveData;
        RefPtr<Pipeline> m_pipeline; // the current load's, null after cancelLoad()
        BBitmap* m_frameBuffer; // m_pipeline's, set once its tracks are known
        bool m_hasAudio;
        bool m_hasVideo;

        MediaPlayer& m_player;
        MediaPlayer::NetworkState m_networkState;
        MediaPlayer::ReadyState m_readyState;

        float m_volume;
        float m_timeWithoutPipeline; // currentTime() while there is no m_pipeline
        bool m_muted;
        bool m_paused;

        // The pending seek, until the seek worker reports seek number m_seekID done; currentTime() is m_seekTime.
        std::optional<MediaTimePromise::AutoRejectProducer> m_seekPromise;
        uint64_t m_seekID { 0 };
        float m_seekTime { 0 };
        bool m_seeking { false };
};


}

#endif
#endif
