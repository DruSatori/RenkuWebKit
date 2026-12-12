/*
 * Copyright (C) 2014-2016 Haiku, Inc.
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

#include "config.h"
#include "MediaPlayerPrivateHaiku.h"

#if ENABLE(VIDEO)

#include "AV1Utilities.h"
#include "GraphicsContext.h"
#include "HEVCUtilities.h"
#include "NotImplemented.h"
#include "VP9Utilities.h"
#include "wtf/text/CString.h"
#include "wtf/NeverDestroyed.h"
#include <wtf/URL.h>

#include <support/Autolock.h>
#include <support/Locker.h>
#include <Bitmap.h>
#include <DataIO.h>
#include <Entry.h>
#include <HttpRequest.h>
#include <MediaDefs.h>
#include <MediaFile.h>
#include <MediaTrack.h>
#include <SoundPlayer.h>
#include <View.h>
#include <OS.h>
#include <cmath>


namespace WebCore {

class MediaPlayerFactoryHaiku final : public MediaPlayerFactory {
private:
    MediaPlayerEnums::MediaEngineIdentifier identifier() const final { return MediaPlayerEnums::MediaEngineIdentifier::Haiku; };

    Ref<MediaPlayerPrivateInterface> createMediaEnginePlayer(MediaPlayer& player) const final
    {
        return adoptRef(* new MediaPlayerPrivate(player));
    }

    void getSupportedTypes(HashSet<String>& types) const final
    {
        return MediaPlayerPrivate::getSupportedTypes(types);
    }

    MediaPlayer::SupportsType supportsTypeAndCodecs(const MediaEngineSupportParameters& parameters) const final
    {
        return MediaPlayerPrivate::supportsType(parameters);
    }

    bool supportsKeySystem(const String& keySystem, const String& mimeType) const final
    {
        return false;
        //return MediaPlayerPrivate::supportsKeySystem(keySystem, mimeType);
    }
};

void MediaPlayerPrivate::registerMediaEngine(MediaEngineRegistrar registrar)
{
    registrar(makeUnique<MediaPlayerFactoryHaiku>());
}

MediaPlayerPrivate::MediaPlayerPrivate(MediaPlayer& player)
    : m_didReceiveData(false)
    , m_mediaFile(nullptr)
    , m_audioTrack(nullptr)
    , m_videoTrack(nullptr)
    , m_soundPlayer(nullptr)
    , m_frameBuffer(nullptr)
    , m_player(player)
    , m_networkState(MediaPlayer::NetworkState::Empty)
    , m_readyState(MediaPlayer::ReadyState::HaveNothing)
    , m_volume(1.0)
    , m_currentTime(0.f)
    , m_duration(-1)
    , m_muted(false)
    , m_audioEnded(false)
    , m_videoEnded(false)
    , m_paused(true)
    , m_abort(false)
    , m_loadingThread(-1)
    , m_videoThread(-1)
{
}


MediaPlayerPrivate::~MediaPlayerPrivate()
{
    m_mediaLock.Lock();

    cancelLoad();
    delete m_frameBuffer;
    m_mediaLock.Unlock();
}

#if ENABLE(MEDIA_SOURCE)
void MediaPlayerPrivate::load(const URL& url, const LoadOptions&, WebCore::MediaSourcePrivateClient&)
{
    load(url.string());
}
#endif

void MediaPlayerPrivate::load(const String& url)
{
    m_mediaLock.Lock();
    cancelLoad();
    m_abort = false;
    m_url = url;

    m_loadingThread = spawn_thread(loadingThread, "media loader", B_NORMAL_PRIORITY, this);
    if (m_loadingThread >= 0)
        resume_thread(m_loadingThread);

    m_mediaLock.Unlock();
}


void MediaPlayerPrivate::cancelLoad()
{
    m_abort = true;

    // Do not hold the lock while waiting for threads, as they need it to finish
    if (m_loadingThread >= 0) {
        status_t status;
        wait_for_thread(m_loadingThread, &status);
        m_loadingThread = -1;
    }

    if (m_videoThread >= 0) {
        status_t status;
        wait_for_thread(m_videoThread, &status);
        m_videoThread = -1;
    }

    m_mediaLock.Lock();
    if (m_soundPlayer)
        m_soundPlayer->Stop();
    delete m_soundPlayer;
    m_soundPlayer = nullptr;

    delete m_mediaFile;
    m_mediaFile = nullptr;
    m_audioTrack = nullptr;
    m_videoTrack = nullptr;
    m_duration = -1;
    m_mediaLock.Unlock();
}


void MediaPlayerPrivate::prepareToPlay()
{
    // TODO should we seek the tracks to 0? reset m_currentTime? other things?
}

template<typename T>
static void scaleSamples(void* buffer, size_t size, float gain, float bias = 0)
{
    T* samples = static_cast<T*>(buffer);
    for (size_t i = 0; i < size / sizeof(T); i++)
        samples[i] = static_cast<T>((samples[i] - bias) * gain + bias);
}

/**
 * @brief Applies the element's volume (0 when muted) to one buffer of decoded samples.
 *
 * Done here rather than with BSoundPlayer::SetVolume(), which sets this player's input gain in the
 * system mixer: that gain bottoms out at the mixer's minimum (not silence), and the mixer slider
 * belongs to the user.
 */
