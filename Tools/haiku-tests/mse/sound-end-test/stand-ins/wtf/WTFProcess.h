/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once
#include <atomic>

inline std::atomic<void (*)()> callBeforeProcessEnds { nullptr };
namespace WTF {
inline void setCallBeforeProcessEnds(void (*call)()) { callBeforeProcessEnds = call; }
}
