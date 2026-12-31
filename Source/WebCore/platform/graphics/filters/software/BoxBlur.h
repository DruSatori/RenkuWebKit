/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace WebCore {

// One pass of a box blur over RGBA pixels without gaps between the rows. What is outside of the picture counts as transparent black.
// A pixel becomes the mean, rounded down, of the kernelSize pixels from `before` pixels before it to `after` - 1 behind it.
//
// Only the C++ standard library, so that Tools/haiku-tests/filters/BoxBlurTest.cpp can compare them with the plain way.

// Divides sums of up to kernelSize bytes, exactly: the inverse is too large by less than 1 / 2^32, which for sums below
// 256 * kernelSize adds less than 1 / kernelSize to the quotient as long as 256 * kernelSize^2 <= 2^32: up to 4096.
// FEGaussianBlur has kernels of 2 to 501. In 32 bits, for which a kernel of 1 is too small, compilers can do four or more at once.
class BoxBlurDivider {
public:
    explicit BoxBlurDivider(unsigned kernelSize)
        : m_inverse(static_cast<uint32_t>((uint64_t { 1 } << 32) / kernelSize + 1))
    {
    }

    uint8_t operator()(uint32_t sum) const { return (static_cast<uint64_t>(sum) * m_inverse) >> 32; }

private:
    uint32_t m_inverse;
};

inline void boxBlurRows(std::span<const uint8_t> source, std::span<uint8_t> destination, unsigned kernelSize, int before, int after, int width, int height)
{
    const BoxBlurDivider divide(kernelSize);
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    for (int y = 0; y < height; ++y) {
        auto from = source.subspan(y * rowBytes, rowBytes);
        auto to = destination.subspan(y * rowBytes, rowBytes);
        uint32_t sums[4] = { };
        auto add = [&](int x) {
            auto pixel = from.subspan(x * 4).first<4>();
            for (int channel = 0; channel < 4; ++channel)
                sums[channel] += pixel[channel];
        };
        auto subtract = [&](int x) {
            auto pixel = from.subspan(x * 4).first<4>();
            for (int channel = 0; channel < 4; ++channel)
                sums[channel] -= pixel[channel];
        };
        for (int x = 0; x < std::min(after, width); ++x)
            add(x);
        for (int x = 0; x < width; ++x) {
            auto pixel = to.subspan(x * 4).first<4>();
            for (int channel = 0; channel < 4; ++channel)
                pixel[channel] = divide(sums[channel]);
            if (x >= before)
                subtract(x - before);
            if (x + after < width)
                add(x + after);
        }
    }
}

// All columns at once, row by row: that is the order of the memory, and the inner loops have nothing that depends on the byte before.
inline void boxBlurColumns(std::span<const uint8_t> source, std::span<uint8_t> destination, unsigned kernelSize, int before, int after, int width, int height)
{
    const BoxBlurDivider divide(kernelSize);
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    std::vector<uint32_t> sums(rowBytes);
    // Algorithms, as the check of each index in a loop would keep it from being vectorized.
    auto add = [&](int y) {
        auto row = source.subspan(y * rowBytes, rowBytes);
        std::transform(row.begin(), row.end(), sums.begin(), sums.begin(), [](uint32_t byte, uint32_t sum) { return sum + byte; });
    };
    auto subtract = [&](int y) {
        auto row = source.subspan(y * rowBytes, rowBytes);
        std::transform(row.begin(), row.end(), sums.begin(), sums.begin(), [](uint32_t byte, uint32_t sum) { return sum - byte; });
    };
    for (int y = 0; y < std::min(after, height); ++y)
        add(y);
    for (int y = 0; y < height; ++y) {
        std::transform(sums.begin(), sums.end(), destination.subspan(y * rowBytes, rowBytes).begin(), divide);
        if (y >= before)
            subtract(y - before);
        if (y + after < height)
            add(y + after);
    }
}

} // namespace WebCore
