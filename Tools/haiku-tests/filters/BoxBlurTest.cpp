/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 */

// BoxBlur.h against the plain way of FEGaussianBlurSoftwareApplier::boxBlur(), which is copied here: are the bytes the same, and how fast is it?
// c++ -std=c++20 -O2 -I../../../Source/WebCore/platform/graphics/filters/software BoxBlurTest.cpp -o /tmp/BoxBlurTest && /tmp/BoxBlurTest

#include "BoxBlur.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>
using Bytes = std::vector<uint8_t>;
static void position(int i, unsigned& radius, int& left, int& right)
{
    switch (i) {
    case 0: if (!(radius % 2)) { left = radius / 2 - 1; right = radius - left; } else { left = radius / 2; right = radius - left; } break;
    case 1: if (!(radius % 2)) { left++; right--; } break;
    case 2: if (!(radius % 2)) { right++; radius++; } break;
    }
}
__attribute__((noinline)) static void oldPass(std::span<const uint8_t> src, std::span<uint8_t> dst, unsigned dx, int dxLeft, int dxRight, int stride, int strideLine, int width, int height)
{
    const int most = std::min(dxRight, width);
    for (int y = 0; y < height; ++y) {
        int line = y * strideLine, r = 0, g = 0, b = 0, a = 0;
        for (int i = 0; i < most; ++i) { auto s = src.subspan(line + i * stride); r += s[0]; g += s[1]; b += s[2]; a += s[3]; }
        for (int x = 0; x < width; ++x) {
            unsigned at = line + x * stride; auto d = dst.subspan(at);
            d[0] = r / dx; d[1] = g / dx; d[2] = b / dx; d[3] = a / dx;
            if (x >= dxLeft) { auto s = src.subspan(at - dxLeft * stride); r -= s[0]; g -= s[1]; b -= s[2]; a -= s[3]; }
            if (x + dxRight < width) { auto s = src.subspan(at + dxRight * stride); r += s[0]; g += s[1]; b += s[2]; a += s[3]; }
        }
    }
}
static Bytes blur(Bytes in, int w, int h, unsigned kx, unsigned ky, bool isNew)
{
    Bytes tmp(in.size()); Bytes *from = &in, *to = &tmp; int l = 0, r = 0, u = 0, d = 0;
    for (int i = 0; i < 3; i++) {
        if (kx) { position(i, kx, l, r); if (isNew) WebCore::boxBlurRows(*from, *to, kx, l, r, w, h); else oldPass(*from, *to, kx, l, r, 4, w * 4, w, h); std::swap(from, to); }
        if (ky) { position(i, ky, u, d); if (isNew) WebCore::boxBlurColumns(*from, *to, ky, u, d, w, h); else oldPass(*from, *to, ky, u, d, w * 4, 4, h, w); std::swap(from, to); }
    }
    return *from;
}
int main()
{
    int cases = 0, bad = 0; srand(1);
    for (int n = 0; n < 3000; n++) {
        int w = 1 + rand() % 90, h = 1 + rand() % 90; unsigned kx = rand() % 60, ky = rand() % 60; if (n % 10 == 0) kx = 2 + rand() % 499, ky = 2 + rand() % 499; if (kx == 1) kx = 0; if (ky == 1) ky = 0; // 0: not in this direction
        Bytes in(w * h * 4); int kind = n % 3; for (auto& b : in) b = kind == 0 ? rand() : kind == 1 ? 255 : (rand() % 20 ? 0 : 255);
        cases++; bad += blur(in, w, h, kx, ky, false) != blur(in, w, h, kx, ky, true);
    }
    int wrong = 0; for (unsigned d = 2; d <= 512; d++) { const WebCore::BoxBlurDivider divide(d); for (uint32_t s = 0; s <= 255 * d; s++) wrong += divide(s) != s / d; }
    printf("%d pictures, %d different; every quotient up to 512: %d wrong\n", cases, bad, wrong);
    for (auto [w, h, k] : { std::tuple { 152, 25, 19 }, { 152, 152, 19 }, { 263, 152, 19 }, { 1384, 819, 28 } }) {
        Bytes in(w * h * 4); for (auto& b : in) b = rand(); double t[2];
        for (int v = 0; v < 2; v++) { double best = 1e9; for (int i = 0; i < (w > 1000 ? 5 : 200); i++) { auto s = std::chrono::steady_clock::now(); auto o = blur(in, w, h, k, k, v); best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s).count()); if (o.empty()) return 1; } t[v] = best; }
        printf("%4d x %3d, kernel %d: %.3f ms now, %.3f ms new, %.1f times\n", w, h, k, t[0], t[1], t[0] / t[1]);
    }
    return bad || wrong;
}
