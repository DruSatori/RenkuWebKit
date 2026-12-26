/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "MediaPlayerPrivateHaikuMSE.h"

#if ENABLE(MEDIA_SOURCE)

#include "AV1Utilities.h"
#include "ColorSpace.h"
#include "HEVCUtilities.h"
#include "Logging.h"
#include "MediaPlayer.h"
#include "MediaSourcePrivateClient.h"
#include "MediaSourcePrivateHaiku.h"
#include "PlatformTimeRanges.h"
#include "VP9Utilities.h"
#include <cstdlib>
#include <wtf/MainThread.h>
#include <wtf/RunLoop.h>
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

/** @brief Whether WEBKIT_MSE is set to anything but "" or "0". Read once. Milestone 1 only (no playback yet). */
static bool isMediaSourceEngineEnabled()
{
    static const bool enabled = [] {
        const char* value = getenv("WEBKIT_MSE");
        if (!value)
            return false;
        auto string = StringView::fromLatin1(value);
        return !string.isEmpty() && string != "0"_s;
    }();
    return enabled;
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
    if (parameters.platformType != PlatformMediaDecodingType::MediaSource || !isMediaSourceEngineEnabled())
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
{
}

MediaPlayerPrivateHaikuMSE::~MediaPlayerPrivateHaikuMSE() = default;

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
}

#if ENABLE(MEDIA_STREAM)
void MediaPlayerPrivateHaikuMSE::load(MediaStreamPrivate&)
{
    setNetworkState(MediaPlayer::NetworkState::FormatError);
}
#endif

void MediaPlayerPrivateHaikuMSE::cancelLoad()
{
}

void MediaPlayerPrivateHaikuMSE::play()
{
    // Milestone 1: frames are buffered but nothing decodes or renders them yet. Fail visibly (the element gets a
    // MEDIA_ERR_DECODE "error" event) rather than sit in "playing" with a frozen clock.
    RELEASE_LOG_ERROR(Media, "Haiku MSE: playback is not implemented yet (milestone 2); failing the media element");
    callOnMainThread([weakThis = WeakPtr { *this }] {
        if (RefPtr protectedThis = weakThis)
            protectedThis->setNetworkState(MediaPlayer::NetworkState::DecodeError);
    });
}

void MediaPlayerPrivateHaikuMSE::pause()
{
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
    return m_lastSeekTarget ? m_lastSeekTarget->time : m_currentTime;
}

Ref<MediaTimePromise> MediaPlayerPrivateHaikuMSE::seekToTarget(const SeekTarget& target)
{
    // As MockMediaPlayerMediaSource: wait until the target is buffered, then have the SourceBuffers re-enqueue
    // from there (milestone 2 will flush the decoders at that point).
    RefPtr mediaSourcePrivate = m_mediaSourcePrivate;
    if (!mediaSourcePrivate)
        return MediaTimePromise::createAndReject(PlatformMediaError::NotSupportedError);
    m_lastSeekTarget = target;
    m_seekPromise.emplace(PlatformMediaError::Cancelled);
    Ref<MediaTimePromise> promise = *m_seekPromise;
    mediaSourcePrivate->waitForTarget(target)->whenSettled(RunLoop::currentSingleton(), [weakThis = WeakPtr { *this }](auto&& result) {
        RefPtr protectedThis = weakThis;
        if (!protectedThis)
            return;
        if (!result) {
            if (auto seekPromise = std::exchange(protectedThis->m_seekPromise, std::nullopt))
                seekPromise->reject(result.error());
            return;
        }
        MediaTime seekTime = *result;
        protect(protectedThis->m_mediaSourcePrivate)->reenqueueMediaForTime(seekTime)->whenSettled(RunLoop::currentSingleton(), [weakThis, seekTime](auto&& result) {
            RefPtr protectedThis = weakThis;
            if (!protectedThis)
                return;
            if (!result) {
                // GenericPromise: no error value.
                if (auto seekPromise = std::exchange(protectedThis->m_seekPromise, std::nullopt))
                    seekPromise->reject(PlatformMediaError::Cancelled);
                return;
            }
            protectedThis->m_lastSeekTarget.reset();
            protectedThis->m_currentTime = seekTime;
            if (auto seekPromise = std::exchange(protectedThis->m_seekPromise, std::nullopt))
                seekPromise->resolve(seekTime);
        });
    });
    return promise;
}

MediaPlayer::ReadyState MediaPlayerPrivateHaikuMSE::readyState() const
{
    return m_mediaSourcePrivate ? m_mediaSourcePrivate->mediaPlayerReadyState() : MediaPlayer::ReadyState::HaveNothing;
}

void MediaPlayerPrivateHaikuMSE::readyStateFromMediaSourceChanged()
{
    if (RefPtr player = m_player)
        player->readyStateChanged();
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
}

void MediaPlayerPrivateHaikuMSE::setNaturalSize(const FloatSize& size)
{
    if (size == m_naturalSize)
        return;
    m_naturalSize = size;
    if (RefPtr player = m_player)
        player->sizeChanged();
}

void MediaPlayerPrivateHaikuMSE::setNetworkState(MediaPlayer::NetworkState state)
{
    if (state == m_networkState)
        return;
    m_networkState = state;
    if (RefPtr player = m_player)
        player->networkStateChanged();
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
