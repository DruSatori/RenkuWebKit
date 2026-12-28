/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "SoundPlayerTeardownHaiku.h"

#include <wtf/Condition.h>
#include <wtf/Lock.h>
#include <wtf/MainThread.h>
#include <wtf/MonotonicTime.h>

namespace WebCore {

static Lock teardownLock;
static Condition teardownDone;
static int pendingTeardowns WTF_GUARDED_BY_LOCK(teardownLock) = 0;

void soundPlayerTeardownBegan()
{
    Locker locker { teardownLock };
    pendingTeardowns++;
}

void soundPlayerTeardownEnded()
{
    Locker locker { teardownLock };
    ASSERT(pendingTeardowns > 0);
    pendingTeardowns--;
    teardownDone.notifyAll();
}

SoundPlayerTeardownWait waitForSoundPlayerTeardowns()
{
    ASSERT(!isMainThread());
    constexpr Seconds longestWait = 2_s;
    auto start = MonotonicTime::now();
    SoundPlayerTeardownWait result;
    {
        Locker locker { teardownLock };
        result.pending = pendingTeardowns;
        if (!result.pending)
            return result;
        result.isDone = teardownDone.waitFor(teardownLock, longestWait, [] {
            assertIsHeld(teardownLock);
            return !pendingTeardowns;
        });
    }
    result.duration = MonotonicTime::now() - start;
    return result;
}

} // namespace WebCore
