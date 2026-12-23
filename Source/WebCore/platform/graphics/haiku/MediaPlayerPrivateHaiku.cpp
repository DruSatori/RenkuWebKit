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
#include <atomic>
#include <cmath>
#include <utility>
#include <wtf/Function.h>
#include <wtf/MainThread.h>
#include <wtf/ThreadSafeRefCounted.h>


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

/**
 * @brief One load's Media Kit objects and the state its threads share (see the class comment in the header).
 *
 * The loader, video decoder and teardown threads each own a reference. playCallback gets a raw pointer as its cookie,
 * which stays valid because the teardown thread keeps its reference until the BSoundPlayer has been deleted.
 *
 * Ownership of the pointers: the loader creates them and publishes them under both locks; after that only the
 * teardown thread changes them, once the loader has finished. mediaLock covers audioTrack reads and seeks;
 * videoLock covers videoTrack and the contents of frameBuffer; controlLock covers soundPlayer and the paused
 * handshake with it (Start()/Stop(false) only, which do not wait for playCallback()).
 */
class MediaPlayerPrivate::Pipeline : public ThreadSafeRefCounted<Pipeline> {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(Pipeline);
public:
    Pipeline(MediaPlayerPrivate& player, const String& url)
        : owner(&player)
        , url(url.isolatedCopy())
        , volume(player.m_volume)
        , muted(player.m_muted)
        , paused(player.m_paused)
    {
    }

    static status_t loadingThread(void* cookie);
    static status_t videoThread(void* cookie);
    static status_t teardownThread(void* cookie);
    static void playCallback(void*, void*, size_t, const media_raw_audio_format&);

    void setPaused(bool);
    bool seek(bigtime_t& time);
    void shutDown();

    const WeakPtr<MediaPlayerPrivate> owner; // created on the main thread, dereferenced only there
    const String url;
    thread_id loaderThread { -1 }; // set by the main thread before the loader runs
    thread_id videoThreadID { -1 }; // set by the loader

    BLocker mediaLock;
    BLocker videoLock;
    BLocker controlLock; // never taken by playCallback() nor held across a Media Kit read
    BMediaFile* mediaFile { nullptr };
    BMediaTrack* audioTrack { nullptr };
    BMediaTrack* videoTrack { nullptr };
    BSoundPlayer* soundPlayer { nullptr };
    BBitmap* frameBuffer { nullptr };

    std::atomic<bool> abort { false };
    std::atomic<float> volume;
    std::atomic<bool> muted;
    std::atomic<bool> paused;
    std::atomic<bool> audioEnded { false };
    std::atomic<bool> videoEnded { false };
    std::atomic<float> currentTime { 0.f };
    std::atomic<bigtime_t> duration { -1 }; // -1 until the tracks are known

private:
    MediaPlayer::NetworkState identifyTracks();
    void decodeVideo();
    status_t readVideoFrame();
    void callOnOwner(Function<void(MediaPlayerPrivate&, Pipeline&)>&&);
    void reportEnded();
    void reportDecodeError();
    void repaint();
};

/** @brief Runs @a task on the main thread, unless the player is gone or has moved on to another load. */
void MediaPlayerPrivate::Pipeline::callOnOwner(Function<void(MediaPlayerPrivate&, Pipeline&)>&& task)
{
    callOnMainThread([pipeline = Ref { *this }, task = WTF::move(task)] {
        MediaPlayerPrivate* player = pipeline->owner.get();
        if (player && player->m_pipeline.get() == pipeline.ptr())
            task(*player, pipeline.get());
    });
}

/** @brief Tells the element that the end of the stream was reached. */
void MediaPlayerPrivate::Pipeline::reportEnded()
{
    callOnOwner([](MediaPlayerPrivate& player, Pipeline&) {
        player.m_player.timeChanged();
    });
}

void MediaPlayerPrivate::Pipeline::reportDecodeError()
{
    callOnOwner([](MediaPlayerPrivate& player, Pipeline&) {
        player.m_networkState = MediaPlayer::NetworkState::DecodeError;
        player.m_player.networkStateChanged();
    });
}

void MediaPlayerPrivate::Pipeline::repaint()
{
    callOnOwner([](MediaPlayerPrivate& player, Pipeline&) {
        player.m_player.repaint();
    });
}

