/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Runs on Haiku. Compares, pixel by pixel, a bitmap drawn under a view's transform with one drawn after
// WebCore::drawVideoBitmap(), in the states WebKit makes: nested transforms, clips, partial repaints, masks.
// Build, here in Tools/haiku-tests/mse/paint-test:
// clang++ -std=c++20 -DENABLE_MEDIA_SOURCE=1 '-DENABLE(X)=ENABLE_##X' -I../../../../Source/WebCore/platform/graphics/haiku PaintTest.cpp -lbe

#include "VideoBitmapDrawingHaiku.h"
#include <Application.h>
#include <Bitmap.h>
#include <Region.h>
#include <Shape.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace {

constexpr int width = 420, height = 320;
int failures = 0;
rgb_color background = { 10, 250, 90, 255 };

enum class Pattern { Noise, Gradient, Edges };

/** Noise shows every wrong pixel; a gradient how far scaling is off; edges where they are. */
BBitmap* makeSource(int w, int h, Pattern pattern)
{
    auto* bitmap = new BBitmap(BRect(0, 0, w - 1, h - 1), 0, B_RGB32, ((w * 4 + 63) & ~63) + 64); // as the player's
    uint32_t random = 1;
    for (int y = 0; y < h; y++) {
        auto* pixel = static_cast<uint8_t*>(bitmap->Bits()) + y * bitmap->BytesPerRow();
        for (int x = 0; x < w; x++, pixel += 4) {
            random = random * 1664525 + 1013904223;
            uint8_t values[3] = { uint8_t(random >> 24), uint8_t(random >> 16), uint8_t(random >> 8) };
            if (pattern == Pattern::Gradient) {
                values[0] = 20 + x * 200 / w;
                values[1] = 20 + y * 200 / h;
                values[2] = 220 - x * 200 / w;
            } else if (pattern == Pattern::Edges)
                values[0] = values[1] = values[2] = x < 2 || y < 2 || x >= w - 2 || y >= h - 2 ? 0 : 200;
            memcpy(pixel, values, 3);
            pixel[3] = 255;
        }
    }
    return bitmap;
}

using Setup = std::function<void(BView&)>;

struct Result {
    std::vector<uint8_t> pixels;
    bool isUndone { false };
};

Result paint(BBitmap& source, BRect rect, const Setup& setup, bool isNew, const std::vector<BRect>& repaints = { })
{
    BBitmap target(BRect(0, 0, width - 1, height - 1), B_RGBA32, true);
    auto* view = new BView(target.Bounds(), "", 0, 0);
    target.AddChild(view);
    target.Lock();
    view->Sync();
    for (int32 i = 0; i < target.BitsLength(); i += 4) {
        const uint8_t pixel[4] = { background.blue, background.green, background.red, background.alpha };
        memcpy(static_cast<uint8_t*>(target.Bits()) + i, pixel, 4);
    }
    Result result;
    auto once = [&](const BRect* repaint) {
        view->PushState();
        if (repaint)
            view->ClipToRect(*repaint);
        view->SetDrawingMode(B_OP_ALPHA);
        view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
        setup(*view);
        const BAffineTransform before = view->Transform();
        if (isNew) {
            view->PushState();
            result.isUndone = !!WebCore::undoTransformForBitmap(*view, rect);
            if (result.isUndone)
                view->PopState();
            view->PopState();
            WebCore::drawVideoBitmap(*view, source, rect); // What the player does.
        } else {
            view->PushState();
            view->SetDrawingMode(B_OP_COPY);
            view->DrawBitmap(&source, source.Bounds(), rect, B_FILTER_BITMAP_BILINEAR);
            view->PopState();
        }
        // What is drawn next is where it was.
        if (view->Transform() != before || view->DrawingMode() != B_OP_ALPHA)
            failures++, printf("FAIL: the view's state is not restored\n");
        source_alpha sourceAlpha;
        alpha_function function;
        view->GetBlendingMode(&sourceAlpha, &function);
        if (sourceAlpha != B_PIXEL_ALPHA || function != B_ALPHA_COMPOSITE)
            failures++, printf("FAIL: the blending mode is not restored\n");
        view->SetHighColor(255, 255, 0);
        view->FillRect(BRect(rect.left + 5, rect.top + 5, rect.left + 9, rect.top + 9));
        while (view->TransformTo(B_VIEW_COORDINATES) != BAffineTransform())
            view->PopState();
        view->PopState();
    };
    if (repaints.empty())
        once(nullptr);
    for (auto& repaint : repaints)
        once(&repaint);
    view->Sync();
    result.pixels.assign(static_cast<uint8_t*>(target.Bits()), static_cast<uint8_t*>(target.Bits()) + target.BitsLength());
    target.Unlock();
    return result;
}

