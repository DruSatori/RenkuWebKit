/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "MediaPlayerPrivateHaikuMSE.h"

#if ENABLE(MEDIA_SOURCE)

#include "AV1Utilities.h"
#include "CDMProxyHaiku.h"
#include "ColorSpace.h"
#include "GraphicsContext.h"
#include "HEVCUtilities.h"
#include "Logging.h"
#include "MediaPlayer.h"
#include "MediaSilenceHaiku.h"
#include "MediaSourcePrivateClient.h"
#include "MediaSourcePrivateHaiku.h"
#include "MediaSourceSwitchHaiku.h"
#include "PlatformTimeRanges.h"
#include "SourceBufferPrivateHaiku.h"
#include "VP9Utilities.h"
#include "VideoPlaybackQualityMetrics.h"
#include "VideoPresenterBitmapHaiku.h"
#include <JavaScriptCore/ArrayBuffer.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <wtf/MainThread.h>
#include <wtf/RunLoop.h>
#include <wtf/SetForScope.h>
#include <wtf/TZoneMallocInlines.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace WebCore {

class MediaPlayerFactoryHaikuMSE final : public MediaPlayerFactory {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(MediaPlayerFactoryHaikuMSE);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(MediaPlayerFactoryHaikuMSE);
private:
    MediaPlayerEnums::MediaEngineIdentifier identifier() const final { return MediaPlayerEnums::MediaEngineIdentifier::HaikuMSE; }

    Ref<MediaPlayerPrivateInterface> createMediaEnginePlayer(MediaPlayer& player) const final { return adoptRef(*new MediaPlayerPrivateHaikuMSE(player)); }

    void getSupportedTypes(HashSet<String>&) const final
    {
        // Only for MediaSource; the progressive engine lists the types for <video src>.
    }

    MediaPlayer::SupportsType supportsTypeAndCodecs(const MediaEngineSupportParameters& parameters) const final
    {
        return MediaPlayerPrivateHaikuMSE::supportsType(parameters);
    }
};

void MediaPlayerPrivateHaikuMSE::registerMediaEngine(MediaEngineRegistrar registrar)
{
    registrar(makeUnique<MediaPlayerFactoryHaikuMSE>());
}

bool isMediaSourceEnabledByDefault()
{
    static const bool enabled = [] {
        const char* value = getenv("WEBKIT_MSE");
        if (!value)
            return true; // The default.
        auto string = StringView::fromLatin1(value);
        return !string.isEmpty() && string != "0"_s;
    }();
    return enabled;
}

/** @brief @a time in the unit of MediaClockHaiku and VideoDecoderHaiku; infinite times become unreachable ones. */
static int64_t toMicroseconds(const MediaTime& time)
{
    constexpr int64_t unreachable = std::numeric_limits<int64_t>::max() / 4;
    if (!time.isFinite())
        return time.isNegativeInfinite() ? -unreachable : unreachable;
    return time.toTimeScale(1000000).timeValue();
}

/** @brief Whether this libavcodec has a software decoder for @a codecID. AV1 needs dav1d: libavcodec's own "av1"
 * decoder only works with a hardware accelerator. */
static bool hasDecoder(AVCodecID codecID)
{
    if (codecID == AV_CODEC_ID_AV1)
        return avcodec_find_decoder_by_name("libdav1d");
    return avcodec_find_decoder(codecID);
}

/**
 * @brief The codec of one RFC 6381 codecs-parameter entry that this engine accepts in @a container, or
 * AV_CODEC_ID_NONE. MP4: H.264 ("avc1"/"avc3"), AV1, AAC (LC, HE, HEv2). WebM: VP8, VP9, AV1, Opus, Vorbis.
 * Video bit depths above 10 were never verified with the Haiku FFmpeg build and are refused.
 */
static AVCodecID codecForCodecString(StringView codec, bool isWebM, bool isAudioOnly)
{
    AVCodecID codecID = AV_CODEC_ID_NONE;
    bool isVideo = true;
    if (codec.startsWithIgnoringASCIICase("av01."_s)) {
        auto av1 = parseAV1CodecParameters(codec);
        if (av1 && av1->bitDepth <= 10)
            codecID = AV_CODEC_ID_AV1;
    } else if (!isWebM && (codec.startsWithIgnoringASCIICase("avc1."_s) || codec.startsWithIgnoringASCIICase("avc3."_s))) {
        if (parseAVCCodecParameters(codec))
            codecID = AV_CODEC_ID_H264;
    } else if (isWebM && codec.startsWithIgnoringASCIICase("vp"_s)) {
        // "vp8", "vp9", "vp8.0", "vp9.0", "vp08.*", "vp09.*"
        auto vp = parseVPCodecParameters(codec);
        if (vp && vp->bitDepth <= 10)
            codecID = vp->codecName == "vp8"_s || vp->codecName == "vp08"_s ? AV_CODEC_ID_VP8 : AV_CODEC_ID_VP9;
    } else {
        isVideo = false;
        if (!isWebM && (equalLettersIgnoringASCIICase(codec, "mp4a.40.2"_s) || equalLettersIgnoringASCIICase(codec, "mp4a.40.5"_s) || equalLettersIgnoringASCIICase(codec, "mp4a.40.29"_s)))
            codecID = AV_CODEC_ID_AAC;
        else if (isWebM && equalLettersIgnoringASCIICase(codec, "opus"_s))
            codecID = AV_CODEC_ID_OPUS;
        else if (isWebM && equalLettersIgnoringASCIICase(codec, "vorbis"_s))
            codecID = AV_CODEC_ID_VORBIS;
    }
    if (isVideo && isAudioOnly)
        return AV_CODEC_ID_NONE;
    return codecID;
}