static void applyGain(void* buffer, size_t size, uint32 format, float gain)
{
    if (gain >= 1.f)
        return;
    switch (format) {
    case media_raw_audio_format::B_AUDIO_FLOAT:
        scaleSamples<float>(buffer, size, gain);
        break;
    case media_raw_audio_format::B_AUDIO_DOUBLE:
        scaleSamples<double>(buffer, size, gain);
        break;
    case media_raw_audio_format::B_AUDIO_INT:
        scaleSamples<int32>(buffer, size, gain);
        break;
    case media_raw_audio_format::B_AUDIO_SHORT:
        scaleSamples<int16>(buffer, size, gain);
        break;
    case media_raw_audio_format::B_AUDIO_CHAR:
        scaleSamples<int8>(buffer, size, gain);
        break;
    case media_raw_audio_format::B_AUDIO_UCHAR:
        scaleSamples<uint8>(buffer, size, gain, 128);
        break;
    }
}

void MediaPlayerPrivate::playCallback(void* cookie, void* buffer,
    size_t size, const media_raw_audio_format& format)
{
    MediaPlayerPrivate* player = (MediaPlayerPrivate*)cookie;

    if (!player->m_mediaLock.Lock())
        return;

    if (player->m_audioTrack && !player->m_audioEnded) {
        player->m_currentTime = player->m_audioTrack->CurrentTime() / 1000000.f;

        int64 size64;
        if (player->m_audioTrack->ReadFrames(buffer, &size64) == B_OK)
            applyGain(buffer, size, format.format, player->m_muted ? 0.f : player->m_volume);
        else {
            // End of stream: keep the track and the sound player, so that duration stays valid and a seek
            // (loop, or the user) resumes from the new position. Do not read again until then: the ffmpeg
            // decoders return spurious B_NO_MEMORY errors when read past the end.
            player->m_audioEnded = true;
            player->m_currentTime = player->m_duration / 1000000.f;
            player->reportEnded();
        }
    }
    if (player->m_audioTrack && player->m_audioEnded)
        memset(buffer, format.format == media_raw_audio_format::B_AUDIO_UCHAR ? 128 : 0, size);
    player->m_mediaLock.Unlock();
}

/** @brief Tells the element that the end of the stream was reached. */
void MediaPlayerPrivate::reportEnded()
{
    callOnMainThread([p = WeakPtr(this)] {
        if (p)
            p->m_player.timeChanged();
    });
}


status_t MediaPlayerPrivate::loadingThread(void* cookie)
{
    MediaPlayerPrivate* player = (MediaPlayerPrivate*)cookie;
    player->IdentifyTracks(player->m_url);

    if (player->m_abort)
        return B_OK;

    callOnMainThread([player = WeakPtr(player)] {
        if (!player)
            return;

        if (player->m_mediaFile && player->m_mediaFile->InitCheck() == B_OK) {
            player->m_player.characteristicChanged();
            player->m_player.durationChanged();
            player->m_player.sizeChanged();
            player->m_player.firstVideoFrameAvailable();

            player->m_readyState = MediaPlayer::ReadyState::HaveEnoughData;
            player->m_networkState = MediaPlayer::NetworkState::Loaded;
        } else {
            player->m_readyState = MediaPlayer::ReadyState::HaveMetadata;
            player->m_networkState = MediaPlayer::NetworkState::FormatError;
        }
        player->m_player.networkStateChanged();
        player->m_player.readyStateChanged();
    });

    return B_OK;
}

