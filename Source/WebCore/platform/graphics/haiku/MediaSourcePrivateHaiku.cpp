/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "MediaSourcePrivateHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "FloatSize.h"
#include "Logging.h"
#include "MIMEType.h"
#include "MediaPlayerPrivateHaikuMSE.h"
#include "MediaSourcePrivateClient.h"
#include "SourceBufferPrivateHaiku.h"

namespace WebCore {

Ref<MediaSourcePrivateHaiku> MediaSourcePrivateHaiku::create(MediaPlayerPrivateHaikuMSE& player, MediaSourcePrivateClient& client)
{
    Ref source = adoptRef(*new MediaSourcePrivateHaiku(player, client));
    client.setPrivateAndOpen(source.copyRef());
    return source;
}

MediaSourcePrivateHaiku::MediaSourcePrivateHaiku(MediaPlayerPrivateHaikuMSE& player, MediaSourcePrivateClient& client)
    : MediaSourcePrivate(client)
    , m_player(player)
#if !RELEASE_LOG_DISABLED
    , m_logger(player.mediaPlayerLogger())
    , m_logIdentifier(player.mediaPlayerLogIdentifier())
#endif
{
#if !RELEASE_LOG_DISABLED
    client.setLogIdentifier(m_logIdentifier);
#endif
}

MediaSourcePrivateHaiku::~MediaSourcePrivateHaiku() = default;

MediaSourcePrivate::AddStatus MediaSourcePrivateHaiku::addSourceBuffer(const MIMEType& mimeType, const MediaSourceConfiguration&, RefPtr<SourceBufferPrivate>& sourceBufferPrivate)
{
    MediaEngineSupportParameters parameters {
        .platformType = PlatformMediaDecodingType::MediaSource,
        .type = mimeType
    };
    if (MediaPlayerPrivateHaikuMSE::supportsType(parameters) == MediaPlayer::SupportsType::IsNotSupported)
        return AddStatus::NotSupported;

    // supportsType() accepted only {audio,video}/{mp4,webm}.
    auto container = mimeType.essence().endsWith("/webm"_s) ? MediaSourceDemuxerHaiku::Container::WebM : MediaSourceDemuxerHaiku::Container::Mp4;
    {
        Locker locker { m_lock };
        m_sourceBuffers.append(SourceBufferPrivateHaiku::create(*this, container));
        sourceBufferPrivate = m_sourceBuffers.last();
    }
    sourceBufferPrivate->setMediaSourceDuration(duration());
    return AddStatus::Ok;
}

RefPtr<MediaPlayerPrivateInterface> MediaSourcePrivateHaiku::player() const
{
    return m_player.get();
}

void MediaSourcePrivateHaiku::setPlayer(MediaPlayerPrivateInterface* player)
{
    m_player = downcast<MediaPlayerPrivateHaikuMSE>(player);
}

void MediaSourcePrivateHaiku::durationChanged(const MediaTime& duration)
{
    MediaSourcePrivate::durationChanged(duration);
    if (RefPtr player = m_player)
        player->updateDuration(duration);
}

void MediaSourcePrivateHaiku::bufferedChanged(PlatformTimeRanges&& buffered)
{
    MediaSourcePrivate::bufferedChanged(WTF::move(buffered));
    if (RefPtr player = m_player)
        player->bufferedChanged();
}

void MediaSourcePrivateHaiku::notifyActiveSourceBuffersChanged()
{
    if (RefPtr player = m_player)
        player->notifyActiveSourceBuffersChanged();
}

void MediaSourcePrivateHaiku::setDecryptor(std::shared_ptr<SampleDecryptorHaiku> decryptor)
{
    m_decryptor = WTF::move(decryptor);
    for (Ref sourceBuffer : sourceBuffers())
        downcast<SourceBufferPrivateHaiku>(sourceBuffer).decryptorChanged();
}

void MediaSourcePrivateHaiku::initializationDataEncountered(const MediaSourceDemuxerHaiku::InitData& initData)
{
    if (RefPtr player = m_player)
        player->initializationDataEncountered(initData);
}

void MediaSourcePrivateHaiku::videoTrackSizeChanged(const FloatSize& size)
{
    if (RefPtr player = m_player)
        player->videoTrackSizeChanged(size);
}

void MediaSourcePrivateHaiku::setVideoDecoder(const std::shared_ptr<VideoDecoderHaiku>& decoder)
{
    m_videoDecoder = decoder;
    if (RefPtr player = m_player)
        player->videoDecoderChanged();
}

void MediaSourcePrivateHaiku::videoDecoderDidFlush()
{
    if (RefPtr player = m_player)
        player->videoDecoderDidFlush();
}

void MediaSourcePrivateHaiku::videoDecoderDidSendEvent(VideoDecoderHaiku::Event event)
{
    if (RefPtr player = m_player)
        player->videoDecoderDidSendEvent(event);
}

bool MediaSourcePrivateHaiku::shouldDecodeVideo() const
{
    RefPtr player = m_player;
    return player && player->isVisible();
}

void MediaSourcePrivateHaiku::setAudioRenderer(const std::shared_ptr<AudioRendererHaiku>& renderer)
{
    m_audioRenderer = renderer;
    if (RefPtr player = m_player)
        player->audioRendererChanged();
}

void MediaSourcePrivateHaiku::audioRendererDidSendEvent(AudioRendererHaiku::Event event)
{
    if (RefPtr player = m_player)
        player->audioRendererDidSendEvent(event);
}

int64_t MediaSourcePrivateHaiku::audioStartTime(const AudioRendererHaiku& renderer) const
{
    RefPtr player = m_player;
    return player ? player->audioStartTime(renderer) : m_clock->time();
}

#if !RELEASE_LOG_DISABLED
WTFLogChannel& MediaSourcePrivateHaiku::logChannel() const
{
    return LogMediaSource;
}
#endif

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
