/*
 * Copyright (C) 2026 RenkuOS contributors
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHORS BE LIABLE
 * FOR ANY DAMAGES ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE.
 */

#pragma once

// Software blend modes for the Haiku port: app_server has no multiply, screen, overlay, ...
// Pure math with no WebKit or Haiku dependencies, so Tools/haiku-tests/gfx2/blendtest.cpp can test it.
// Formulas: W3C Compositing and Blending Level 1, sections 5.3 (blend modes) and 9.1.4 (source-over).

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace WebCore {
namespace SoftwareBlend {

enum class Mode { Multiply, Screen, Overlay, Darken, Lighten, ColorDodge, ColorBurn, HardLight, SoftLight, Difference, Exclusion, Hue, Saturation, Color, Luminosity };

/// @brief Separable blend B(Cb, Cs) of one channel in [0, 1].
inline float separable(Mode mode, float cb, float cs)
{
    switch (mode) {
    case Mode::Multiply: return cb * cs;
    case Mode::Screen: return cb + cs - cb * cs;
    case Mode::Overlay: return cb <= 0.5f ? cs * 2 * cb : cs + (2 * cb - 1) - cs * (2 * cb - 1); // hard-light with Cb, Cs swapped
    case Mode::Darken: return std::min(cb, cs);
    case Mode::Lighten: return std::max(cb, cs);
    case Mode::ColorDodge: return cb <= 0 ? 0 : (cs >= 1 ? 1 : std::min(1.0f, cb / (1 - cs)));
    case Mode::ColorBurn: return cb >= 1 ? 1 : (cs <= 0 ? 0 : 1 - std::min(1.0f, (1 - cb) / cs));
    case Mode::HardLight: return cs <= 0.5f ? cb * 2 * cs : cb + (2 * cs - 1) - cb * (2 * cs - 1);
    case Mode::SoftLight: {
        if (cs <= 0.5f)
            return cb - (1 - 2 * cs) * cb * (1 - cb);
        float d = cb <= 0.25f ? ((16 * cb - 12) * cb + 4) * cb : std::sqrt(cb);
        return cb + (2 * cs - 1) * (d - cb);
    }
    case Mode::Difference: return std::fabs(cb - cs);
    case Mode::Exclusion: return cb + cs - 2 * cb * cs;
    default: return cs;
    }
}

inline float lum(const float c[3]) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }

inline void setLum(float c[3], float l)
{
    float d = l - lum(c);
    for (int i = 0; i < 3; ++i)
        c[i] += d;
    // ClipColor
    l = lum(c);
    float n = std::min({ c[0], c[1], c[2] });
    float x = std::max({ c[0], c[1], c[2] });
    for (int i = 0; i < 3; ++i) {
        if (n < 0)
            c[i] = l + (c[i] - l) * l / (l - n);
        if (x > 1)
            c[i] = l + (c[i] - l) * (1 - l) / (x - l);
    }
}

inline float sat(const float c[3]) { return std::max({ c[0], c[1], c[2] }) - std::min({ c[0], c[1], c[2] }); }

inline void setSat(float c[3], float s)
{
    int mx = 0, mn = 0;
    for (int i = 1; i < 3; ++i) {
        if (c[i] > c[mx])
            mx = i;
        if (c[i] < c[mn])
            mn = i;
    }
    if (mx == mn) {
        c[0] = c[1] = c[2] = 0;
        return;
    }
    int mid = 3 - mx - mn;
    c[mid] = (c[mid] - c[mn]) * s / (c[mx] - c[mn]);
    c[mx] = s;
    c[mn] = 0;
}

/// @brief B(Cb, Cs) for all three channels; cb and cs are RGB in [0, 1], result goes to out.
inline void blend(Mode mode, const float cb[3], const float cs[3], float out[3])
{
    switch (mode) {
    case Mode::Hue:
        std::copy(cs, cs + 3, out);
        setSat(out, sat(cb));
        setLum(out, lum(cb));
        return;
    case Mode::Saturation:
        std::copy(cb, cb + 3, out);
        setSat(out, sat(cs));
        setLum(out, lum(cb));
        return;
    case Mode::Color:
        std::copy(cs, cs + 3, out);
        setLum(out, lum(cb));
        return;
    case Mode::Luminosity:
        std::copy(cb, cb + 3, out);
        setLum(out, lum(cs));
        return;
    default:
        for (int i = 0; i < 3; ++i)
            out[i] = separable(mode, cb[i], cs[i]);
    }
}

/// @brief Blends straight-alpha source pixel s onto straight-alpha backdrop d in place, source-over.
/// Pixels are B_RGBA32 bytes (B, G, R, A). opacity scales the source alpha. With backdropHasAlpha
/// false (B_RGB32) the backdrop is opaque and the result alpha stays 255.
inline void blendPixel(Mode mode, const uint8_t s[4], uint8_t d[4], float opacity, bool backdropHasAlpha)
{
    float as = s[3] / 255.0f * opacity;
    if (as <= 0)
        return;
    float ab = backdropHasAlpha ? d[3] / 255.0f : 1.0f;
    float cs[3] = { s[2] / 255.0f, s[1] / 255.0f, s[0] / 255.0f };
    float cb[3] = { d[2] / 255.0f, d[1] / 255.0f, d[0] / 255.0f };
    float b[3];
    blend(mode, cb, cs, b);
    float ao = as + ab * (1 - as);
    for (int i = 0; i < 3; ++i) {
        float mixed = (1 - ab) * cs[i] + ab * std::clamp(b[i], 0.0f, 1.0f);
        float co = as * mixed + (1 - as) * ab * cb[i];
        d[2 - i] = static_cast<uint8_t>(std::lround(std::clamp(co / ao, 0.0f, 1.0f) * 255));
    }
    d[3] = backdropHasAlpha ? static_cast<uint8_t>(std::lround(ao * 255)) : 255;
}

} // namespace SoftwareBlend
} // namespace WebCore