MediaPlayerPrivate::MediaPlayerPrivate(MediaPlayer& player)
    : m_didReceiveData(false)
    , m_frameBuffer(nullptr)
    , m_hasAudio(false)
    , m_hasVideo(false)
    , m_player(player)
    , m_networkState(MediaPlayer::NetworkState::Empty)
    , m_readyState(MediaPlayer::ReadyState::HaveNothing)
    , m_volume(1.0)
    , m_timeWithoutPipeline(0.f)
    , m_muted(false)
    , m_paused(true)
{
}


MediaPlayerPrivate::~MediaPlayerPrivate()
{
    cancelLoad();
}

#if ENABLE(MEDIA_SOURCE)
void MediaPlayerPrivate::load(const URL& url, const LoadOptions&, WebCore::MediaSourcePrivateClient&)
{
    load(url.string());
}
#endif

void MediaPlayerPrivate::load(const String& url)
{
    cancelLoad();

    Ref pipeline = adoptRef(*new Pipeline(*this, url));
    m_pipeline = pipeline.copyRef();

    pipeline->ref(); // the loader's, adopted by loadingThread()
    thread_id thread = spawn_thread(Pipeline::loadingThread, "media loader", B_NORMAL_PRIORITY, pipeline.ptr());
    if (thread < 0) {
        pipeline->deref();
        return;
    }
    pipeline->loaderThread = thread;
    resume_thread(thread);
}


void MediaPlayerPrivate::cancelLoad()
{
    RefPtr pipeline = std::exchange(m_pipeline, nullptr);
    m_frameBuffer = nullptr;
    m_hasAudio = false;
    m_hasVideo = false;
    if (!pipeline)
        return;

    m_timeWithoutPipeline = pipeline->currentTime;
    pipeline->abort = true;

    // Do not wait here: the loader can be stuck opening a URL for tens of seconds, and stopping the sound player
    // waits for a callback that may be stuck in a network read. The teardown thread takes over our reference.
    Pipeline* detached = pipeline.leakRef();
    thread_id thread = spawn_thread(Pipeline::teardownThread, "media teardown", B_NORMAL_PRIORITY, detached);
    if (thread < 0) {
        // Out of threads: tear down here. Still without holding any lock, so this cannot deadlock.
        adoptRef(*detached)->shutDown();
        return;
    }
    resume_thread(thread);
}

status_t MediaPlayerPrivate::Pipeline::teardownThread(void* cookie)
{
    Ref pipeline = adoptRef(*static_cast<Pipeline*>(cookie));
    pipeline->shutDown();
    return B_OK;
}

/** @brief Stops all threads of an aborted pipeline and frees its Media Kit objects. Not on the main thread. */
void MediaPlayerPrivate::Pipeline::shutDown()
{
    ASSERT(abort);
    status_t status;

    // After this, nothing else publishes a sound player or a video thread.
    if (loaderThread >= 0)
        wait_for_thread(loaderThread, &status);

    // Without any lock held: deleting the sound player waits for its node thread, which may be in playCallback().
    BSoundPlayer* sound;
    {
        BAutolock locker(controlLock);
        sound = std::exchange(soundPlayer, nullptr);
    }
    if (sound) {
        sound->Stop();
        delete sound;
    }

    if (videoThreadID >= 0)
        wait_for_thread(videoThreadID, &status);

    BAutolock locker(mediaLock);
    BAutolock videoLocker(videoLock);
    audioTrack = nullptr;
    videoTrack = nullptr;
    delete mediaFile;
    mediaFile = nullptr;
    delete frameBuffer;
    frameBuffer = nullptr;
}


void MediaPlayerPrivate::prepareToPlay()
{
    // TODO should we seek the tracks to 0? reset m_currentTime? other things?
}

void MediaPlayerPrivate::Pipeline::playCallback(void* cookie, void* buffer,
    size_t size, const media_raw_audio_format& format)
{
    Pipeline* pipeline = static_cast<Pipeline*>(cookie);
    bool filled = false;

    // Never wait for mediaLock: this is the node's real-time thread, and the teardown waits for it to return.
    if (!pipeline->abort && pipeline->mediaLock.LockWithTimeout(0) == B_OK) {
        if (pipeline->audioTrack && !pipeline->audioEnded) {
            pipeline->currentTime = pipeline->audioTrack->CurrentTime() / 1000000.f;

            int64 size64;
            if (pipeline->audioTrack->ReadFrames(buffer, &size64) == B_OK) {
                applyGain(buffer, size, format.format, pipeline->muted ? 0.f : pipeline->volume.load());
                filled = true;
            } else {
                // End of stream: keep the track and the sound player, so that duration stays valid and a seek
                // (loop, or the user) resumes from the new position. Do not read again until then: the ffmpeg
                // decoders return spurious B_NO_MEMORY errors when read past the end.
                pipeline->audioEnded = true;
                pipeline->currentTime = pipeline->duration / 1000000.f;
                pipeline->reportEnded();
            }
        }
        pipeline->mediaLock.Unlock();
    }
    if (!filled)
        memset(buffer, format.format == media_raw_audio_format::B_AUDIO_UCHAR ? 128 : 0, size);
}


