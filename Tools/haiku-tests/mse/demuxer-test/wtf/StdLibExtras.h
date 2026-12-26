/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Stand-in for the two helpers MediaSourceDemuxerHaiku.cpp takes from WTF's StdLibExtras.h, so that it builds on
// the host without WTF. Same semantics as WTF's (minus its static assertions).

#pragma once

#include <cstring>
#include <span>
#include <type_traits>

namespace WTF {

template<typename T>
constexpr std::remove_reference_t<T>&& move(T&& value)
{
    return static_cast<std::remove_reference_t<T>&&>(value);
}

template<typename T, std::size_t TExtent, typename U, std::size_t UExtent>
void memcpySpan(std::span<T, TExtent> destination, std::span<U, UExtent> source)
{
    if (destination.size() < source.size())
        __builtin_trap();
    if (!source.empty())
        std::memcpy(destination.data(), source.data(), source.size_bytes());
}

} // namespace WTF

using WTF::memcpySpan;
