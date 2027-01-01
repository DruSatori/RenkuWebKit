/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "PlatformMediaEngineConfigurationFactoryHaiku.h"

#if ENABLE(VIDEO)

#include "MediaPlayer.h"
#include "PlatformMediaCapabilitiesDecodingInfo.h"
#include "PlatformMediaDecodingConfiguration.h"
#include "SmoothVideoLimitsHaiku.h"
#include <wtf/Function.h>

namespace WebCore {

/** @brief Whether the engine for @a configuration's kind of source (file or MediaSource) plays @a contentType. */
static bool isSupported(const PlatformMediaDecodingConfiguration& configuration, const String& contentType)
{
    MediaEngineSupportParameters parameters {
        .platformType = configuration.type,
        .type = MIMEType::parse(contentType),
        .allowedMediaContainerTypes = configuration.allowedMediaContainerTypes,
        .allowedMediaCodecTypes = configuration.allowedMediaCodecTypes
    };
    if (!parameters.type)
        return false;

    // "Maybe" is the answer to a type without codecs. MediaCapabilities lets those through only where the container says it all.
    auto supported = MediaPlayer::supportsType(parameters);
    return parameters.type->codecs().isEmpty() ? supported != MediaPlayer::SupportsType::IsNotSupported : supported == MediaPlayer::SupportsType::IsSupported;
}

/** @brief Frames are shown as 8 bit sRGB, without tone mapping. */
static bool canShowColors(const PlatformMediaCapabilitiesVideoConfiguration& video)
{
    return !video.hdrMetadataType
        && video.colorGamut.value_or(PlatformMediaCapabilitiesColorGamut::SRGB) == PlatformMediaCapabilitiesColorGamut::SRGB
        && video.transferFunction.value_or(PlatformMediaCapabilitiesTransferFunction::SRGB) == PlatformMediaCapabilitiesTransferFunction::SRGB;
}

void createMediaPlayerDecodingConfigurationHaiku(PlatformMediaDecodingConfiguration&& configuration, Function<void(PlatformMediaCapabilitiesDecodingInfo&&)>&& callback)
{
    PlatformMediaCapabilitiesDecodingInfo info;
    info.supported = configuration.type != PlatformMediaDecodingType::MediaStream;
    info.smooth = true;
    info.powerEfficient = !configuration.video;

    if (auto& video = configuration.video) {
        info.supported = info.supported && isSupported(configuration, video->contentType) && canShowColors(*video) && !video->alphaChannel.value_or(false);
        info.smooth = SmoothVideoLimitsHaiku::isSmooth(video->width, video->height, video->framerate);
    }
    if (auto& audio = configuration.audio)
        info.supported = info.supported && isSupported(configuration, audio->contentType) && !audio->spatialRendering.value_or(false);

    if (!info.supported)
        info.smooth = info.powerEfficient = false;

    info.configuration = WTF::move(configuration);
    callback(WTF::move(info));
}

} // namespace WebCore

#endif // ENABLE(VIDEO)