status_t MediaPlayerPrivate::Pipeline::loadingThread(void* cookie)
{
    Ref pipeline = adoptRef(*static_cast<Pipeline*>(cookie));
    MediaPlayer::NetworkState state = pipeline->identifyTracks();

    if (pipeline->abort)
        return B_OK;

    pipeline->callOnOwner([state](MediaPlayerPrivate& player, Pipeline& loaded) {
        if (state == MediaPlayer::NetworkState::Loaded) {
            // The loader has finished publishing, and only the teardown thread changes these after it.
            player.m_hasAudio = loaded.audioTrack;
            player.m_hasVideo = loaded.videoTrack;
            player.m_frameBuffer = loaded.frameBuffer;

            player.m_player.characteristicChanged();
            player.m_player.durationChanged();
            player.m_player.sizeChanged();
            player.m_player.firstVideoFrameAvailable();

            player.m_readyState = MediaPlayer::ReadyState::HaveEnoughData;
            player.m_networkState = MediaPlayer::NetworkState::Loaded;
        } else {
            player.m_readyState = MediaPlayer::ReadyState::HaveMetadata;
            player.m_networkState = state;
        }
        player.m_player.networkStateChanged();
        player.m_player.readyStateChanged();
    });

    return B_OK;
}

status_t MediaPlayerPrivate::Pipeline::videoThread(void* cookie)
{
    Ref pipeline = adoptRef(*static_cast<Pipeline*>(cookie));
    pipeline->decodeVideo();
    return B_OK;
}

/**
 * @brief Decodes the next frame into frameBuffer. videoLock must be held.
 *
 * BMediaTrack::ReadFrames() takes no buffer size: the decoder copies as many bytes as the frame it decoded needs.
 * A frame that does not match frameBuffer (e.g. after a mid-stream resolution change) is reported as B_BAD_DATA so
 * that the caller stops decoding instead of writing past the bitmap again; that first frame has already been
 * written, which only the decoder can prevent.
 *
 * @return B_OK, B_BAD_DATA for a frame that does not fit, or ReadFrames()'s error.
 */
status_t MediaPlayerPrivate::Pipeline::readVideoFrame()
{
    media_header header;
    memset(&header, 0, sizeof(header));
    int64 count;
    status_t status = videoTrack->ReadFrames(frameBuffer->Bits(), &count, &header);
    if (status != B_OK)
        return status;

    // Zero means the decoder did not say.
    const media_video_header& video = header.u.raw_video;
    if (header.size_used > (size_t)frameBuffer->BitsLength()
        || (video.bytes_per_row && video.bytes_per_row != (uint32)frameBuffer->BytesPerRow())
        || (video.display_line_count && video.display_line_count > (uint32)frameBuffer->Bounds().IntegerHeight() + 1))
        return B_BAD_DATA;
    return B_OK;
}