MediaPlayer::SupportsType MediaPlayerPrivateHaikuMSE::supportsType(const MediaEngineSupportParameters& parameters)
{
    if (parameters.platformType != PlatformMediaDecodingType::MediaSource || !isMediaSourceEnabledByDefault())
        return MediaPlayer::SupportsType::IsNotSupported;

    // As GStreamerMSE: a MediaSource attached to an element has no type; be the engine for it.
    if (!parameters.type)
        return MediaPlayer::SupportsType::MayBeSupported;

    auto essence = parameters.type->essence();
    bool isWebM = essence == "video/webm"_s || essence == "audio/webm"_s;
    bool isMP4 = essence == "video/mp4"_s || essence == "audio/mp4"_s;
    if (!isWebM && !isMP4)
        return MediaPlayer::SupportsType::IsNotSupported;

    auto codecs = parameters.type->codecs();
    if (codecs.isEmpty())
        return MediaPlayer::SupportsType::MayBeSupported;
    bool isAudioOnly = essence.startsWith("audio/"_s);
    for (auto& codec : codecs) {
        auto codecID = codecForCodecString(codec, isWebM, isAudioOnly);
        if (codecID == AV_CODEC_ID_NONE || !hasDecoder(codecID))
            return MediaPlayer::SupportsType::IsNotSupported;
    }
    return MediaPlayer::SupportsType::IsSupported;
}

MediaPlayerPrivateHaikuMSE::MediaPlayerPrivateHaikuMSE(MediaPlayer& player)
    : m_player(player)
    , m_timer(RunLoop::mainSingleton(), "MediaPlayerPrivateHaikuMSE::Timer"_s, this, &MediaPlayerPrivateHaikuMSE::update)
    , m_presenter(VideoPresenterBitmapHaiku::create([this](auto* frame) {
        didShowFrame(frame); // Only this object keeps the presenter, and cancels it when it goes away.
    }, [player = m_player] {
        if (RefPtr protectedPlayer = player)
            protectedPlayer->repaint();
    }))
{
}

MediaPlayerPrivateHaikuMSE::~MediaPlayerPrivateHaikuMSE()
{
    cancelLoad();
}

#if !RELEASE_LOG_DISABLED
uint64_t MediaPlayerPrivateHaikuMSE::mediaPlayerLogIdentifier()
{
    RefPtr player = m_player;
    return player ? player->mediaPlayerLogIdentifier() : 0;
}

const Logger& MediaPlayerPrivateHaikuMSE::mediaPlayerLogger()
{
    RefPtr player = m_player;
    return player ? player->mediaPlayerLogger() : emptyLogger();
}
#endif

void MediaPlayerPrivateHaikuMSE::load(const String&)
{
    // MediaPlayer only selects this engine for a MediaSource.
    setNetworkState(MediaPlayer::NetworkState::FormatError);
}

void MediaPlayerPrivateHaikuMSE::load(const URL&, const LoadOptions&, MediaSourcePrivateClient& client)
{
    if (RefPtr mediaSourcePrivate = downcast<MediaSourcePrivateHaiku>(client.mediaSourcePrivate())) {
        // A detached MediaSource attached again.
        mediaSourcePrivate->setPlayer(this);
        m_mediaSourcePrivate = WTF::move(mediaSourcePrivate);
        client.reOpen();
    } else
        m_mediaSourcePrivate = MediaSourcePrivateHaiku::create(*this, client);
    m_mediaSourcePrivate->clock()->setTime(0);
    m_mediaSourcePrivate->clock()->setRate(m_rate);
#if ENABLE(ENCRYPTED_MEDIA)
    m_mediaSourcePrivate->setDecryptor(m_decryptor);
#endif
}

#if ENABLE(MEDIA_STREAM)
void MediaPlayerPrivateHaikuMSE::load(MediaStreamPrivate&)
{
    setNetworkState(MediaPlayer::NetworkState::FormatError);
}
#endif

void MediaPlayerPrivateHaikuMSE::cancelLoad()
{
    logInterval("the end"_s);
    m_isPlaying = false;
    m_timer.stop();
    m_presenter->cancel();
    if (m_mediaSourcePrivate)
        setClockRunning(false);
}

/** @brief Runs or holds the clock, through the audio renderer if there is one. */
void MediaPlayerPrivateHaikuMSE::setClockRunning(bool isRunning)
{
    m_isRunning = isRunning;
    auto renderer = m_mediaSourcePrivate->audioRenderer();
    if (renderer)
        renderer->setRunning(isRunning);
    // Also with a renderer, which does nothing if it is new and was never told to run.
    if (!renderer || !isRunning)
        m_mediaSourcePrivate->clock()->setRunning(isRunning);
}

