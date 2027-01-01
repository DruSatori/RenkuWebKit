/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#include <wtf/Forward.h>

namespace WebCore {

struct PlatformMediaCapabilitiesDecodingInfo;
struct PlatformMediaDecodingConfiguration;

/**
 * @brief Answers navigator.mediaCapabilities.decodingInfo(): supported as the media engines say it for the same type (so as
 * MediaSource.isTypeSupported() and canPlayType()), smooth by SmoothVideoLimitsHaiku.h, and power efficient only without
 * video, as there is no hardware decoding.
 */
void createMediaPlayerDecodingConfigurationHaiku(PlatformMediaDecodingConfiguration&&, Function<void(PlatformMediaCapabilitiesDecodingInfo&&)>&&);

} // namespace WebCore