void MediaPlayerPrivate::Pipeline::decodeVideo()
{
    bigtime_t startTime = system_time();
    bigtime_t startMediaTime = 0;
    float lastObservedTime = 0;

    while (!abort) {
        if (paused) {
            snooze(10000);
            startTime = system_time();
            startMediaTime = (bigtime_t)(currentTime * 1000000);
            lastObservedTime = currentTime;
            continue;
        }

        // Not mediaLock: playCallback() must not wait for a video frame to decode.
        if (!videoLock.Lock())
            continue;

        if (videoTrack) {
            // Without audio only this thread and seek() write currentTime, so a change is a seek.
            // At the end the clock holds still until one.
            if (currentTime != lastObservedTime || videoEnded) {
                startTime = system_time();
                startMediaTime = (bigtime_t)(currentTime * 1000000);
            }

            bigtime_t videoTime = videoTrack->CurrentTime();
            bigtime_t audioTime;

            // With an audio track, playCallback() owns currentTime; the video only follows it.
            if (audioTrack)
                audioTime = audioTrack->CurrentTime();
            else {
                audioTime = startMediaTime + (videoEnded ? 0 : system_time() - startTime);
                // The last frame ends at the duration, so no read fails at the end: report it from the clock.
                bool atEnd = duration > 0 && audioTime >= duration;
                if (atEnd)
                    audioTime = duration;
                currentTime = audioTime / 1000000.f;
                if (atEnd && !videoEnded) {
                    videoEnded = true;
                    reportEnded();
                }
            }
            lastObservedTime = currentTime;

            if (videoTime < audioTime && !videoEnded) {
                status_t status = readVideoFrame();
                if (status == B_OK)
                    repaint();
                else if (status == B_BAD_DATA) {
                    videoEnded = true;
                    reportDecodeError();
                } else {
                    // End of stream: keep the track so a seek can resume it, and stop reading until then.
                    videoEnded = true;
                    if (!audioTrack) {
                        if (duration > 0)
                            currentTime = duration / 1000000.f;
                        reportEnded();
                    }
                }
            } else {
                snooze(5000);
            }
        }
        videoLock.Unlock();
        snooze(1000);
    }
}


void MediaPlayerPrivate::Pipeline::setPaused(bool pause)
{
    // controlLock, not mediaLock: playCallback() holds mediaLock across reads that can block on the network.
    BAutolock locker(controlLock);
    paused = pause;
    if (soundPlayer) {
        if (pause)
            soundPlayer->Stop(false);
        else
            soundPlayer->Start();
    }
}

void MediaPlayerPrivate::play()
{
    m_paused = false;
    if (m_pipeline)
        m_pipeline->setPaused(false);
}

void MediaPlayerPrivate::pause()
{
    m_paused = true;
    if (m_pipeline)
        m_pipeline->setPaused(true);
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
    return m_hasAudio;
}

bool MediaPlayerPrivate::hasVideo() const
{
    return m_hasVideo;
}

void MediaPlayerPrivate::setPageIsVisible(bool)
{
    notImplemented();
}

WTF::MediaTime MediaPlayerPrivate::duration() const
{
    if (!m_pipeline || m_pipeline->duration < 0)
        return WTF::MediaTime::invalidTime();
    return WTF::MediaTime::createWithDouble(m_pipeline->duration / 1000000.f);
}

WTF::MediaTime MediaPlayerPrivate::currentTime() const
{
    return WTF::MediaTime::createWithDouble(m_pipeline ? m_pipeline->currentTime.load() : m_timeWithoutPipeline);
}

/**
 * @brief Seeks both tracks to @a time and returns the time reached in it. Main thread.
 *
 * Still waits for videoLock, which the video thread holds across a read that can block on the network.
 */
bool MediaPlayerPrivate::Pipeline::seek(bigtime_t& time)
{
    BAutolock locker(mediaLock);
    BAutolock videoLocker(videoLock);
    if (!locker.IsLocked() || !videoLocker.IsLocked())
        return false;

    if (videoTrack)
        videoTrack->SeekToTime(&time);
    if (audioTrack)
        audioTrack->SeekToTime(&time);

    currentTime = time / 1000000.f;
    audioEnded = false;
    videoEnded = false;

    if (paused && videoTrack && frameBuffer) {
        status_t status = readVideoFrame();
        if (status == B_OK)
            repaint();
        else if (status == B_BAD_DATA) {
            videoEnded = true;
            reportDecodeError();
        }
    }
    return true;
}

Ref<MediaTimePromise> MediaPlayerPrivate::seekToTarget(const SeekTarget& time)
{
    bigtime_t newTime = (bigtime_t)(time.time.toDouble() * 1000000);
    if (m_pipeline) {
        if (!m_pipeline->seek(newTime))
            return MediaTimePromise::createAndReject(PlatformMediaError::Cancelled);
    } else
        m_timeWithoutPipeline = newTime / 1000000.f;

    m_player.timeChanged();
    return MediaTimePromise::createAndResolve(currentTime());
}


bool MediaPlayerPrivate::paused() const
{
    return m_paused;
}

void MediaPlayerPrivate::setVolume(float volume)
{
    m_volume = volume;
    if (m_pipeline)
        m_pipeline->volume = volume; // applied by playCallback()
}