void MediaPlayerPrivateHaikuMSE::play()
{
    if (RefPtr mediaSourcePrivate = m_mediaSourcePrivate) {
        for (Ref sourceBuffer : mediaSourcePrivate->sourceBuffers())
            downcast<SourceBufferPrivateHaiku>(sourceBuffer).retryAudioOutput();
    }
    if (!m_isPlaying)
        restartInterval(); // The pause is not part of it.
    m_isPlaying = true;
    update();
}

void MediaPlayerPrivateHaikuMSE::pause()
{
    logInterval("a pause"_s);
    m_isPlaying = false;
    update();
}

void MediaPlayerPrivateHaikuMSE::setRateDouble(double rate)
{
    m_rate = rate;
    if (m_mediaSourcePrivate)
        m_mediaSourcePrivate->clock()->setRate(rate);
    playbackRateChanged();
    update();
}

/** @brief Has the audio follow the clock's rate. */
void MediaPlayerPrivateHaikuMSE::playbackRateChanged()
{
    RefPtr player = m_player;
    RefPtr mediaSourcePrivate = m_mediaSourcePrivate;
    if (!player || !mediaSourcePrivate)
        return;
    for (Ref sourceBuffer : mediaSourcePrivate->sourceBuffers())
        downcast<SourceBufferPrivateHaiku>(sourceBuffer).playbackRateChanged(m_rate, player->preservesPitch());
}

bool MediaPlayerPrivateHaikuMSE::timeIsProgressing() const
{
    return m_isRunning;
}

void MediaPlayerPrivateHaikuMSE::setPageIsVisible(bool isVisible)
{
    if (isVisible == m_isVisible)
        return;
    m_isVisible = isVisible;
    m_presenter->setVisible(isVisible);
    m_isShowingFrame = false;
    if (RefPtr mediaSourcePrivate = m_mediaSourcePrivate) {
        for (Ref sourceBuffer : mediaSourcePrivate->sourceBuffers())
            downcast<SourceBufferPrivateHaiku>(sourceBuffer).shouldDecodeVideoChanged();
    }
    update();
}

/** @brief Whether playback, a seek or the first readyState above HaveMetadata has to wait for a picture that will come. */
bool MediaPlayerPrivateHaikuMSE::isWaitingForFrame() const
{
    if (!m_needsFrame || !m_isVisible || m_hasFailed || !m_mediaSourcePrivate)
        return false;
    auto decoder = m_mediaSourcePrivate->videoDecoder();
    return decoder && (m_isShowingFrame || !decoder->isIdle());
}

/**
 * @brief Whether the first picture's frames are buffered but not enqueued yet.
 *
 * During an append WebCore raises readyState when the buffered ranges have changed, and enqueues some tasks later, when the
 * append is complete. The decoder is idle in between, but not for lack of data. This ends with the first packet, or, if the
 * video track has nothing for the current time after all (a gap that WebCore tolerates), after half a second.
 */
bool MediaPlayerPrivateHaikuMSE::isWaitingForInput() const
{
    if (m_hasPicture || !m_isVisible || m_hasFailed || !m_mediaSourcePrivate || !m_inputDeadline || MediaClockHaiku::systemTime() >= *m_inputDeadline)
        return false;
    auto decoder = m_mediaSourcePrivate->videoDecoder();
    return decoder && !decoder->hasInput();
}

/**
 * @brief Where playback has to stop because a key is missing: the time of the frame that waits for it, infinite if none does.
 *
 * @a time itself if it is there already. That is so if what is missing is the first picture, or a seek's. And if the audio
 * renderer holds the clock: it does that as soon as it has nothing to play, which can be a little before the frame that waits.
 */
MediaTime MediaPlayerPrivateHaikuMSE::keyWaitTime(const MediaTime& time)
{
    std::optional<int64_t> waitTime;
    bool isReached = false;
    if (auto decoder = m_isVisible ? m_mediaSourcePrivate->videoDecoder() : nullptr; decoder && !decoder->nextFrame() && !m_isShowingFrame) {
        waitTime = decoder->keyWaitTime();
        isReached = waitTime && m_needsFrame;
    }
    if (auto renderer = m_mediaSourcePrivate->audioRenderer(); renderer && renderer->isUsable()) {
        if (auto audioTime = renderer->decoder().keyWaitTime()) {
            isReached = isReached || renderer->isWaitingForAudio();
            waitTime = std::min(waitTime.value_or(*audioTime), *audioTime);
        }
    }
    if (!waitTime || m_hasFailed || (m_lastSeekTarget && !m_isSeekEnqueued)) {
        m_reachedKeyWaitTime.reset();
        return MediaTime::positiveInfiniteTime();
    }
    // Once reached, until that key comes or a seek: this holds the clock, and then the renderer does not any more.
    if (isReached || waitTime == m_reachedKeyWaitTime) {
        m_reachedKeyWaitTime = waitTime;
        return time;
    }
    return MediaTime(*waitTime, 1000000);
}

/** @brief Has WebCore fire "waitingforkey", or go on. */
void MediaPlayerPrivateHaikuMSE::setWaitingForKey(bool isWaiting)
{
#if ENABLE(ENCRYPTED_MEDIA)
    if (std::exchange(m_isWaitingForKey, isWaiting) == isWaiting)
        return;
    notifyPlayerSoon([](auto& player) {
        player.waitingForKeyChanged();
    });
#else
    UNUSED_PARAM(isWaiting);
#endif
}

