/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "MediaSourcePrivate.h"
#include <wtf/LoggerHelper.h>
#include <wtf/WeakPtr.h>

namespace WebCore {

class FloatSize;
class MediaPlayerPrivateHaikuMSE;

/**
 * @brief MediaSourcePrivate of the Haiku MSE engine: creates SourceBufferPrivateHaiku objects and forwards
 * duration and track changes to MediaPlayerPrivateHaikuMSE. Main thread only (the base class's dispatcher is the
 * main WorkQueue), as MockMediaSourcePrivate.
 */
class MediaSourcePrivateHaiku final
    : public MediaSourcePrivate
#if !RELEASE_LOG_DISABLED
    , private LoggerHelper
#endif
{
public:
    static Ref<MediaSourcePrivateHaiku> create(MediaPlayerPrivateHaikuMSE&, MediaSourcePrivateClient&);
    virtual ~MediaSourcePrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }

    RefPtr<MediaPlayerPrivateInterface> player() const final;
    void setPlayer(MediaPlayerPrivateInterface*) final;

    /** @brief Called by a SourceBufferPrivateHaiku when an initialization segment has a video track. */
    void videoTrackSizeChanged(const FloatSize&);

#if !RELEASE_LOG_DISABLED
    const Logger& logger() const final { return m_logger.get(); }
    ASCIILiteral logClassName() const final { return "MediaSourcePrivateHaiku"_s; }
    uint64_t logIdentifier() const final { return m_logIdentifier; }
    WTFLogChannel& logChannel() const final;

    uint64_t nextSourceBufferLogIdentifier() { return childLogIdentifier(m_logIdentifier, ++m_nextSourceBufferID); }
#endif

private:
    MediaSourcePrivateHaiku(MediaPlayerPrivateHaikuMSE&, MediaSourcePrivateClient&);

    AddStatus addSourceBuffer(const MIMEType&, const MediaSourceConfiguration&, RefPtr<SourceBufferPrivate>&) final;
    void durationChanged(const MediaTime&) final;
    void notifyActiveSourceBuffersChanged() final;

    WeakPtr<MediaPlayerPrivateHaikuMSE> m_player;
#if !RELEASE_LOG_DISABLED
    const Ref<const Logger> m_logger;
    const uint64_t m_logIdentifier;
    uint64_t m_nextSourceBufferID { 0 };
#endif
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaSourcePrivateHaiku)
static bool isType(const WebCore::MediaSourcePrivate& mediaSource) { return mediaSource.platformType() == WebCore::MediaPlatformType::Haiku; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
