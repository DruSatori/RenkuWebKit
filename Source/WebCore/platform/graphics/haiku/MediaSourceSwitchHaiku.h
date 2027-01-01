/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

namespace WebCore {

/**
 * @brief Whether Media Source Extensions are on. The one place that decides it.
 *
 * It has four users: the default of the MediaSourceEnabled preference (WebKit::defaultMediaSourceEnabled()), which
 * exposes the MediaSource interfaces to pages; SettingsBase::platformDefaultMediaSourceEnabled(), which sets that
 * setting again on every main frame load without a website policy for it; the media engine
 * (MediaPlayerPrivateHaikuMSE::supportsType()); and the user agent for YouTube (standardUserAgentForURL()).
 * On, unless WEBKIT_MSE is set to "" or "0": the way back for a user who has trouble with it.
 */
WEBCORE_EXPORT bool isMediaSourceEnabledByDefault();

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