#if ENABLE(ENCRYPTED_MEDIA)
void MediaPlayerPrivateHaikuMSE::cdmInstanceAttached(CDMInstance& instance)
{
    m_decryptor = sampleDecryptorFor(instance);
    if (RefPtr mediaSourcePrivate = m_mediaSourcePrivate)
        mediaSourcePrivate->setDecryptor(m_decryptor);
}

void MediaPlayerPrivateHaikuMSE::cdmInstanceDetached(CDMInstance&)
{
    m_decryptor = nullptr;
    if (RefPtr mediaSourcePrivate = m_mediaSourcePrivate)
        mediaSourcePrivate->setDecryptor(nullptr);
}
#endif

void MediaPlayerPrivateHaikuMSE::initializationDataEncountered(const MediaSourceDemuxerHaiku::InitData& initData)
{
#if ENABLE(ENCRYPTED_MEDIA)
    if (RefPtr player = m_player)
        player->initializationDataEncountered(String::fromLatin1(initData.type), ArrayBuffer::tryCreate(initData.data));
#else
    UNUSED_PARAM(initData);
#endif
}

/** @brief Calls @a function later: WebCore reacts by calling this object, also while it is in a call to it. */
void MediaPlayerPrivateHaikuMSE::notifyPlayerSoon(Function<void(MediaPlayer&)>&& function)
{
    callOnMainThread([weakThis = WeakPtr { *this }, function = WTF::move(function)] {
        RefPtr protectedThis = weakThis;
        if (!protectedThis)
            return;
        if (RefPtr player = protectedThis->m_player)
            function(*player);
    });
}

void MediaPlayerPrivateHaikuMSE::update()
{
    assertIsMainThread();
    RefPtr mediaSourcePrivate = m_mediaSourcePrivate;
    if (!mediaSourcePrivate || m_isUpdating)
        return;
    Ref protectedThis { *this };
    SetForScope isUpdating { m_isUpdating, true };
    auto& clock = *mediaSourcePrivate->clock();

    if (clock.time() > toMicroseconds(m_holdTime))
        clock.setTime(toMicroseconds(m_holdTime));
    showDueFrame();
    if (m_lastSeekTarget && m_isSeekEnqueued && !isWaitingForFrame()) {
        MediaTime seekTime = std::exchange(m_lastSeekTarget, std::nullopt)->time;
        if (auto seekPromise = std::exchange(m_seekPromise, std::nullopt))
            seekPromise->resolve(seekTime);
    }

    MediaTime time = currentTime();
    const MediaTime keyTime = keyWaitTime(time);
    const bool isWaitingForKey = keyTime <= time;
    bool wasRunning = m_isRunning;
    bool canRun = m_isPlaying && !m_hasFailed && m_rate > 0 && !m_lastSeekTarget && !isWaitingForFrame() && !isWaitingForInput() && !isWaitingForKey;
    const bool hasFutureTime = canRun && mediaSourcePrivate->hasFutureTime();
    bool shouldRun = false;
    if (canRun) {
        // How long it can play, in real time.
        const MediaTime end = mediaSourcePrivate->nextStallTime(time);
        const int64_t ahead = hasFutureTime ? std::clamp<int64_t>((end - time).toDouble() / m_rate * 1000000, 1, 3600000000) : 0;
        // The output takes audio some time before it is heard. So with little data ahead that is what runs out first, and the
        // renderer holds the clock. Not if it is only the decoder that fell behind.
        constexpr int64_t littleAhead = 2 * AudioRendererHaiku::enoughToStart;
        auto renderer = mediaSourcePrivate->audioRenderer();
        const bool hasRunOut = !ahead ? time < mediaSourcePrivate->duration() : ahead < littleAhead && renderer && renderer->hasRunDry();
        if (wasRunning && hasRunOut)
            m_stall.begin();
        shouldRun = m_stall.mayRun(MediaClockHaiku::systemTime(), ahead, mediaSourcePrivate->isEnded() || end >= mediaSourcePrivate->duration());
    }
    if (!m_isPlaying || m_lastSeekTarget || m_hasFailed || mediaSourcePrivate->isEnded())
        m_stall.clear();
    setClockRunning(shouldRun);
    if (shouldRun) {
        m_holdTime = std::min(mediaSourcePrivate->nextStallTime(time), keyTime);
        MediaTime next = m_holdTime;
        if (auto decoder = mediaSourcePrivate->videoDecoder(); decoder && m_isVisible && !m_isShowingFrame) {
            if (auto frame = decoder->nextFrame())
                next = std::min(next, MediaTime(frame->presentationTime, 1000000));
        }
        // At least now and then, for whatever does not call update(). In whole milliseconds, rounded up.
        // If the audio renderer lets the clock wait, it says when that is over.
        double delay = clock.runningTime() ? std::clamp((next - time).toDouble() / m_rate, 0.0, 0.25) : 0.25;
        m_timer.startOneShot(Seconds::fromMilliseconds(std::ceil(delay * 1000)));
        if (int64_t now = MediaClockHaiku::systemTime(); now >= m_nextStatistics) {
            constexpr int64_t minute = 60000000;
            if (std::exchange(m_nextStatistics, now + minute))
                logStatistics();
        }
        constexpr int64_t interval = 5000000;
        if (MediaClockHaiku::systemTime() - m_logged.time >= interval)
            logInterval("playing"_s);
    } else if (isWaitingForInput())
        m_timer.startOneShot(Seconds::fromMicroseconds(std::max<int64_t>(*m_inputDeadline - MediaClockHaiku::systemTime(), 0) + 1000));
    else if (auto deadline = m_stall.deadline(); deadline && canRun)
        m_timer.startOneShot(Seconds::fromMicroseconds(std::max<int64_t>(*deadline - MediaClockHaiku::systemTime(), 0) + 1000));
    else
        m_timer.stop();

    // Tools/haiku-tests/mse/end-model.py goes through all orders of the events for these conditions.
    if (time < mediaSourcePrivate->duration() || !mediaSourcePrivate->isEnded())
        m_hasReportedEnd = false; // Not ended: data that is appended after endOfStream() opens the MediaSource again.
    else if ((m_isPlaying || wasRunning) && !m_lastSeekTarget && !m_hasFailed && m_rate > 0 && !std::exchange(m_hasReportedEnd, true)) {
        // Also if it was paused since the end was reached: HTMLMediaElement does that if it looks at the time before it hears
        // of the end, but fires "ended" only when it hears of it. And also while a picture is still awaited.
        logStatistics();
        notifyPlayerSoon([](auto& player) {
            player.timeChanged();
        });
    }
    setWaitingForKey(isWaitingForKey);
    if (wasRunning && canRun && !shouldRun && !m_hasReportedEnd) {
        // Out of data: have readyState lowered.
        callOnMainThread([mediaSourcePrivate] {
            if (RefPtr client = mediaSourcePrivate->client())
                client->monitorSourceBuffers();
        });
    }
    if (auto readyState = this->readyState(); readyState != m_reportedReadyState) {
        m_reportedReadyState = readyState;
        notifyPlayerSoon([](auto& player) {
            player.readyStateChanged();
        });
    }
}

