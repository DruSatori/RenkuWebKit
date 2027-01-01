/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

using status_t = int32_t;
using thread_id = int32_t;
using bigtime_t = int64_t;
enum { B_OK = 0, B_ERROR = -1, B_NORMAL_PRIORITY = 10 };

inline void snooze(bigtime_t time) { std::this_thread::sleep_for(std::chrono::microseconds(time)); }

inline std::mutex threadsLock;
inline std::map<thread_id, std::function<void()>> threads;

inline thread_id spawn_thread(status_t (*function)(void*), const char*, int, void* argument)
{
    std::lock_guard locker { threadsLock };
    static thread_id next = 1;
    threads[next] = [=] { function(argument); };
    return next++;
}

inline void resume_thread(thread_id thread)
{
    std::lock_guard locker { threadsLock };
    std::thread(threads[thread]).detach();
    threads.erase(thread);
}
