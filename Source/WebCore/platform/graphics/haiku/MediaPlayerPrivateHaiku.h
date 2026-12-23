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
 * - "media teardown": started by cancelLoad(), joins the other threads and frees the Media Kit objects.
 *
 * cancelLoad() (also run by load() and the destructor) only sets the pipeline's abort flag and hands its reference to
 * "media teardown", so the main thread never waits for a thread, a network read or the BSoundPlayer to stop. The media
 * threads never touch this object: they post to the main thread, which checks that the player still exists and still
 * uses the same pipeline.
 *
 * Locks (Pipeline): mediaLock covers the audio track's reads and seeks; videoLock covers the video track and the
 * frame bitmap's contents; controlLock covers the BSoundPlayer pointer and the paused flag's handshake with it.
 * Lock order: mediaLock, then videoLock. controlLock is never held together with another lock, never taken by
 * playCallback and never held across a Media Kit read, so play()/pause() on the main thread cannot wait for the
 * network. mediaLock and videoLock can be held across network reads; on the main thread only seekToTarget takes them.
 * No lock is held while stopping or deleting the BSoundPlayer or waiting for a thread, and playCallback only
 * try-locks mediaLock.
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
};


}

#endif
#endif