/** @brief Has the presenter show the frame for the current time, if there is a new one, and get the one after it ready. */
void MediaPlayerPrivateHaikuMSE::showDueFrame()
{
    if (!m_isVisible || m_hasFailed || (m_lastSeekTarget && !m_isSeekEnqueued))
        return;
    auto decoder = m_mediaSourcePrivate->videoDecoder();
    if (!decoder)
        return;
    while (!m_isShowingFrame && !m_hasFailed) {
        auto frame = decoder->takeFrame(toMicroseconds(currentTime()), m_needsFrame);
        if (!frame)
            break;
        m_isShowingFrame = true;
        m_presenter->show(WTF::move(frame)); // May call didShowFrame().
    }
    if (m_isShowingFrame || m_hasFailed)
        return;
    if (auto next = decoder->nextFrame())
        m_presenter->prepare(WTF::move(next));
}

/** @brief The frame given to the presenter is on the screen; null: it cannot be shown. */
void MediaPlayerPrivateHaikuMSE::didShowFrame(const VideoFrameHaiku* frame)
{
    Ref protectedThis { *this };
    m_isShowingFrame = false;
    if (frame) {
        m_needsFrame = false;
        m_consecutiveShowErrors = 0;
        m_shownFrames++;
        if (!std::exchange(m_hasPicture, true)) {
            notifyPlayerSoon([](auto& player) {
                player.firstVideoFrameAvailable();
            });
        }
        setNaturalSize(FloatSize(frame->displayWidth, frame->displayHeight));
    } else {
        m_showErrors++;
        if (++m_consecutiveShowErrors >= VideoDecoderHaiku::maximumConsecutiveErrors) {
            RELEASE_LOG_ERROR(Media, "Haiku MSE: %u frames in a row cannot be shown", m_consecutiveShowErrors);
            setNetworkState(MediaPlayer::NetworkState::DecodeError);
        }
    }
    if (!m_isUpdating)
        update();
}

void MediaPlayerPrivateHaikuMSE::paint(GraphicsContext& context, const FloatRect& rect)
{
    if (!context.paintingDisabled())
        m_presenter->paint(context, rect, VideoPresenterHaiku::PaintTarget::Page);
}

void MediaPlayerPrivateHaikuMSE::paintCurrentFrameInContext(GraphicsContext& context, const FloatRect& rect)
{
    if (!context.paintingDisabled())
        m_presenter->paint(context, rect, VideoPresenterHaiku::PaintTarget::Canvas);
}

std::optional<VideoPlaybackQualityMetrics> MediaPlayerPrivateHaikuMSE::videoPlaybackQualityMetrics()
{
    auto decoder = m_mediaSourcePrivate ? m_mediaSourcePrivate->videoDecoder() : nullptr;
    if (!decoder)
        return std::nullopt;
    auto statistics = decoder->statistics();
    // The decoder's drops were never shown, and the presenter's were: neither counts twice, and there are never more than in all.
    return VideoPlaybackQualityMetrics { .totalVideoFrames = m_shownFrames + statistics.dropped, .droppedVideoFrames = statistics.dropped + m_presenter->missedFrames(), .corruptedVideoFrames = statistics.corrupted + m_showErrors };
}

/** @brief With WEBKIT_MEDIA_DEBUG=1, as for the progressive player. */
static bool shouldLogStatistics()
{
    static const bool isEnabled = [] {
        const char* value = getenv("WEBKIT_MEDIA_DEBUG");
        return value && *value && StringView::fromLatin1(value) != "0"_s;
    }();
    return isEnabled;
}