void MediaPlayerPrivate::setMuted(bool muted)
{
    m_muted = muted;
    if (m_pipeline)
        m_pipeline->muted = muted; // applied by playCallback()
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

/**
 * @brief Opens the media, sets up its tracks and publishes them. Loader thread.
 * @return Loaded, FormatError if the media cannot be opened, or DecodeError if none of its tracks can be played.
 */
MediaPlayer::NetworkState MediaPlayerPrivate::Pipeline::identifyTracks()
{
    URL mediaURL { url };
    BMediaFile* file;
    if (mediaURL.protocolIsFile()) {
        // Open local files directly: BMediaFile(BUrl) streams them through http_streamer's BAdapterIO,
        // where a read across the end of the data waits out a 10 s timeout and fails, so an MP4 with
        // its moov atom at the end needed ~40 s to fail with "moov atom not found".
        entry_ref ref;
        get_ref_for_path(makeUTF8CString(mediaURL.fileSystemPath()).legacyCStringPointer(), &ref);
        file = new BMediaFile(&ref);
    } else {
#if B_HAIKU_VERSION <= B_HAIKU_VERSION_1_BETA_5
        file = new BMediaFile(BUrl(makeUTF8CString(url).legacyCStringPointer()));
#else
        file = new BMediaFile(BUrl(makeUTF8CString(url).legacyCStringPointer(), false));
#endif
    }
    // Only this thread and, once it has finished, the teardown thread use mediaFile.
    mediaFile = file;

    if (file->InitCheck() != B_OK || abort)
        return MediaPlayer::NetworkState::FormatError;

    MediaPlayer::NetworkState result = MediaPlayer::NetworkState::Loaded;
    BMediaTrack* audio = nullptr;
    BMediaTrack* video = nullptr;
    BSoundPlayer* sound = nullptr;
    BBitmap* bitmap = nullptr;

    for (int i = file->CountTracks() - 1; i >= 0 && !(audio && video); i--) {
        BMediaTrack* track = file->TrackAt(i);
        if (!track)
            continue;

        // A track that cannot be decoded (e.g. an MP4 timecode track) is skipped, not fatal.
        media_format format;
        if (track->DecodedFormat(&format) != B_OK)
            continue;

        if (format.IsVideo()) {
            if (video)
                continue;

            uint32 width = format.Width();
            uint32 height = format.Height();
            if (width && height)
                bitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32);
            uint32 bytesPerRow = format.u.raw_video.display.bytes_per_row;
            if (!bitmap || bitmap->InitCheck() != B_OK || (bytesPerRow && bytesPerRow != (uint32)bitmap->BytesPerRow())) {
                delete bitmap;
                bitmap = nullptr;
                result = MediaPlayer::NetworkState::DecodeError;
                break;
            }
            video = track;
        } else if (format.IsAudio()) {
            if (audio)
                continue;

            sound = new BSoundPlayer(&format.u.raw_audio, "HTML5 Audio", playCallback, NULL, this);
            if (sound->InitCheck() != B_OK) {
                // No usable audio output (e.g. media_server is down): leave the audio out, so the video plays
                // against the system clock instead of waiting for an audio clock that never runs.
                delete sound;
                sound = nullptr;
                continue;
            }
            audio = track;
        }
    }

    if (result == MediaPlayer::NetworkState::Loaded && !audio && !video)
        result = MediaPlayer::NetworkState::DecodeError;

    // Cached: BMediaTrack::Duration() takes the stream's reader lock, which a read waiting for network data holds.
    bigtime_t trackDuration = -1;
    if (BMediaTrack* track = audio ? audio : video; track && result == MediaPlayer::NetworkState::Loaded)
        trackDuration = track->Duration();

    // Published even on failure, so that the teardown frees them.
    {
        BAutolock locker(mediaLock);
        BAutolock videoLocker(videoLock);
        audioTrack = audio;
        videoTrack = video;
        frameBuffer = bitmap;
        duration = trackDuration;
    }
    {
        // Under controlLock, so that this and setPaused() see each other's change.
        BAutolock locker(controlLock);
        soundPlayer = sound;
        if (sound && result == MediaPlayer::NetworkState::Loaded && !paused && !abort)
            sound->Start();
    }

    if (video && result == MediaPlayer::NetworkState::Loaded && !abort) {
        ref(); // the video thread's, adopted by videoThread()
        thread_id thread = spawn_thread(videoThread, "video decoder", B_NORMAL_PRIORITY, this);
        if (thread >= 0) {
            videoThreadID = thread;
            resume_thread(thread);
        } else
            deref();
    }

    return result;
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