status_t MediaPlayerPrivate::videoThread(void* cookie)
{
    MediaPlayerPrivate* player = (MediaPlayerPrivate*)cookie;
    bigtime_t startTime = system_time();
    bigtime_t startMediaTime = 0;
    float lastObservedTime = 0;

    while (!player->m_abort) {
        if (player->m_paused) {
            snooze(10000);
            startTime = system_time();
            startMediaTime = (bigtime_t)(player->m_currentTime * 1000000);
            lastObservedTime = player->m_currentTime;
            continue;
        }

        // Not m_mediaLock: playCallback() must not wait for a video frame to decode.
        if (!player->m_videoLock.Lock())
            continue;

        if (player->m_videoTrack) {
            // Without audio only this thread and seekToTarget() write m_currentTime, so a change is a seek.
            // At the end the clock holds still until one.
            if (player->m_currentTime != lastObservedTime || player->m_videoEnded) {
                startTime = system_time();
                startMediaTime = (bigtime_t)(player->m_currentTime * 1000000);
            }

            bigtime_t videoTime = player->m_videoTrack->CurrentTime();
            bigtime_t audioTime;

            // With an audio track, playCallback() owns m_currentTime; the video only follows it.
            if (player->m_audioTrack)
                audioTime = player->m_audioTrack->CurrentTime();
            else {
                audioTime = startMediaTime + (player->m_videoEnded ? 0 : system_time() - startTime);
                // The last frame ends at the duration, so no read fails at the end: report it from the clock.
                bool atEnd = player->m_duration > 0 && audioTime >= player->m_duration;
                if (atEnd)
                    audioTime = player->m_duration;
                player->m_currentTime = audioTime / 1000000.f;
                if (atEnd && !player->m_videoEnded) {
                    player->m_videoEnded = true;
                    player->reportEnded();
                }
            }
            lastObservedTime = player->m_currentTime;

            if (videoTime < audioTime && !player->m_videoEnded) {
                int64 count;
                if (player->m_videoTrack->ReadFrames(player->m_frameBuffer->Bits(), &count) == B_OK) {
                    callOnMainThread([player = WeakPtr(player)] {
                        if (player)
                            player->m_player.repaint();
                    });
                } else {
                    // End of stream: keep the track so a seek can resume it, and stop reading until then.
                    player->m_videoEnded = true;
                    if (!player->m_audioTrack) {
                        if (player->m_duration > 0)
                            player->m_currentTime = player->m_duration / 1000000.f;
                        player->reportEnded();
                    }
                }
            } else {
                snooze(5000);
            }
        }
        player->m_videoLock.Unlock();
        snooze(1000);
    }

    return B_OK;
}




void MediaPlayerPrivate::play()
{
    if (m_soundPlayer)
        m_soundPlayer->Start();
    m_paused = false;
}

void MediaPlayerPrivate::pause()
{
    if (m_soundPlayer)
        m_soundPlayer->Stop(false);
    m_paused = true;
}

FloatSize MediaPlayerPrivate::naturalSize() const
{
    if (!m_frameBuffer)
        return FloatSize(0,0);

    BRect r(m_frameBuffer->Bounds());
    return FloatSize(r.Width() + 1, r.Height() + 1);
}

bool MediaPlayerPrivate::hasAudio() const
{
    return m_audioTrack;
}

bool MediaPlayerPrivate::hasVideo() const
{
    return m_videoTrack;
}

void MediaPlayerPrivate::setPageIsVisible(bool)
{
    notImplemented();
}

WTF::MediaTime MediaPlayerPrivate::duration() const
{
    if (m_duration < 0)
        return WTF::MediaTime::invalidTime();
    return WTF::MediaTime::createWithDouble(m_duration / 1000000.f);
}

WTF::MediaTime MediaPlayerPrivate::currentTime() const
{
    return WTF::MediaTime::createWithDouble(m_currentTime);
}