static double meanInMilliseconds(int64_t microseconds, uint32_t count)
{
    return count ? microseconds / 1000.0 / count : 0;
}

/** @brief Has the next logInterval() count from now on. */
MediaPlayerPrivateHaikuMSE::Logged MediaPlayerPrivateHaikuMSE::restartInterval()
{
    auto decoder = m_mediaSourcePrivate ? m_mediaSourcePrivate->videoDecoder() : nullptr;
    return std::exchange(m_logged, { MediaClockHaiku::systemTime(), m_presenter->statistics(), m_presenter->missedFrames(), decoder ? decoder->statistics().dropped : 0 });
}

/**
 * @brief Logs how many of the frames that were due since the last time got to the page: every 5 s, and before a seek, a pause,
 * another size and the end, so that each line is about one size and one stretch of the video.
 */
void MediaPlayerPrivateHaikuMSE::logInterval(ASCIILiteral reason)
{
    if (!shouldLogStatistics())
        return;
    const Logged last = restartInterval();
    const auto gaps = m_presenter->takeGaps();
    // A new decoder counts from 0.
    const uint32_t skipped = m_logged.decoderDropped - (m_logged.decoderDropped >= last.decoderDropped ? last.decoderDropped : 0);
    const uint32_t shown = m_logged.presenter.shown - last.presenter.shown;
    const uint32_t unseen = std::min(m_logged.missed - last.missed, shown) + skipped;
    const uint32_t due = shown + skipped;
    if (!due || !last.time)
        return;
    const uint32_t paints = m_logged.presenter.paints - last.presenter.paints;
    // Too long: the next picture came more than half a frame late, or was left out.
    const int64_t longest = gaps.empty() ? 0 : *std::max_element(gaps.begin(), gaps.end());
    const auto tooLong = std::count_if(gaps.begin(), gaps.end(), [limit = 1.5 * (m_logged.time - last.time) / due](auto gap) { return gap > limit; });
    SAFE_FPRINTF(stderr, "[mse] interval of %.1f s until %s, %dx%d: %u frames due, %u not seen = %.0f %% (%u skipped, %u not painted in time); %u paints, %.2f ms each; longest gap %.0f ms, %d gaps too long\n",
        (m_logged.time - last.time) / 1000000.0, reason, static_cast<int>(m_naturalSize.width()), static_cast<int>(m_naturalSize.height()),
        due, unseen, 100.0 * unseen / due, skipped, unseen - skipped, paints, meanInMilliseconds(m_logged.presenter.paintTime - last.presenter.paintTime, paints), longest / 1000.0, static_cast<int>(tooLong));
}

/** @brief What audio and video did so far, to standard error. At the end, and once a minute. */
void MediaPlayerPrivateHaikuMSE::logStatistics() const
{
    if (!shouldLogStatistics() || !m_mediaSourcePrivate)
        return;
    if (auto renderer = m_mediaSourcePrivate->audioRenderer()) {
        auto statistics = renderer->statistics();
        SAFE_FPRINTF(stderr, "[mse] audio: %s%s; %llu frames played, %llu skipped, %llu of silence, %u underruns; latency %.1f ms, off by %.1f ms, at worst %.1f ms; peak %.3f; %u corrupted\n",
            renderer->isUsable() ? "output works"_s : "no output, or not at this rate"_s, isMediaSilenced() ? ", silenced"_s : ""_s, static_cast<unsigned long long>(statistics.framesPlayed),
            static_cast<unsigned long long>(statistics.framesSkipped), static_cast<unsigned long long>(statistics.framesOfSilence), statistics.underruns,
            statistics.latency / 1000.0, statistics.error / 1000.0, statistics.worstError / 1000.0, statistics.peak, statistics.decoder.corrupted);
    }
    auto decoder = m_mediaSourcePrivate->videoDecoder();
    if (!decoder)
        return;
    auto statistics = decoder->statistics();
    const auto presenter = m_presenter->statistics();
    SAFE_FPRINTF(stderr, "[mse] %dx%d: decode %.2f ms (%u frames), convert %.2f ms (%u frames, %u shown), draw %.2f ms (%u paints, %u missed), at most %zu bitmaps; %u dropped, %u corrupted\n",
        static_cast<int>(m_naturalSize.width()), static_cast<int>(m_naturalSize.height()), meanInMilliseconds(statistics.decodeTime, statistics.decoded), statistics.decoded,
        meanInMilliseconds(presenter.conversionTime, presenter.converted), presenter.converted, presenter.shown, meanInMilliseconds(presenter.paintTime, presenter.paints), presenter.paints,
        m_presenter->missedFrames(), presenter.mostBitmaps, statistics.dropped, statistics.corrupted + m_showErrors);
}

void MediaPlayerPrivateHaikuMSE::bufferedChanged()
{
    update();
}

void MediaPlayerPrivateHaikuMSE::videoDecoderChanged()
{
    m_needsFrame = true;
    if (!m_mediaSourcePrivate || !m_mediaSourcePrivate->videoDecoder()) {
        // No video track is selected any more.
        m_presenter->show(nullptr);
        m_isShowingFrame = false;
        m_hasPicture = false;
    }
    update();
}