/** @param tolerance largest difference of a channel; @param expectUndone whether the new path should be taken. */
void compare(const std::string& name, const Result& a, const Result& b, int tolerance, int expectUndone)
{
    int most = 0, count = 0, left = width, top = height, right = -1, bottom = -1;
    for (size_t i = 0; i < a.pixels.size(); i++) {
        int difference = std::abs(a.pixels[i] - b.pixels[i]);
        most = std::max(most, difference);
        if (difference > tolerance) {
            count++;
            int x = i / 4 % width, y = i / 4 / width;
            left = std::min(left, x), top = std::min(top, y), right = std::max(right, x), bottom = std::max(bottom, y);
        }
    }
    bool isRight = !count && (b.isUndone == !!expectUndone);
    failures += !isRight;
    printf("%s: %s: largest difference %d, allowed %d; transform %s", isRight ? "PASS" : "FAIL", name.c_str(), most, tolerance, b.isUndone ? "undone" : "kept");
    if (count)
        printf("; %d channels beyond it, in %d,%d-%d,%d", count, left, top, right, bottom);
    printf("\n");
}

void transform(BView& view, double tx, double ty, double sx = 1, double sy = 1)
{
    BAffineTransform t;
    t.sx = sx;
    t.sy = sy;
    t.tx = tx;
    t.ty = ty;
    view.PushState();
    view.SetTransform(t);
}

/** As border-radius does. */
void clipRounded(BView& v)
{
    BShape shape;
    shape.MoveTo(BPoint(60, 20));
    shape.LineTo(BPoint(160, 20));
    BPoint a[3] = { BPoint(177, 20), BPoint(190, 33), BPoint(190, 50) };
    shape.BezierTo(a);
    shape.LineTo(BPoint(190, 110));
    BPoint b[3] = { BPoint(190, 127), BPoint(177, 140), BPoint(160, 140) };
    shape.BezierTo(b);
    shape.LineTo(BPoint(60, 140));
    BPoint c[3] = { BPoint(43, 140), BPoint(30, 127), BPoint(30, 110) };
    shape.BezierTo(c);
    shape.LineTo(BPoint(30, 50));
    BPoint d[3] = { BPoint(30, 33), BPoint(43, 20), BPoint(60, 20) };
    shape.BezierTo(d);
    shape.Close();
    v.ClipToShape(&shape);
}

