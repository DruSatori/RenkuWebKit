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
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <wtf/Condition.h>
#include <wtf/Function.h>
#include <wtf/Lock.h>
#include <wtf/MainThread.h>
#include <wtf/ThreadSafeRefCounted.h>


namespace WebCore {

class MediaPlayerFactoryHaiku final : public MediaPlayerFactory {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(MediaPlayerFactoryHaiku);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(MediaPlayerFactoryHaiku);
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

/** @brief Whether WEBKIT_MEDIA_DEBUG is set to anything but "" or "0". Read once. */
static bool mediaDebugEnabled()
{
    static const bool enabled = [] {
        const char* value = getenv("WEBKIT_MEDIA_DEBUG");
        return value && *value && strcmp(value, "0");
    }();
    return enabled;
}

/** @brief Prints one diagnostic line to stderr, prefixed with the system time and @a pipeline, when WEBKIT_MEDIA_DEBUG is set. */
static void mediaLog(const void* pipeline, const char* format, ...) WTF_ATTRIBUTE_PRINTF(2, 3);
static void mediaLog(const void* pipeline, const char* format, ...)
{
    if (!mediaDebugEnabled())
        return;
    char message[512];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    fprintf(stderr, "[media %.3f %p] %s\n", system_time() / 1000000.0, pipeline, message);
}

// A read error this close to the duration is the end of the stream: the last read of a stream fails like a stall.
static constexpr bigtime_t endOfStreamTolerance = 1000000;
// A stalled track is sought back to where it stopped at most this often.
static constexpr bigtime_t stallRetryInterval = 1000000;
// A stall becomes a NetworkError after this long and at least stallMinFailures failed attempts, so that time
// spent paused (no attempts) does not count against it.
static constexpr bigtime_t stallTimeout = 30000000;
static constexpr int stallMinFailures = 3;
// How long a new BSoundPlayer waits for those of aborted pipelines to be deleted (see waitForSoundPlayerTeardowns()).
static constexpr Seconds soundPlayerTeardownWait = 2_s;

// BSoundPlayers of aborted pipelines (in this process) that their teardown has not deleted yet.
static Lock soundPlayerTeardownLock;
static Condition soundPlayerTeardownDone;
static int pendingSoundPlayerTeardowns WTF_GUARDED_BY_LOCK(soundPlayerTeardownLock) = 0;

/**
 * @brief Waits up to soundPlayerTeardownWait until no BSoundPlayer of an aborted pipeline is left. Never the main thread.
 *
 * An old player stays connected to the system mixer until its teardown has deleted it, which can take as long as its
 * callback is stuck in a read (18 s seen, ADDON-SERVER-CRASH.md §2). Connecting a new player meanwhile is the overlap
 * seen before media_addon_server's `BTimeSource::GetTime: fBuf == NULL` crash, so a new player waits a little for it;
 * not longer, as audio should not stay out for as long as an old player is stuck. Mitigation, not a proven fix.
 */
static void waitForSoundPlayerTeardowns(const void* pipeline)
{
    ASSERT(!isMainThread());
    bigtime_t start = system_time();
    int pending;
    bool done;
    {
        Locker locker { soundPlayerTeardownLock };
        pending = pendingSoundPlayerTeardowns;
        if (!pending)
            return;
        done = soundPlayerTeardownDone.waitFor(soundPlayerTeardownLock, soundPlayerTeardownWait, [] {
            assertIsHeld(soundPlayerTeardownLock);
            return !pendingSoundPlayerTeardowns;
        });
    }
    mediaLog(pipeline, "sound player: waited %.3f s for %d earlier sound player(s) to be deleted%s", (system_time() - start) / 1000000.0,
        pending, done ? "" : ", timed out, going ahead");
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
 * The loader, video decoder, seek and teardown threads each own a reference. playCallback gets a raw pointer as its cookie,
 * which stays valid because the teardown thread keeps its reference until the BSoundPlayer has been deleted.
 *
 * Ownership of the pointers: the loader creates them and publishes them under both locks; after that only the
 * teardown thread changes them, once the loader has finished. The exception is an audio track whose sound player
 * failed at load: the "media audio" worker may publish it and its new sound player later (retryAudio()), and the
 * teardown joins that worker too. mediaLock covers audioTrack reads and seeks;
 * videoLock covers videoTrack and the contents of frameBuffer; controlLock covers soundPlayer and the paused
 * handshake with it (Start()/Stop(false) only, which do not wait for playCallback()). seekLock covers the seek
 * request handed from the main thread to the "media seek" worker.
 */
class MediaPlayerPrivate::Pipeline : public ThreadSafeRefCounted<Pipeline> {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(Pipeline);
public:
    Pipeline(MediaPlayerPrivate& player, const String& url)
        : owner(&player)
        , url(url.isolatedCopy())
        , isLocalFile(URL { url }.protocolIsFile())
        , volume(player.m_volume)
        , muted(player.m_muted)
        , paused(player.m_paused)
    {
    }

    static status_t loadingThread(void* cookie);
    static status_t videoThread(void* cookie);
    static status_t teardownThread(void* cookie);
    static status_t seekThread(void* cookie);
    static status_t audioRetryThread(void* cookie);
    static void playCallback(void*, void*, size_t, const media_raw_audio_format&);

    void setPaused(bool);
    void requestSeek(bigtime_t time, uint64_t id);
    void shutDown();
    void countAbortedSoundPlayer();
    bool isStalled() const { return audioStall.since || videoStall.since; }

    /**
     * @brief A track whose reads fail before its end: the network has not delivered its next data (yet).
     *
     * since is non-zero while stalled; the other fields are used only by the thread that reads the track, under the
     * lock that covers it (mediaLock for audio, videoLock for video), and by seek(), which holds both.
     */
    struct TrackStall {
        const char* const name;
        bigtime_t duration { -1 }; // this track's own; tracks of one file can end over a second apart. Set at load
        std::atomic<bigtime_t> since { 0 }; // system_time() of the first failed read
        bigtime_t position { 0 }; // the track's position before that read, where reading resumes
        bigtime_t nextRetry { 0 };
        int failures { 0 };
        // Sought back by recoverTrack() and re-reading what was already played, up to position. Until a read gets
        // past position nothing new has arrived, so the stall (since, failures) goes on.
        bool replaying { false };
    };

    const WeakPtr<MediaPlayerPrivate> owner; // created on the main thread, dereferenced only there
    const String url;
    const bool isLocalFile; // a read error of a local file is always the end of the stream
    thread_id loaderThread { -1 }; // set by the main thread before the loader runs
    thread_id videoThreadID { -1 }; // set by the loader

    BLocker mediaLock;
    BLocker videoLock;
    BLocker controlLock; // never taken by playCallback() nor held across a Media Kit read
    BLocker seekLock; // covers the seek request and seekThreadID; never held with another lock
    bool hasSeekRequest { false };
    bigtime_t seekRequestTime { 0 };
    uint64_t seekRequestID { 0 };
    thread_id seekThreadID { -1 }; // the running "media seek" worker, -1 if none
    BMediaFile* mediaFile { nullptr };
    BMediaTrack* audioTrack { nullptr };
    BMediaTrack* videoTrack { nullptr };
    BSoundPlayer* soundPlayer { nullptr };
    bool soundPlayerCounted { false }; // controlLock; counted in pendingSoundPlayerTeardowns (see countAbortedSoundPlayer())
    // An audio track whose BSoundPlayer failed at load; controlLock. Not audioTrack (so the video plays on the system
    // clock) until "media audio" has created a player for it, once, on the first play() (see retryAudio()).
    BMediaTrack* pendingAudioTrack { nullptr };
    media_raw_audio_format pendingAudioFormat { };
    thread_id audioRetryThreadID { -1 }; // controlLock; the "media audio" worker, -1 if none was started
    BBitmap* frameBuffer { nullptr };

    std::atomic<bool> abort { false };
    std::atomic<float> volume;
    std::atomic<bool> muted;
    std::atomic<bool> paused;
    std::atomic<bool> audioEnded { false };
    std::atomic<bool> videoEnded { false };
    std::atomic<float> currentTime { 0.f };
    std::atomic<bigtime_t> duration { -1 }; // -1 until the tracks are known
    std::atomic<bool> failed { false }; // gave up on a stall of the track driving playback; no track is read any more
    TrackStall audioStall { "audio" };
    TrackStall videoStall { "video" };

private:
    MediaPlayer::NetworkState identifyTracks();
    bool seek(bigtime_t& time);
    bool readAudio(void* buffer, size_t, const media_raw_audio_format&);
    void startAudioRetry();
    void retryAudio();
    void decodeVideo();
    status_t readVideoFrame();
    bool handleReadError(BMediaTrack&, TrackStall&, status_t);
    bool recoverTrack(BMediaTrack&, TrackStall&);
    void countStallFailure(TrackStall&, bigtime_t now);
    void endStall(TrackStall&);
    void stallStateChanged();
    void callOnOwner(Function<void(MediaPlayerPrivate&, Pipeline&)>&&);
    void reportEnded();
    void reportDecodeError();
    void repaint();

    std::atomic<bool> reportedStalled { false };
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

/**
 * @brief Classifies a failed read of @a track. Called by the thread that reads it, with its lock held.
 *
 * The status cannot tell the end of the stream from a stall: the ffmpeg reader turns every av_read_frame() failure,
 * including BAdapterIO's B_TIMED_OUT, into B_LAST_BUFFER_ERROR, and ChunkCache reports the first failed chunk as
 * B_NO_MEMORY. So the position decides: a local file, or a read within endOfStreamTolerance of the track's own
 * duration, has ended; anything else is a stall, which drops the element to HaveCurrentData until recoverTrack()
 * succeeds. A track of unknown duration is never at its end, so if it drives playback it ends as a NetworkError once
 * the stall times out (see countStallFailure()).
 *
 * @return true at the end of the stream, false if @a track is (still) stalled.
 */
bool MediaPlayerPrivate::Pipeline::handleReadError(BMediaTrack& track, TrackStall& stall, status_t status)
{
    // A failed read leaves the track's position where it was (BMediaTrack::ReadFrames()).
    bigtime_t position = stall.since ? stall.position : track.CurrentTime();
    bigtime_t length = stall.duration;
    if (isLocalFile || (length > 0 && position >= length - endOfStreamTolerance)) {
        mediaLog(this, "%s: end of stream at %.3f s of %.3f s (%s)", stall.name, position / 1000000.0, length / 1000000.0, strerror(status));
        if (stall.since)
            endStall(stall);
        return true;
    }

    bigtime_t now = system_time();
    if (!stall.since) {
        mediaLog(this, "%s: stalled at %.3f s of %.3f s (%#" B_PRIx32 " %s)", stall.name, position / 1000000.0, length / 1000000.0, status, strerror(status));
        stall.position = position;
        stall.failures = 0;
        stall.since = now;
        stallStateChanged();
    } else
        mediaLog(this, "%s: still stalled after %.1f s (%#" B_PRIx32 " %s)", stall.name, (now - stall.since) / 1000000.0, status, strerror(status));
    stall.replaying = false; // the next attempt needs a new seek
    countStallFailure(stall, now);
    return false;
}

/**
 * @brief Makes a stalled track readable again, at most once per stallRetryInterval. Same thread and lock as reads.
 *
 * Reading on would never recover: after a failed read the ffmpeg AVIOContext stays at EOF until it is sought, the
 * failed chunk stays queued in ChunkCache, and the video decoder has been put into draining mode. SeekToTime() undoes
 * all three (MediaExtractor::Seek() empties the cache, AVCodecDecoder::SeekedTo() flushes the codec), so the track is
 * sought back to where it stopped. The seek lands on a keyframe at or before stall.position, so the caller then
 * re-reads already played data (replaying) without showing or playing it, and only a read that gets past
 * stall.position ends the stall; the cached data before it proves nothing about the network. CurrentTime() after a
 * read is the end of what was read, as stall.position was before the failed read, so "past" is CurrentTime() > it.
 * The seek itself reads one packet, so it can block as long as a read.
 *
 * @return true if the caller may read now.
 */
bool MediaPlayerPrivate::Pipeline::recoverTrack(BMediaTrack& track, TrackStall& stall)
{
    bigtime_t now = system_time();
    if (now < stall.nextRetry)
        return false;

    bigtime_t time = stall.position;
    status_t status = track.SeekToTime(&time, B_MEDIA_SEEK_CLOSEST_BACKWARD);
    mediaLog(this, "%s: retry, seek to %.3f s reached %.3f s (%s)", stall.name, stall.position / 1000000.0, time / 1000000.0, strerror(status));
    if (status == B_OK) {
        stall.replaying = true;
        return true;
    }
    countStallFailure(stall, system_time());
    return false;
}

/**
 * @brief Schedules the next retry of @a stall, or gives up on the whole pipeline with a NetworkError.
 *
 * Only a stall of the track that drives playback (audio if there is one, else video) gives up: setting failed stops
 * every track, so a video track stalled while the audio still reads keeps retrying instead of silencing the audio.
 * Called with the stalled track's lock held, under which audioTrack is stable (it is published under both locks).
 */
void MediaPlayerPrivate::Pipeline::countStallFailure(TrackStall& stall, bigtime_t now)
{
    stall.nextRetry = now + stallRetryInterval;
    if (++stall.failures < stallMinFailures || now - stall.since < stallTimeout)
        return;
    bool drivesPlayback = &stall == &audioStall || !audioTrack;
    if (!drivesPlayback) {
        mediaLog(this, "%s: still stalled after %d failures in %.1f s, audio plays on, retrying", stall.name, stall.failures, (now - stall.since) / 1000000.0);
        return;
    }
    if (failed.exchange(true))
        return;

    mediaLog(this, "%s: giving up after %d failures in %.1f s", stall.name, stall.failures, (now - stall.since) / 1000000.0);
    callOnOwner([](MediaPlayerPrivate& player, Pipeline&) {
        player.m_networkState = MediaPlayer::NetworkState::NetworkError;
        player.m_player.networkStateChanged();
    });
}

/** @brief Marks @a stall's track as readable again. Same thread and lock as reads, or seek(). */
void MediaPlayerPrivate::Pipeline::endStall(TrackStall& stall)
{
    mediaLog(this, "%s: resumed after %.1f s", stall.name, (system_time() - stall.since) / 1000000.0);
    stall.since = 0;
    stall.replaying = false;
    stallStateChanged();
}

/**
 * @brief Tells the main thread that isStalled() may have changed.
 *
 * Posts only on a change, but the main thread re-reads isStalled() instead of trusting the value seen here: posts
 * from the audio and video threads can arrive in either order.
 */
void MediaPlayerPrivate::Pipeline::stallStateChanged()
{
    bool stalled = isStalled();
    if (reportedStalled.exchange(stalled) == stalled)
        return;
    callOnOwner([](MediaPlayerPrivate& player, Pipeline& pipeline) {
        player.updateStallState(pipeline);
    });
}

/**
 * @brief Moves the element between playing and buffering. Main thread.
 *
 * Stalled: readyState HaveCurrentData and networkState Loading, so a playing element fires `waiting` (and `stalled`
 * after 3 s, as didLoadingProgress() is always false). Not stalled: back to HaveEnoughData and Loaded, which fires
 * `canplay`, `playing` and `canplaythrough`. Does nothing before the tracks are known (the loader's report reads
 * isStalled() itself), during a seek (seekCompleted() calls this; readyState is HaveMetadata only then) or after an
 * error.
 */
void MediaPlayerPrivate::updateStallState(Pipeline& pipeline)
{
    if (m_readyState < MediaPlayer::ReadyState::HaveMetadata || m_seeking || m_networkState >= MediaPlayer::NetworkState::FormatError)
        return;

    bool stalled = pipeline.isStalled();
    auto readyState = stalled ? MediaPlayer::ReadyState::HaveCurrentData : MediaPlayer::ReadyState::HaveEnoughData;
    auto networkState = stalled ? MediaPlayer::NetworkState::Loading : MediaPlayer::NetworkState::Loaded;
    if (readyState == m_readyState && networkState == m_networkState)
        return;
    m_readyState = readyState;
    m_networkState = networkState;
    m_player.networkStateChanged();
    m_player.readyStateChanged();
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
void MediaPlayerPrivate::load(const URL&, const LoadOptions&, WebCore::MediaSourcePrivateClient&)
{
    // MediaSource is MediaPlayerPrivateHaikuMSE's; supportsType() never selects this engine for one.
    cancelLoad();
    m_networkState = MediaPlayer::NetworkState::FormatError;
    m_player.networkStateChanged();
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

    m_timeWithoutPipeline = m_seeking ? m_seekTime : pipeline->currentTime.load();
    // A pending seek is abandoned: the teardown thread joins its worker.
    m_seeking = false;
    if (auto promise = std::exchange(m_seekPromise, std::nullopt))
        promise->reject(PlatformMediaError::Cancelled);
    pipeline->abort = true;
    {
        BAutolock locker(pipeline->controlLock);
        pipeline->countAbortedSoundPlayer();
    }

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

/**
 * @brief Counts this aborted pipeline's sound player as waiting for deletion, once. controlLock must be held.
 *
 * Called after abort is set (cancelLoad()) and after a sound player is published (loader, "media audio"): whichever
 * comes second sees both, so a player published after the abort is counted too. shutDown() uncounts it once deleted.
 */
void MediaPlayerPrivate::Pipeline::countAbortedSoundPlayer()
{
    if (!abort || !soundPlayer || soundPlayerCounted)
        return;
    soundPlayerCounted = true;
    Locker locker { soundPlayerTeardownLock };
    pendingSoundPlayerTeardowns++;
}

/** @brief Stops all threads of an aborted pipeline and frees its Media Kit objects. Not on the main thread. */
void MediaPlayerPrivate::Pipeline::shutDown()
{
    ASSERT(abort);
    status_t status;
    bigtime_t start = system_time();

    // After this, nothing else publishes a sound player or a video thread. The loader has started "media audio" (only
    // it or setPaused() does), or it never will: setPaused() starts none after abort.
    if (loaderThread >= 0)
        wait_for_thread(loaderThread, &status);
    thread_id audioRetry;
    {
        BAutolock locker(controlLock);
        audioRetry = audioRetryThreadID;
    }
    if (audioRetry >= 0)
        wait_for_thread(audioRetry, &status);
    bigtime_t loaderJoined = system_time();

    // Without any lock held: deleting the sound player waits for its node thread, which may be in playCallback().
    BSoundPlayer* sound;
    bool counted;
    {
        BAutolock locker(controlLock);
        sound = std::exchange(soundPlayer, nullptr);
        counted = std::exchange(soundPlayerCounted, false);
    }
    if (sound) {
        sound->Stop();
        delete sound;
    }
    if (counted) {
        Locker locker { soundPlayerTeardownLock };
        pendingSoundPlayerTeardowns--;
        soundPlayerTeardownDone.notifyAll();
    }
    bigtime_t soundDeleted = system_time();

    if (videoThreadID >= 0)
        wait_for_thread(videoThreadID, &status);
    bigtime_t videoJoined = system_time();

    // The main thread no longer requests seeks; a running worker finishes its seek, sees abort and exits.
    thread_id seeker;
    {
        BAutolock seekLocker(seekLock);
        seeker = seekThreadID;
    }
    if (seeker >= 0)
        wait_for_thread(seeker, &status);
    bigtime_t seekJoined = system_time();

    BAutolock locker(mediaLock);
    BAutolock videoLocker(videoLock);
    audioTrack = nullptr;
    videoTrack = nullptr;
    delete mediaFile;
    mediaFile = nullptr;
    delete frameBuffer;
    frameBuffer = nullptr;

    mediaLog(this, "teardown: loader %.3f s, sound player %.3f s, video thread %.3f s, seek %.3f s, total %.3f s",
        (loaderJoined - start) / 1000000.0, (soundDeleted - loaderJoined) / 1000000.0,
        (videoJoined - soundDeleted) / 1000000.0, (seekJoined - videoJoined) / 1000000.0, (system_time() - start) / 1000000.0);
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
        if (pipeline->audioTrack && !pipeline->audioEnded && !pipeline->failed)
            filled = pipeline->readAudio(buffer, size, format);
        pipeline->mediaLock.Unlock();
    }
    if (!filled)
        memset(buffer, format.format == media_raw_audio_format::B_AUDIO_UCHAR ? 128 : 0, size);
}

/**
 * @brief Decodes the next audio buffer, or handles the end of the stream or a stall. playCallback, mediaLock held.
 *
 * shortcut: reads in the real-time callback, where ReadFrames() (and a stall's recovery seek) can block on the network
 * for up to HTTPMediaIO's 10 s timeout; the mixer plays silence for the late buffers meanwhile. Moving decoding to a
 * thread feeding a ring buffer would also need the clock to subtract the buffered audio and seeks to flush it.
 * While stalled, the clock stands still at the stall position and the callback plays silence: without reading between
 * retries, and in place of the already played audio it re-reads after a retry's seek (see recoverTrack()).
 *
 * @return true if @a buffer was filled.
 */
bool MediaPlayerPrivate::Pipeline::readAudio(void* buffer, size_t size, const media_raw_audio_format& format)
{
    if (audioStall.since && !audioStall.replaying && !recoverTrack(*audioTrack, audioStall))
        return false;

    if (!audioStall.since)
        currentTime = audioTrack->CurrentTime() / 1000000.f;

    int64 size64;
    status_t status = audioTrack->ReadFrames(buffer, &size64);
    if (status == B_OK) {
        if (audioStall.since) {
            if (audioTrack->CurrentTime() <= audioStall.position)
                return false; // replayed: no new data yet
            endStall(audioStall);
        }
        applyGain(buffer, size, format.format, muted ? 0.f : volume.load());
        return true;
    }

    if (handleReadError(*audioTrack, audioStall, status)) {
        // End of stream: keep the track and the sound player, so that duration stays valid and a seek
        // (loop, or the user) resumes from the new position. Do not read again until then: the ffmpeg
        // decoders return spurious B_NO_MEMORY errors when read past the end.
        audioEnded = true;
        currentTime = duration / 1000000.f;
        reportEnded();
    }
    return false;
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

            // A track may have stalled already; later changes come through updateStallState().
            bool stalled = loaded.isStalled();
            player.m_readyState = stalled ? MediaPlayer::ReadyState::HaveCurrentData : MediaPlayer::ReadyState::HaveEnoughData;
            player.m_networkState = stalled ? MediaPlayer::NetworkState::Loading : MediaPlayer::NetworkState::Loaded;
            player.m_player.networkStateChanged();
            player.m_player.readyStateChanged();
        } else {
            // Stay at HaveNothing: a later HaveMetadata would fire loadedmetadata after the error.
            player.m_networkState = state;
            player.m_player.networkStateChanged();
        }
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
            // At the end and during a stall the clock holds still.
            bool stalled = videoStall.since;
            if (currentTime != lastObservedTime || videoEnded || stalled) {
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

            // A stalled track reads on from where recoverTrack() sought it back, to see whether new data flows again.
            // The already shown frames up to the stall position are decoded but not shown again.
            bool canRead = !videoEnded && !failed;
            if (canRead && (stalled ? videoStall.replaying || recoverTrack(*videoTrack, videoStall) : videoTime < audioTime)) {
                status_t status = readVideoFrame();
                if (status == B_OK) {
                    if (videoStall.since && videoTrack->CurrentTime() > videoStall.position)
                        endStall(videoStall);
                    if (!videoStall.since)
                        repaint();
                } else if (status == B_BAD_DATA) {
                    mediaLog(this, "video: frame does not fit the frame bitmap, decode error");
                    videoEnded = true;
                    reportDecodeError();
                } else if (handleReadError(*videoTrack, videoStall, status)) {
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
    } else if (!pause)
        startAudioRetry();
}

/**
 * @brief Starts "media audio" for a pending audio track, once per pipeline. controlLock must be held; not when paused.
 *
 * Called by play() and, for an autoplaying element, by the loader when it publishes the tracks.
 */
void MediaPlayerPrivate::Pipeline::startAudioRetry()
{
    if (!pendingAudioTrack || audioRetryThreadID >= 0 || abort)
        return;
    ref(); // the worker's, adopted by audioRetryThread()
    thread_id thread = spawn_thread(audioRetryThread, "media audio", B_NORMAL_PRIORITY, this);
    if (thread < 0) {
        deref();
        return;
    }
    audioRetryThreadID = thread;
    resume_thread(thread);
}

status_t MediaPlayerPrivate::Pipeline::audioRetryThread(void* cookie)
{
    Ref pipeline = adoptRef(*static_cast<Pipeline*>(cookie));
    pipeline->retryAudio();
    return B_OK;
}

/**
 * @brief Creates the sound player again for the audio track whose player failed at load. "media audio" thread.
 *
 * One attempt: creating a player can wait out a 15 s Media Kit timeout when media_server is down. On success the
 * audio track is sought to the current position and published, and the clock passes from the video's system clock to
 * the audio; on failure the video plays on, on the system clock.
 */
void MediaPlayerPrivate::Pipeline::retryAudio()
{
    BMediaTrack* track;
    media_raw_audio_format format;
    {
        BAutolock locker(controlLock);
        track = std::exchange(pendingAudioTrack, nullptr);
        format = pendingAudioFormat;
    }
    if (!track || abort)
        return;

    waitForSoundPlayerTeardowns(this);
    BSoundPlayer* sound = new BSoundPlayer(&format, "HTML5 Audio", playCallback, NULL, this);
    if (status_t status = sound->InitCheck(); status != B_OK || abort) {
        if (status != B_OK)
            mediaLog(this, "audio: retry: no sound player (%s), audio left out", strerror(status));
        delete sound;
        return;
    }

    {
        BAutolock locker(mediaLock);
        BAutolock videoLocker(videoLock);
        bigtime_t time = (bigtime_t)(currentTime * 1000000);
        track->SeekToTime(&time);
        mediaLog(this, "audio: retry: sound player created, audio joins at %.3f s", time / 1000000.0);
        audioTrack = track;
        audioEnded = false;
    }
    {
        BAutolock locker(controlLock);
        soundPlayer = sound;
        countAbortedSoundPlayer();
        if (!paused && !abort)
            sound->Start();
    }
    callOnOwner([](MediaPlayerPrivate& player, Pipeline&) {
        player.m_hasAudio = true;
        player.m_player.characteristicChanged();
    });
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
    if (m_seeking)
        return WTF::MediaTime::createWithDouble(m_seekTime);
    return WTF::MediaTime::createWithDouble(m_pipeline ? m_pipeline->currentTime.load() : m_timeWithoutPipeline);
}

/**
 * @brief Asks the seek worker to seek to @a time, as seek number @a id. Main thread; never blocks.
 *
 * Only the latest request is performed: one still waiting is replaced. A worker that is running picks it up when its
 * current seek is done; otherwise a new one is started. seekLock covers the request and seekThreadID, so the worker's
 * decision to exit and this decision to start one cannot miss each other.
 */
void MediaPlayerPrivate::Pipeline::requestSeek(bigtime_t time, uint64_t id)
{
    BAutolock locker(seekLock);
    seekRequestTime = time;
    seekRequestID = id;
    hasSeekRequest = true;
    if (seekThreadID >= 0)
        return;

    ref(); // the worker's, adopted by seekThread()
    thread_id thread = spawn_thread(seekThread, "media seek", B_NORMAL_PRIORITY, this);
    if (thread < 0) {
        deref();
        hasSeekRequest = false;
        callOnOwner([id](MediaPlayerPrivate& player, Pipeline&) {
            player.seekCompleted(id, std::nullopt);
        });
        return;
    }
    seekThreadID = thread;
    resume_thread(thread);
}

/**
 * @brief Performs seek requests until none is left, then exits. "media seek" thread.
 *
 * Each seek waits for mediaLock and videoLock, which the readers hold across network reads, and SeekToTime() itself
 * reads, so one seek can take tens of seconds; that is why it is not done on the main thread. A seek into data that has
 * not been downloaded yet ends like any read that times out: the readers then find a stall at the target.
 */
status_t MediaPlayerPrivate::Pipeline::seekThread(void* cookie)
{
    Ref pipeline = adoptRef(*static_cast<Pipeline*>(cookie));
    while (true) {
        bigtime_t time;
        uint64_t id;
        {
            BAutolock locker(pipeline->seekLock);
            if (!pipeline->hasSeekRequest || pipeline->abort) {
                pipeline->seekThreadID = -1;
                return B_OK;
            }
            time = pipeline->seekRequestTime;
            id = pipeline->seekRequestID;
            pipeline->hasSeekRequest = false;
        }

        std::optional<float> reached;
        if (pipeline->seek(time))
            reached = time / 1000000.f;
        pipeline->callOnOwner([id, reached](MediaPlayerPrivate& player, Pipeline&) {
            player.seekCompleted(id, reached);
        });
    }
}

/**
 * @brief Seeks both tracks to @a time and returns the time reached in it. Seek worker.
 *
 * Waits for mediaLock and videoLock, which the readers hold across reads that can block on the network.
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

    mediaLog(this, "seek reached %.3f s", time / 1000000.0);
    currentTime = time / 1000000.f;
    audioEnded = false;
    videoEnded = false;
    // The seek has done what recoverTrack() would: reading tells again whether data is there.
    for (TrackStall* stall : { &audioStall, &videoStall }) {
        if (stall->since)
            endStall(*stall);
    }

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

/**
 * @brief Starts a seek and returns its promise, which the seek worker's seekCompleted() settles. Main thread.
 *
 * As in the GStreamer port, a newer seek rejects the pending one's promise with Cancelled (HTMLMediaElement has
 * already disconnected from it) and only the newest target is performed. Until it completes, currentTime() reports
 * the target and readyState is HaveMetadata, so a playing element fires `waiting`; seekCompleted() raises it again.
 */
Ref<MediaTimePromise> MediaPlayerPrivate::seekToTarget(const SeekTarget& target)
{
    if (auto previous = std::exchange(m_seekPromise, std::nullopt))
        previous->reject(PlatformMediaError::Cancelled);

    float time = target.time.toFloat();
    if (!m_pipeline) {
        m_timeWithoutPipeline = time;
        m_player.timeChanged();
        return MediaTimePromise::createAndResolve(currentTime());
    }

    m_seekPromise.emplace(PlatformMediaError::Cancelled);
    Ref promise = m_seekPromise->promise();
    m_seekTime = time;
    m_seeking = true;
    if (m_readyState > MediaPlayer::ReadyState::HaveMetadata && m_networkState < MediaPlayer::NetworkState::FormatError) {
        m_readyState = MediaPlayer::ReadyState::HaveMetadata;
        m_player.readyStateChanged();
    }
    m_pipeline->requestSeek((bigtime_t)(target.time.toDouble() * 1000000), ++m_seekID);
    return promise;
}

/**
 * @brief Settles seek number @a id: resolves its promise with the time @a reached, or rejects it if the seek could not
 * be done. Main thread, posted by the seek worker. A seek that a newer one superseded is ignored: its promise has
 * already been rejected, and the newer one's completion follows.
 */
void MediaPlayerPrivate::seekCompleted(uint64_t id, std::optional<float> reached)
{
    if (id != m_seekID || !m_seeking)
        return;

    m_seeking = false;
    // Back from HaveMetadata to HaveEnoughData, or to HaveCurrentData if the target has stalled already.
    if (m_pipeline)
        updateStallState(*m_pipeline);
    m_player.timeChanged();

    auto promise = std::exchange(m_seekPromise, std::nullopt);
    if (!promise)
        return;
    if (reached)
        promise->resolve(MediaTime::createWithFloat(*reached));
    else
        promise->reject(PlatformMediaError::Cancelled);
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

/**
 * @brief Whether data arrived since the last call. Only asked while networkState is Loading, i.e. during a stall.
 *
 * shortcut: always false. The Media Kit does not expose how much of the resource has been downloaded (BMediaFile keeps
 * its BMediaIO private), so a stall fires `stalled` after 3 s even if the download is still moving towards the data.
 */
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
    // The host only: signed media URLs carry tokens in their query.
    if (mediaDebugEnabled())
        mediaLog(this, "open %s://%s", makeUTF8CString(mediaURL.protocol().toString()).legacyCStringPointer(),
            makeUTF8CString(mediaURL.host().toString()).legacyCStringPointer());
    bigtime_t openStart = system_time();
    BMediaFile* file;
    if (isLocalFile) {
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

    status_t openStatus = file->InitCheck();
    if (mediaDebugEnabled()) {
        media_file_format fileFormat;
        bool known = openStatus == B_OK && file->GetFileFormatInfo(&fileFormat) == B_OK;
        mediaLog(this, "open: InitCheck %#" B_PRIx32 " (%s) after %.3f s, format %s, %" B_PRId32 " tracks", openStatus,
            strerror(openStatus), (system_time() - openStart) / 1000000.0, known ? fileFormat.pretty_name : "?",
            openStatus == B_OK ? file->CountTracks() : 0);
    }
    if (openStatus != B_OK || abort)
        return MediaPlayer::NetworkState::FormatError;

    MediaPlayer::NetworkState result = MediaPlayer::NetworkState::Loaded;
    BMediaTrack* audio = nullptr;
    BMediaTrack* video = nullptr;
    BMediaTrack* pendingAudio = nullptr;
    media_raw_audio_format pendingFormat { };
    BSoundPlayer* sound = nullptr;
    BBitmap* bitmap = nullptr;

    for (int i = file->CountTracks() - 1; i >= 0 && !((audio || pendingAudio) && video); i--) {
        BMediaTrack* track = file->TrackAt(i);
        if (!track)
            continue;

        // A track that cannot be decoded (e.g. an MP4 timecode track) is skipped, not fatal.
        media_format format;
        status_t formatStatus = track->DecodedFormat(&format);
        if (mediaDebugEnabled()) {
            media_codec_info codec;
            bool known = track->GetCodecInfo(&codec) == B_OK;
            if (formatStatus != B_OK)
                mediaLog(this, "track %d (%s): no decoded format (%s)", i, known ? codec.pretty_name : "?", strerror(formatStatus));
            else if (format.IsVideo())
                mediaLog(this, "track %d (%s): video %" B_PRIu32 "x%" B_PRIu32, i, known ? codec.pretty_name : "?", format.Width(), format.Height());
            else if (format.IsAudio())
                mediaLog(this, "track %d (%s): audio %.0f Hz, %" B_PRIu32 " channels, format %#" B_PRIx32, i, known ? codec.pretty_name : "?",
                    format.u.raw_audio.frame_rate, format.u.raw_audio.channel_count, format.u.raw_audio.format);
        }
        if (formatStatus != B_OK)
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
                mediaLog(this, "track %d: no frame bitmap for %" B_PRIu32 "x%" B_PRIu32 ", %" B_PRIu32 " bytes per row", i, width, height, bytesPerRow);
                delete bitmap;
                bitmap = nullptr;
                result = MediaPlayer::NetworkState::DecodeError;
                break;
            }
            video = track;
        } else if (format.IsAudio()) {
            if (audio || pendingAudio)
                continue;

            waitForSoundPlayerTeardowns(this);
            if (abort)
                break;
            sound = new BSoundPlayer(&format.u.raw_audio, "HTML5 Audio", playCallback, NULL, this);
            if (status_t soundStatus = sound->InitCheck(); soundStatus != B_OK) {
                mediaLog(this, "track %d: no sound player (%s), retrying on play", i, strerror(soundStatus));
                // No usable audio output (e.g. media_server is down or was restarted): keep the track aside, so the
                // video plays against the system clock instead of waiting for an audio clock that never runs, and
                // try once more on play() (retryAudio()).
                delete sound;
                sound = nullptr;
                pendingAudio = track;
                pendingFormat = format.u.raw_audio;
                continue;
            }
            audio = track;
        }
    }

    // Without video there is nothing to play while the audio output is retried: fail as before.
    if (pendingAudio && !video) {
        mediaLog(this, "no video track, audio left out");
        pendingAudio = nullptr;
    }

    if (result == MediaPlayer::NetworkState::Loaded && !audio && !video)
        result = MediaPlayer::NetworkState::DecodeError;

    // Cached: BMediaTrack::Duration() takes the stream's reader lock, which a read waiting for network data holds.
    bool loaded = result == MediaPlayer::NetworkState::Loaded;
    if (!loaded)
        pendingAudio = nullptr;
    BMediaTrack* audioForDuration = audio ? audio : pendingAudio;
    bigtime_t audioDuration = audioForDuration && loaded ? audioForDuration->Duration() : -1;
    bigtime_t videoDuration = video && loaded ? video->Duration() : -1;
    // The element's duration is the clock's: the audio's if there is audio.
    bigtime_t trackDuration = audio ? audioDuration : videoDuration;
    mediaLog(this, "tracks: audio %s (%.3f s), video %s (%.3f s), %s", audio ? "yes" : pendingAudio ? "pending" : "no", audioDuration / 1000000.0,
        video ? "yes" : "no", videoDuration / 1000000.0, loaded ? "loaded" : "decode error");

    // Published even on failure, so that the teardown frees them.
    {
        BAutolock locker(mediaLock);
        BAutolock videoLocker(videoLock);
        audioTrack = audio;
        videoTrack = video;
        frameBuffer = bitmap;
        duration = trackDuration;
        audioStall.duration = audioDuration;
        videoStall.duration = videoDuration;
    }
    {
        // Under controlLock, so that this and setPaused() see each other's change.
        BAutolock locker(controlLock);
        soundPlayer = sound;
        countAbortedSoundPlayer();
        pendingAudioTrack = pendingAudio;
        pendingAudioFormat = pendingFormat;
        if (result == MediaPlayer::NetworkState::Loaded && !paused && !abort) {
            if (sound)
                sound->Start();
            else
                startAudioRetry(); // autoplay: play() came before the tracks were known
        }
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

    // MediaSource playback is MediaPlayerPrivateHaikuMSE's.
    if (parameters.platformType == PlatformMediaDecodingType::MediaSource)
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