void MediaPlayerPrivateHaikuMSE::videoDecoderDidFlush()
{
    m_presenter->cancel();
    m_isShowingFrame = false;
}

void MediaPlayerPrivateHaikuMSE::videoDecoderDidSendEvent(VideoDecoderHaiku::Event event)
{
    if (event == VideoDecoderHaiku::Event::Failed) {
        if (auto decoder = m_mediaSourcePrivate->videoDecoder())
            RELEASE_LOG_ERROR(Media, "Haiku MSE: %s", decoder->errorMessage().c_str());
        setNetworkState(MediaPlayer::NetworkState::DecodeError);
    }
    update();
}

void MediaPlayerPrivateHaikuMSE::audioRendererChanged()
{
    if (auto renderer = m_mediaSourcePrivate ? m_mediaSourcePrivate->audioRenderer() : nullptr) {
        if (RefPtr player = m_player)
            renderer->setPlaybackRate(m_rate, player->preservesPitch()); // The SourceBuffer enqueues next.
        updateVolume();
    }
    update();
}

void MediaPlayerPrivateHaikuMSE::audioRendererDidSendEvent(AudioRendererHaiku::Event event)
{
    if (event == AudioRendererHaiku::Event::Failed) {
        if (auto renderer = m_mediaSourcePrivate->audioRenderer())
            RELEASE_LOG_ERROR(Media, "Haiku MSE: %s", renderer->decoder().errorMessage().c_str());
        setNetworkState(MediaPlayer::NetworkState::DecodeError);
    } else if (event == AudioRendererHaiku::Event::OutputFailed)
        logStatistics();
    update();
}

/** @brief After a flush: the target of a seek, else what follows on the audio that was handed to the output already. */
int64_t MediaPlayerPrivateHaikuMSE::audioStartTime(const AudioRendererHaiku& renderer) const
{
    int64_t time = toMicroseconds(currentTime());
    return m_lastSeekTarget ? time : std::max(time, renderer.handedOverUntil());
}

void MediaPlayerPrivateHaikuMSE::updateVolume()
{
    RefPtr player = m_player;
    auto renderer = m_mediaSourcePrivate ? m_mediaSourcePrivate->audioRenderer() : nullptr;
    if (player && renderer)
        renderer->setVolume(player->muted() ? 0 : player->volume());
}

void MediaPlayerPrivateHaikuMSE::videoTrackSizeChanged(const FloatSize& size)
{
    // Afterwards the size is that of the frame on screen: this segment's frames may come much later.
    if (!m_hasPicture)
        setNaturalSize(size);
}

bool MediaPlayerPrivateHaikuMSE::hasVideo() const
{
    return m_mediaSourcePrivate && m_mediaSourcePrivate->hasVideo();
}

bool MediaPlayerPrivateHaikuMSE::hasAudio() const
{
    return m_mediaSourcePrivate && m_mediaSourcePrivate->hasAudio();
}

MediaTime MediaPlayerPrivateHaikuMSE::duration() const
{
    return m_mediaSourcePrivate ? m_mediaSourcePrivate->duration() : MediaTime::zeroTime();
}

MediaTime MediaPlayerPrivateHaikuMSE::currentTime() const
{
    if (m_lastSeekTarget)
        return m_lastSeekTarget->time;
    if (!m_mediaSourcePrivate)
        return MediaTime::zeroTime();
    int64_t time = m_mediaSourcePrivate->clock()->time();
    // The clock may have gone on since the data ended. Its microseconds cannot express every end time either, and WebCore
    // compares it with the duration.
    return time >= toMicroseconds(m_holdTime) ? m_holdTime : MediaTime(time, 1000000);
}

Ref<MediaTimePromise> MediaPlayerPrivateHaikuMSE::seekToTarget(const SeekTarget& target)
{
    logInterval("a seek"_s);
    // Wait until the target is buffered, then have the SourceBuffers flush the decoder and enqueue from there. update()
    // ends the seek.
    RefPtr mediaSourcePrivate = m_mediaSourcePrivate;
    if (!mediaSourcePrivate)
        return MediaTimePromise::createAndReject(PlatformMediaError::NotSupportedError);
    m_lastSeekTarget = target;
    m_isSeekEnqueued = false;
    m_hasReportedEnd = false;
    m_reachedKeyWaitTime.reset();
    m_seekPromise.emplace(PlatformMediaError::Cancelled); // Rejects that of a seek still going on.
    Ref<MediaTimePromise> promise = *m_seekPromise;
    update(); // Holds the clock.
    mediaSourcePrivate->waitForTarget(target)->whenSettled(RunLoop::currentSingleton(), [weakThis = WeakPtr { *this }, seekID = ++m_seekID](auto&& result) {
        RefPtr protectedThis = weakThis;
        if (!protectedThis || seekID != protectedThis->m_seekID)
            return;
        if (!result) {
            protectedThis->rejectSeek(result.error());
            return;
        }
        MediaTime seekTime = *result;
        protectedThis->m_lastSeekTarget = SeekTarget { seekTime }; // Audio begins there: see audioStartTime().
        protect(protectedThis->m_mediaSourcePrivate)->reenqueueMediaForTime(seekTime)->whenSettled(RunLoop::currentSingleton(), [weakThis, seekID, seekTime](auto&& result) {
            RefPtr protectedThis = weakThis;
            if (!protectedThis || seekID != protectedThis->m_seekID)
                return;
            if (!result) {
                // GenericPromise: no error value.
                protectedThis->rejectSeek(PlatformMediaError::Cancelled);
                return;
            }
            protectedThis->m_isSeekEnqueued = true;
            protectedThis->m_needsFrame = true;
            protectedThis->m_holdTime = seekTime; // Until the clock runs: exactly the time that was asked for.
            protectedThis->m_mediaSourcePrivate->clock()->setTime(toMicroseconds(seekTime));
            protectedThis->update();
        });
    });
    return promise;
}

