// Copyright (c) 2026 Dru Satori @ Druware Software Designs
// SPDX-License-Identifier: MIT
// License text: RENKU-LICENSE.md at the repository root.

// Self-check for Source/WebCore/platform/graphics/haiku/SoftwareBlendHaiku.h.
// c++ -std=c++20 -I Source/WebCore/platform/graphics/haiku Tools/haiku-tests/gfx2/blendtest.cpp -o /tmp/blendtest && /tmp/blendtest
#include "SoftwareBlendHaiku.h"
#include <cstdio>
#include <cstdlib>

using namespace WebCore::SoftwareBlend;
static int failures;

// Blends source RGBA (straight) onto backdrop RGBA and compares with the expected RGBA (+-1).
static void check(const char* name, Mode mode, const uint8_t s[4], const uint8_t b[4], const uint8_t want[4], float opacity = 1, bool alpha = true)
{
    // pixels are stored B, G, R, A
    uint8_t sp[4] = { s[2], s[1], s[0], s[3] }, dp[4] = { b[2], b[1], b[0], b[3] };
    blendPixel(mode, sp, dp, opacity, alpha);
    uint8_t got[4] = { dp[2], dp[1], dp[0], dp[3] };
    for (int i = 0; i < 4; ++i) {
        if (std::abs(got[i] - want[i]) > 1) {
            printf("FAIL %s: got %d,%d,%d,%d want %d,%d,%d,%d\n", name, got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
            ++failures;
            return;
        }
    }
    printf("ok   %s\n", name);
}

int main()
{
    const uint8_t orange[4] = { 255, 136, 0, 255 }, blue[4] = { 0, 0, 255, 255 }, yellow[4] = { 255, 255, 0, 255 };
    const uint8_t grey[4] = { 128, 128, 128, 255 }, clear[4] = { 0, 0, 0, 0 };
    check("multiply orange/blue", Mode::Multiply, orange, blue, (const uint8_t[4]) { 0, 0, 0, 255 });
    check("multiply orange/yellow", Mode::Multiply, orange, yellow, (const uint8_t[4]) { 255, 136, 0, 255 });
    check("screen orange/blue", Mode::Screen, orange, blue, (const uint8_t[4]) { 255, 136, 255, 255 });
    check("darken orange/blue", Mode::Darken, orange, blue, (const uint8_t[4]) { 0, 0, 0, 255 });
    check("lighten orange/blue", Mode::Lighten, orange, blue, (const uint8_t[4]) { 255, 136, 255, 255 });
    check("difference orange/blue", Mode::Difference, orange, blue, (const uint8_t[4]) { 255, 136, 255, 255 });
    check("difference orange/yellow", Mode::Difference, orange, yellow, (const uint8_t[4]) { 0, 119, 0, 255 });
    check("exclusion grey/grey", Mode::Exclusion, grey, grey, (const uint8_t[4]) { 128, 128, 128, 255 });
    check("overlay orange/grey", Mode::Overlay, orange, grey, (const uint8_t[4]) { 255, 137, 1, 255 });
    check("hard-light grey/orange", Mode::HardLight, grey, orange, (const uint8_t[4]) { 255, 137, 1, 255 });
    check("color-dodge grey/grey", Mode::ColorDodge, grey, grey, (const uint8_t[4]) { 255, 255, 255, 255 });
    check("color-burn grey/grey", Mode::ColorBurn, grey, grey, (const uint8_t[4]) { 1, 1, 1, 255 });
    check("soft-light orange/grey", Mode::SoftLight, orange, grey, (const uint8_t[4]) { 181, 132, 64, 255 });
    check("luminosity grey/blue", Mode::Luminosity, grey, blue, (const uint8_t[4]) { 112, 112, 255, 255 });
    check("color yellow/grey", Mode::Color, yellow, grey, (const uint8_t[4]) { 145, 145, 0, 255 });
    check("multiply on clear backdrop = source", Mode::Multiply, orange, clear, orange);
    check("multiply half opacity", Mode::Multiply, orange, yellow, (const uint8_t[4]) { 255, 196, 0, 255 }, 0.5f);
    check("transparent source keeps backdrop", Mode::Multiply, clear, blue, blue);
    check("rgb32 backdrop stays opaque", Mode::Screen, orange, blue, (const uint8_t[4]) { 255, 136, 255, 255 }, 1, false);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