void run()
{
    BBitmap* noise = makeSource(160, 120, Pattern::Noise);
    BBitmap* gradient = makeSource(160, 120, Pattern::Gradient);
    BBitmap* edges = makeSource(160, 120, Pattern::Edges);
    const BRect same(30, 20, 189, 139);

    auto both = [](const std::string& name, BBitmap& source, BRect rect, const Setup& setup, int tolerance, int expectUndone) {
        compare(name, paint(source, rect, setup, false), paint(source, rect, setup, true), tolerance, expectUndone);
    };

    // Unscaled: exactly the same pixels, whatever the state.
    struct Case {
        const char* name;
        Setup setup;
        int expectUndone;
    };
    const Case cases[] = {
        { "moved", [](BView& v) { transform(v, 13, 7); }, 1 },
        { "moved in nested states", [](BView& v) { transform(v, 40, 30); transform(v, -17, 5); transform(v, 0, -11); }, 1 },
        { "partly out of view", [](BView& v) { transform(v, -90, -60); }, 1 },
        { "partly out at the other side", [](BView& v) { transform(v, 330, 250); }, 1 },
        { "clipped by a rect before the transform", [](BView& v) { v.ClipToRect(BRect(60, 50, 150, 110)); transform(v, 13, 7); }, 1 },
        { "clipped by rects between transforms", [](BView& v) { transform(v, 20, 20); v.ClipToRect(BRect(20, 20, 150, 100)); transform(v, 0, -35); v.ClipToRect(BRect(40, 60, 300, 300)); }, 1 },
        { "clipped by a rounded shape", [](BView& v) {
            transform(v, 13, 7);
            clipRounded(v);
        }, 1 },
        { "moved by fractions", [](BView& v) { transform(v, 13.4, 7.5); }, 0 },
        { "moved by fractions that add up", [](BView& v) { transform(v, 13.25, 7.5); transform(v, 0.75, 0.5); }, 1 },
        { "rotated", [](BView& v) { v.PushState(); BAffineTransform t; t.RotateBy(BPoint(100, 80), 0.3); v.SetTransform(t); }, 0 },
        { "rotated by 180 degrees", [](BView& v) { v.PushState(); BAffineTransform t; t.sx = t.sy = -1; t.tx = 250; t.ty = 200; v.SetTransform(t); }, 0 },
        { "mirrored", [](BView& v) { transform(v, 250, 7, -1, 1); }, 0 },
        { "sheared", [](BView& v) { v.PushState(); BAffineTransform t; t.shx = 0.2; v.SetTransform(t); }, 0 },
        { "not transformed", [](BView&) { }, 0 },
    };
    // (With a mask, app_server blends the pixels it covers in part by another formula, which may round differently.)
    for (auto& one : cases)
        both(std::string("unscaled, ") + one.name, *noise, same, one.setup, strstr(one.name, "shape") ? 1 : 0, one.expectUndone);

    both("gradient scaled, clipped by a rounded shape", *gradient, BRect(10, 10, 229, 174), [](BView& v) { transform(v, 13, 7); clipRounded(v); }, 3, 1);

    // Places at fractions of a pixel: rounded as before, also below zero and for halves, and while scrolling.
    for (float left : { 30.5f, 30.49f, -20.5f, -0.5f, 0.5f }) {
        for (int scroll : { 13, -41 }) {
            BRect rect(left, left + 3, left + 159, left + 3 + 119);
            both("unscaled at " + std::to_string(left) + " moved by " + std::to_string(scroll), *noise, rect, [&](BView& v) { transform(v, 100, scroll); }, 0, 1);
        }
    }

    // Scaled. The two bilinear filters sample at different places: one maps pixel centres, the fast one the first and last
    // pixel onto each other. That is at most half a source pixel per step of the scale, so on a gradient of less than 2
    // levels a pixel, 3 levels with rounding. The covered pixels are the same: tested with the clear edges below.
    struct Size {
        const char* name;
        BRect rect;
        double sx, sy;
        int expectUndone;
    };
    const Size sizes[] = {
        { "up to 320x240 by the box", BRect(10, 10, 329, 249), 1, 1, 1 },
        { "up to 251x173 by the box", BRect(10, 10, 260, 182), 1, 1, 1 },
        { "down to 107x80 by the box", BRect(10, 10, 116, 89), 1, 1, 1 },
        { "down to 80x60 by the box", BRect(10, 10, 89, 69), 1, 1, 1 },
        { "up 1.5 times by the transform", BRect(10, 10, 169, 129), 1.5, 1.5, 1 },
        { "down to half by the transform", BRect(10, 10, 169, 129), 0.5, 0.5, 1 },
        { "up 1.125 times by the transform", BRect(8, 0, 167, 119), 1.125, 1.125, 1 },
        { "down to 0.55 by the transform", BRect(20, 20, 179, 139), 0.55, 0.55, 1 },
        { "up 1.3 times by the transform, edges between pixels", BRect(11, 11, 163, 128), 1.3, 1.3, 0 },
    };
    for (auto& size : sizes) {
        Setup setup = [&](BView& v) { transform(v, 13, 7, size.sx, size.sy); };
        both(std::string("gradient scaled ") + size.name, *gradient, size.rect, setup, 3, size.expectUndone);
        // Where the picture begins and ends: compare "is it background".
        auto isPicture = [](Result result) {
            for (size_t i = 0; i < result.pixels.size(); i += 4) {
                bool isBackground = result.pixels[i] == background.blue && result.pixels[i + 1] == background.green && result.pixels[i + 2] == background.red && result.pixels[i + 3] == background.alpha;
                memset(&result.pixels[i], isBackground ? 0 : 255, 4);
            }
            return result;
        };
        compare(std::string("covered pixels, scaled ") + size.name, isPicture(paint(*edges, size.rect, setup, false)), isPicture(paint(*edges, size.rect, setup, true)), 0, size.expectUndone);

        // Every offset is treated the same.
        int undone = 0;
        for (int offset = 0; offset < 200; offset++) {
            BBitmap target(BRect(0, 0, 9, 9), B_RGBA32, true);
            auto* view = new BView(target.Bounds(), "", 0, 0);
            target.AddChild(view);
            target.Lock();
            transform(*view, -37 * offset, 53 * offset);
            transform(*view, 13, 7, size.sx, size.sy);
            view->PushState();
            undone += !!WebCore::undoTransformForBitmap(*view, size.rect);
            target.Unlock();
        }
        bool isSame = undone == size.expectUndone * 200;
        failures += !isSame;
        printf("%s: at 200 offsets, scaled %s: undone %d times\n", isSame ? "PASS" : "FAIL", size.name, undone);

        // Painted in pieces, as a page is when something moves over the video: no seams, the same as at once. Either scaler may
        // round a level differently depending on where it starts.
        std::vector<BRect> pieces;
        for (int y = 0; y < height; y += 37) {
            for (int x = 0; x < width; x += 53)
                pieces.push_back(BRect(x, y, x + 52, y + 36));
        }
        compare(std::string("in pieces and at once, scaled ") + size.name, paint(*noise, size.rect, setup, true), paint(*noise, size.rect, setup, true, pieces), 1, size.expectUndone);
    }
}

} // namespace

int main()
{
    BApplication application("application/x-vnd.RenkuOS-mse-paint-test");
    run();
    // In a canvas or a layer: what the video does not cover is transparent, and the video is not.
    background = { 0, 0, 0, 0 };
    printf("== on transparent ground\n");
    run();
    printf("%s: %d failures\n", failures ? "FAILED" : "PASSED", failures);
    return !!failures;
}
