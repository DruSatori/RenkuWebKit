/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Included before everything else in the host test: see AUDIO_TEST_POINT in AudioRingHaiku.h.

#pragma once

#include <cstring>
#include <functional>
#include <utility>

struct TestPoint {
    static inline thread_local const char* name = nullptr;
    static inline thread_local std::function<void()> action;

    /** @brief Runs the action the next time this thread comes to the point of that name. */
    static void at(const char* point, std::function<void()> then)
    {
        name = point;
        action = std::move(then);
    }

    static void reached(const char* point)
    {
        if (!name || std::strcmp(name, point))
            return;
        name = nullptr;
        std::exchange(action, nullptr)();
    }
};

#define AUDIO_TEST_POINT(name) TestPoint::reached(name)
