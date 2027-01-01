/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#include <cstdlib>
#include <string_view>

namespace WebCore {

/**
 * @brief Whether WEBKIT_MEDIA_SILENT is set to anything but "" or "0". For tests on machines that must stay quiet.
 *
 * The media players then do everything as usual, up to asking the sound card for time, but the last thing they do to each
 * buffer is to overwrite it with silence. It covers the progressive player and the one for Media Source Extensions: all that
 * plays media in this port (Web Audio, media streams and speech synthesis are not built). It does not cover the system's own
 * sounds: beep() for an editing command that is not possible, BAlert, notifications.
 *
 * Read once. The first call must not be on a real-time thread.
 */
inline bool isMediaSilenced()
{
    static const bool isSilenced = [] {
        const char* value = getenv("WEBKIT_MEDIA_SILENT");
        return value && *value && std::string_view(value) != "0";
    }();
    return isSilenced;
}

} // namespace WebCore