/**
 * @brief Ends a seek that failed: the current time is again the one before it, where the clock holds, and playback can go on.
 *
 * That is when the MediaSource is detached while the seek waits for data. Mostly the element is going away or loads
 * something else then. But the player lives on after a fatal error (HTMLMediaElement::mediaLoadingFailedFatally()), and when
 * the MediaSource is from another document that goes away (MediaSource::stop()). There is no data to play in these cases, so
 * it stays at that time; the SourceBuffers enqueue again in case there is.
 */
void MediaPlayerPrivateHaikuMSE::rejectSeek(PlatformMediaError error)
{
    m_lastSeekTarget.reset();
    m_isSeekEnqueued = false;
    if (auto seekPromise = std::exchange(m_seekPromise, std::nullopt))
        seekPromise->reject(error);
    // They ignored the decoder's requests for input while the seek was pending.
    if (RefPtr mediaSourcePrivate = m_mediaSourcePrivate)
        mediaSourcePrivate->reenqueueMediaForTime(currentTime());
    update();
}

MediaPlayer::ReadyState MediaPlayerPrivateHaikuMSE::readyState() const
{
    if (!m_mediaSourcePrivate)
        return MediaPlayer::ReadyState::HaveNothing;
    auto readyState = m_mediaSourcePrivate->mediaPlayerReadyState();
    // After an error it does not rise any more: no "canplay", no "playing".
    if (m_hasFailed)
        return std::min(readyState, m_reportedReadyState);
    // The MediaSource has "future data" with the first piece that comes, but playback does not go on with that yet.
    if (m_stall.isStalled())
        readyState = std::min(readyState, MediaPlayer::ReadyState::HaveCurrentData);
    // As "wait for key" in the specification has it.
    if (m_isWaitingForKey)
        readyState = std::min(readyState, MediaPlayer::ReadyState::HaveCurrentData);
    // "loadeddata" says that there is a picture. This only delays it, and never takes back what was reported.
    if (!m_hasPicture && m_reportedReadyState < MediaPlayer::ReadyState::HaveCurrentData && (isWaitingForFrame() || isWaitingForInput()))
        readyState = std::min(readyState, MediaPlayer::ReadyState::HaveMetadata);
    return readyState;
}

void MediaPlayerPrivateHaikuMSE::readyStateFromMediaSourceChanged()
{
    constexpr int64_t longestWaitForInput = 500000;
    if (!m_mediaSourcePrivate || m_mediaSourcePrivate->mediaPlayerReadyState() < MediaPlayer::ReadyState::HaveCurrentData)
        m_inputDeadline.reset();
    else if (!m_inputDeadline)
        m_inputDeadline = MediaClockHaiku::systemTime() + longestWaitForInput;
    m_reportedReadyState = readyState();
    if (RefPtr player = m_player)
        player->readyStateChanged();
    update();
}

void MediaPlayerPrivateHaikuMSE::characteristicsFromMediaSourceChanged()
{
    if (RefPtr player = m_player)
        player->characteristicChanged();
}

void MediaPlayerPrivateHaikuMSE::seekableRangesFromMediaSourceChanged()
{
    if (RefPtr player = m_player)
        player->seekableTimeRangesChanged();
}

void MediaPlayerPrivateHaikuMSE::notifyActiveSourceBuffersChanged()
{
    if (RefPtr player = m_player)
        player->activeSourceBuffersChanged();
}

void MediaPlayerPrivateHaikuMSE::mediaSourceHasRetrievedAllData()
{
    setNetworkState(MediaPlayer::NetworkState::Loaded);
    update();
}

const PlatformTimeRanges& MediaPlayerPrivateHaikuMSE::buffered() const
{
    // MediaPlayer asks the MediaSource for buffered ranges when one is attached; this is never the answer.
    return PlatformTimeRanges::emptyRanges();
}

ColorSpace MediaPlayerPrivateHaikuMSE::colorSpace()
{
    return ColorSpace::SRGB();
}

void MediaPlayerPrivateHaikuMSE::updateDuration(const MediaTime&)
{
    if (RefPtr player = m_player)
        player->durationChanged();
    update();
}

void MediaPlayerPrivateHaikuMSE::setNaturalSize(const FloatSize& size)
{
    if (size == m_naturalSize)
        return;
    logInterval("another size"_s);
    m_naturalSize = size;
    if (RefPtr player = m_player)
        player->sizeChanged();
}

void MediaPlayerPrivateHaikuMSE::setNetworkState(MediaPlayer::NetworkState state)
{
    if (state == m_networkState || m_hasFailed)
        return;
    m_hasFailed = state >= MediaPlayer::NetworkState::FormatError;
    m_networkState = state;
    notifyPlayerSoon([](auto& player) {
        player.networkStateChanged();
    });
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
