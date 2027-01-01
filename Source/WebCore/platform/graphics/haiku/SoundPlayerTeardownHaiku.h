/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#include <wtf/Seconds.h>

namespace WebCore {

/**
 * @brief Keeps a new BSoundPlayer from overlapping with ones that are still being deleted, across all media players of this
 * process.
 *
 * An old player stays connected to the system mixer until its teardown has deleted it, which can take as long as its
 * callback is stuck in a read (18 s seen, ADDON-SERVER-CRASH.md §2). Connecting a new player meanwhile is the overlap
 * seen before media_addon_server's `BTimeSource::GetTime: fBuf == NULL` crash, so a new player waits a little for it;
 * not longer, as audio should not stay out for as long as an old player is stuck. Mitigation, not a proven fix.
 *
 * Call soundPlayerTeardownBegan() once it is certain that a BSoundPlayer will be deleted, and soundPlayerTeardownEnded()
 * when it has been. Both may be called on any thread and only take a lock for a moment.
 */
void soundPlayerTeardownBegan();
void soundPlayerTeardownEnded();

struct SoundPlayerTeardownWait {
    int pending { 0 }; /**< BSoundPlayers that were being deleted at first. */
    bool isDone { true }; /**< They all were deleted in time. */
    Seconds duration;
};
/** @brief Waits up to 2 seconds until no BSoundPlayer is being deleted. Never on the main thread. */
SoundPlayerTeardownWait waitForSoundPlayerTeardowns();

} // namespace WebCore