Ref<MediaTimePromise> MediaPlayerPrivate::seekToTarget(const SeekTarget& time)
{
    BAutolock locker(m_mediaLock);
    BAutolock videoLocker(m_videoLock);
    if (!locker.IsLocked() || !videoLocker.IsLocked())
        return MediaTimePromise::createAndReject(PlatformMediaError::Cancelled);

    bigtime_t newTime = (bigtime_t)(time.time.toDouble() * 1000000);
    if (m_videoTrack)
        m_videoTrack->SeekToTime(&newTime);
    if (m_audioTrack)
        m_audioTrack->SeekToTime(&newTime);

    m_currentTime = newTime / 1000000.f;
    m_audioEnded = false;
    m_videoEnded = false;

    if (m_paused && m_videoTrack && m_frameBuffer) {
        int64 count;
        if (m_videoTrack->ReadFrames(m_frameBuffer->Bits(), &count) == B_OK) {
            callOnMainThread([p = WeakPtr(this)] {
                if (p)
                    p->m_player.repaint();
            });
        }
    }
    m_player.timeChanged();
    return MediaTimePromise::createAndResolve(MediaTime::createWithDouble(m_currentTime));
}


bool MediaPlayerPrivate::paused() const
{
    return m_paused;
}

void MediaPlayerPrivate::setVolume(float volume)
{
    m_volume = volume; // applied by playCallback()
}

void MediaPlayerPrivate::setMuted(bool muted)
{
    m_muted = muted; // applied by playCallback()
}

MediaPlayer::NetworkState MediaPlayerPrivate::networkState() const
{
    return m_networkState;
}

MediaPlayer::ReadyState MediaPlayerPrivate::readyState() const
{
    return m_readyState;
}

PlatformTimeRanges& MediaPlayerPrivate::buffered() const
{
    notImplemented();
    static PlatformTimeRanges ranges;
    return ranges;
}

bool MediaPlayerPrivate::didLoadingProgress() const
{
    bool progress = m_didReceiveData;
    m_didReceiveData = false;
    return progress;
}

void MediaPlayerPrivate::paint(GraphicsContext& context, const FloatRect& r)
{
    if (context.paintingDisabled())
        return;

    if (m_frameBuffer) {
        BView* target = context.platformContext();
        target->PushState(); // GraphicsContextHaiku relies on the view staying in B_OP_ALPHA
        target->SetDrawingMode(B_OP_COPY);
        // Frames are scaled to the element's box: filter them, or scaling is nearest-neighbour.
        target->DrawBitmap(m_frameBuffer, m_frameBuffer->Bounds(), r, B_FILTER_BITMAP_BILINEAR);
        target->PopState();
    }
}

// #pragma mark - private methods

void MediaPlayerPrivate::IdentifyTracks(const String& url)
{
    // TODO something here is blocking inside the Media Kit. We should rework
    // things so that this is run in a separate thread (Media Thread?). This
    // would avoid the annoying freeze whenever a media is being loaded.
    URL mediaURL { url };
    if (mediaURL.protocolIsFile()) {
        // Open local files directly: BMediaFile(BUrl) streams them through http_streamer's BAdapterIO,
        // where a read across the end of the data waits out a 10 s timeout and fails, so an MP4 with
        // its moov atom at the end needed ~40 s to fail with "moov atom not found".
        entry_ref ref;
        get_ref_for_path(makeUTF8CString(mediaURL.fileSystemPath()).legacyCStringPointer(), &ref);
        m_mediaFile = new BMediaFile(&ref);
    } else {
#if B_HAIKU_VERSION <= B_HAIKU_VERSION_1_BETA_5
        m_mediaFile = new BMediaFile(BUrl(makeUTF8CString(url).legacyCStringPointer()));
#else
        m_mediaFile = new BMediaFile(BUrl(makeUTF8CString(url).legacyCStringPointer(), false));
#endif
    }

    if (m_mediaFile->InitCheck() == B_OK) {
        for (int i = m_mediaFile->CountTracks() - 1; i >= 0; i--)
        {
            BMediaTrack* track = m_mediaFile->TrackAt(i);

            media_format format;
            track->DecodedFormat(&format);

            if (format.IsVideo()) {
                if (m_videoTrack)
                    continue;
                m_videoTrack = track;

                m_frameBuffer = new BBitmap(
                    BRect(0, 0, format.Width() - 1, format.Height() - 1),
                    B_RGB32);

                if (m_audioTrack)
                    break;
            }

            if (format.IsAudio()) {
                if (m_audioTrack)
                    continue;
                m_audioTrack = track;

                m_soundPlayer = new BSoundPlayer(&format.u.raw_audio,
                    "HTML5 Audio", playCallback, NULL, this);
                if (!m_paused)
                    m_soundPlayer->Start();

                if (m_videoTrack && m_audioTrack)
                    break;
            }

        }

        // Cached: BMediaTrack::Duration() takes the stream's reader lock, which a read waiting for network data holds.
        if (BMediaTrack* track = m_audioTrack ? m_audioTrack : m_videoTrack)
            m_duration = track->Duration();

        if (m_videoTrack) {
            m_videoThread = spawn_thread(videoThread, "video decoder", B_NORMAL_PRIORITY, this);
            if (m_videoThread >= 0)
                resume_thread(m_videoThread);
        }
    }
}



