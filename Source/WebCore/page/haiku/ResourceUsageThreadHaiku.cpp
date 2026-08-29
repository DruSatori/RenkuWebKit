/*
 * Copyright (C) 2026 Haiku, inc
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "ResourceUsageThread.h"

#if ENABLE(RESOURCE_USAGE)

#include <JavaScriptCore/GCActivityCallback.h>
#include <JavaScriptCore/VM.h>
#include <OS.h>
#include <wtf/haiku/CurrentProcessMemoryStatus.h>

namespace WebCore {

void ResourceUsageThread::platformSaveStateBeforeStarting()
{
    // ENABLE_SAMPLING_PROFILER is OFF on Haiku; nothing to snapshot.
}

static float cpuUsage()
{
    static uint32 cpuCount = 0;
    static bigtime_t lastSampleTime = 0;
    static bigtime_t lastCpuTime = 0;

    if (!cpuCount) {
        system_info sysinfo;
        cpuCount = (get_system_info(&sysinfo) == B_OK && sysinfo.cpu_count) ? sysinfo.cpu_count : 1;
    }

    team_usage_info usage;
    if (get_team_usage_info(B_CURRENT_TEAM, B_TEAM_USAGE_SELF, &usage) != B_OK)
        return 0;

    bigtime_t now = system_time();
    bigtime_t currentCpuTime = usage.user_time + usage.kernel_time;

    if (!lastSampleTime) {
        lastSampleTime = now;
        lastCpuTime = currentCpuTime;
        return 0;
    }

    bigtime_t elapsed = now - lastSampleTime;
    bigtime_t cpuDelta = currentCpuTime > lastCpuTime ? currentCpuTime - lastCpuTime : 0;
    lastSampleTime = now;
    lastCpuTime = currentCpuTime;

    if (elapsed <= 0)
        return 0;

    float value = 100.0f * cpuDelta / (elapsed * cpuCount);
    return clampTo<float>(value, 0, 100);
}

void ResourceUsageThread::platformCollectCPUData(JSC::VM*, ResourceUsageData& data)
{
    data.cpu = cpuUsage();

    // TODO: Exclude the ResourceUsage thread.
    data.cpuExcludingDebuggerThreads = data.cpu;
}

void ResourceUsageThread::platformCollectMemoryData(JSC::VM* vm, ResourceUsageData& data)
{
    ProcessMemoryStatus memoryStatus;
    currentProcessMemoryStatus(memoryStatus);
    data.totalDirtySize = memoryStatus.resident > memoryStatus.shared
        ? memoryStatus.resident - memoryStatus.shared
        : memoryStatus.resident;

    size_t currentGCHeapCapacity = vm->heap.blockBytesAllocated();
    size_t currentGCOwnedExtra = vm->heap.extraMemorySize();
    size_t currentGCOwnedExternal = vm->heap.externalMemorySize();
    RELEASE_ASSERT(currentGCOwnedExternal <= currentGCOwnedExtra);

    data.categories[MemoryCategory::GCHeap].dirtySize = currentGCHeapCapacity;
    data.categories[MemoryCategory::GCOwned].dirtySize = currentGCOwnedExtra - currentGCOwnedExternal;
    data.categories[MemoryCategory::GCOwned].externalSize = currentGCOwnedExternal;

    size_t categoriesTotalSize = 0;
    for (auto& category : data.categories)
        categoriesTotalSize += category.totalSize();
    if (data.totalDirtySize > categoriesTotalSize)
        data.categories[MemoryCategory::Other].dirtySize = data.totalDirtySize - categoriesTotalSize;

    data.totalExternalSize = currentGCOwnedExternal;

    data.timeOfNextEdenCollection = data.timestamp + vm->heap.edenActivityCallback()->timeUntilFire().value_or(Seconds(std::numeric_limits<double>::infinity()));
    data.timeOfNextFullCollection = data.timestamp + vm->heap.fullActivityCallback()->timeUntilFire().value_or(Seconds(std::numeric_limits<double>::infinity()));
}

} // namespace WebCore

#endif // ENABLE(RESOURCE_USAGE)