// #pragma mark - static methods

static HashSet<String> mimeTypeCache()
{
    static NeverDestroyed<HashSet<String>> cache;
    static bool typeListInitialized = false;

    if (typeListInitialized)
        return cache;

    int32 cookie = 0;
    media_file_format mfi;

    // Add the types the Haiku Media Kit add-ons advertise support for
    while(get_next_file_format(&cookie, &mfi) == B_OK) {
        cache.get().add(String::fromUTF8(mfi.mime_type));
    }

    typeListInitialized = true;
    return cache;
}

void MediaPlayerPrivate::getSupportedTypes(HashSet<String>& types)
{
    types = mimeTypeCache();
}

/**
 * @brief Whether the Media Kit can decode one RFC 6381 codec string (e.g. "avc1.4d401e", "vp09.00.10.08").
 *
 * shortcut: a fixed list verified to decode through the ffmpeg media plugin (libavcodec 60 + dav1d) on
 * RenkuOS, not a live query: the plugin registers its decoders only as {B_MISC_FORMAT_FAMILY, 'ffmp',
 * AVCodecID}, whose numbering differs between ffmpeg majors, and lists hwaccel-only decoders too.
 * Re-verify when the ffmpeg package changes major version.
 */
static bool canDecodeCodec(StringView codec)
{
    if (codec.startsWith("avc1."_s))
        return !!parseAVCCodecParameters(codec);
    if (codec.startsWith("hev1."_s) || codec.startsWith("hvc1."_s))
        return !!parseHEVCCodecParameters(codec);
    if (codec.startsWith("av01."_s)) {
        auto av1 = parseAV1CodecParameters(codec);
        return av1 && av1->bitDepth <= 10; // 12-bit was not verified
    }
    if (codec.startsWith("vp"_s)) {
        // "vp8", "vp9", "vp8.0", "vp9.0", "vp08.*", "vp09.*"
        auto vp = parseVPCodecParameters(codec);
        return vp && vp->bitDepth <= 10; // 12-bit was not verified
    }

    static constexpr ASCIILiteral audioCodecs[] = {
        "mp4a.40.2"_s, "mp4a.40.5"_s, "mp4a.40.29"_s, // AAC LC, HE-AAC, HE-AAC v2
        "mp4a.69"_s, "mp4a.6b"_s, "mp3"_s,
        "opus"_s, "vorbis"_s, "flac"_s,
    };
    for (auto audioCodec : audioCodecs) {
        if (equalIgnoringASCIICase(codec, audioCodec))
            return true;
    }
    return false;
}

MediaPlayer::SupportsType MediaPlayerPrivate::supportsType(const MediaEngineSupportParameters& parameters)
{
    if (!parameters.type)
        return MediaPlayer::SupportsType::IsNotSupported;

    if (!mimeTypeCache().contains(parameters.type->essence()))
        return MediaPlayer::SupportsType::IsNotSupported;

    // spec says we should not return "probably" if the codecs string is empty
    auto codecs = parameters.type->codecs();
    if (codecs.isEmpty())
        return MediaPlayer::SupportsType::MayBeSupported;

    for (auto& codec : codecs) {
        if (!canDecodeCodec(codec))
            return MediaPlayer::SupportsType::IsNotSupported;
    }
    return MediaPlayer::SupportsType::IsSupported;
}

ColorSpace MediaPlayerPrivate::colorSpace()
{
    return ColorSpace::SRGB();
}

}

#endif
