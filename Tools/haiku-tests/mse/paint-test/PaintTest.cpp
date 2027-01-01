/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Runs on Haiku. Compares, pixel by pixel, a bitmap drawn under a view's transform with one drawn after
// WebCore::drawVideoBitmap(), in the states WebKit makes: nested transforms, clips, partial repaints, masks.
// Build, here in Tools/haiku-tests/mse/paint-test:
// clang++ -std=c++20 -DENABLE_MEDIA_SOURCE=1 '-DENABLE(X)=ENABLE_##X' -I../../../../Source/WebCore/platform/graphics/haiku PaintTest.cpp -lbe

#include "RoundedClipDrawingHaiku.h"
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

// Rounded clips: RoundedClipPainterHaiku against the usual way, which has all of the bitmap go through app_server's mask.

struct RoundedCase {
    std::string name;
    BRect rect;
    std::vector<WebCore::RoundedClipHaiku> clips; // In view pixels.
    bool isSplit { true };
    std::vector<BRect> repaints { };
    double tx { 0 };
    double ty { 0 };
    double zoom { 1 }; // rect is before this and tx, ty.
    std::function<void(BView&)> more { }; // Other clips.
};

/** As WebCore's PathHaiku::add(PathRoundedRect). */
void clipTo(BView& view, const WebCore::RoundedClipHaiku& c, double tx, double ty, double zoom)
{
    auto at = [&](double x, double y) { return BPoint((x - tx) / zoom, (y - ty) / zoom); };
    const double k = 1 - 0.5522847498;
    BShape shape;
    auto curve = [&](BPoint a, BPoint b, BPoint d) {
        BPoint points[3] = { a, b, d };
        shape.BezierTo(points);
    };
    shape.MoveTo(at(c.right - c.topRight.width, c.top));
    curve(at(c.right - k * c.topRight.width, c.top), at(c.right, c.top + k * c.topRight.height), at(c.right, c.top + c.topRight.height));
    shape.LineTo(at(c.right, c.bottom - c.bottomRight.height));
    curve(at(c.right, c.bottom - k * c.bottomRight.height), at(c.right - k * c.bottomRight.width, c.bottom), at(c.right - c.bottomRight.width, c.bottom));
    shape.LineTo(at(c.left + c.bottomLeft.width, c.bottom));
    curve(at(c.left + k * c.bottomLeft.width, c.bottom), at(c.left, c.bottom - k * c.bottomLeft.height), at(c.left, c.bottom - c.bottomLeft.height));
    shape.LineTo(at(c.left, c.top + c.topLeft.height));
    curve(at(c.left, c.top + k * c.topLeft.height), at(c.left + k * c.topLeft.width, c.top), at(c.left + c.topLeft.width, c.top));
    shape.Close();
    view.MovePenTo(B_ORIGIN);
    view.ClipToShape(&shape);
}

enum class Way { Masked, Split, ScaledFirst };

/**
 * ScaledFirst is the exact answer: the bitmap scaled by app_server's fast scaler, all of it and without a mask, and then drawn
 * through the mask unscaled.
 */
Result paintRounded(BBitmap& source, RoundedCase one, Way way)
{
    if (!one.tx && !one.ty) {
        // WebKit always has a transform, and only with one is an unscaled picture masked by drawVideoBitmap() as it should.
        one.tx = 5;
        one.ty = -3;
        one.rect.OffsetBy(-one.tx, -one.ty);
    }
    BBitmap target(BRect(0, 0, width - 1, height - 1), B_RGBA32, true);
    auto* masked = new BView(target.Bounds(), "", 0, 0);
    auto* plain = new BView(target.Bounds(), "", 0, 0);
    target.AddChild(masked);
    target.AddChild(plain);
    target.Lock();
    masked->Sync();
    for (int32 i = 0; i < target.BitsLength(); i += 4) {
        const uint8_t pixel[4] = { background.blue, background.green, background.red, background.alpha };
        memcpy(static_cast<uint8_t*>(target.Bits()) + i, pixel, 4);
    }
    static auto& painter = *new WebCore::RoundedClipPainterHaiku; // Its bitmap cannot be deleted after the BApplication.
    Result result;
    bool isFirst = true;
    auto once = [&](const BRect* repaint) {
        masked->PushState();
        if (repaint)
            masked->ClipToRect(*repaint);
        masked->SetDrawingMode(B_OP_ALPHA);
        masked->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
        transform(*masked, one.tx, one.ty, one.zoom, one.zoom);
        for (auto& clip : one.clips)
            clipTo(*masked, clip, one.tx, one.ty, one.zoom);
        const BAffineTransform before = masked->Transform();
        if (one.more) { // In view pixels.
            masked->SetTransform(BAffineTransform());
            one.more(*masked);
            masked->SetTransform(before);
        }
        if (way == Way::ScaledFirst) {
            const BRect place(std::round(one.rect.left * one.zoom + one.tx), std::round(one.rect.top * one.zoom + one.ty),
                std::round((one.rect.right + 1) * one.zoom + one.tx) - 1, std::round((one.rect.bottom + 1) * one.zoom + one.ty) - 1);
            BBitmap scaled(place.OffsetToCopy(B_ORIGIN), B_RGB32, true);
            auto* view = new BView(scaled.Bounds(), "", 0, 0);
            scaled.AddChild(view);
            scaled.Lock();
            view->SetDrawingMode(B_OP_COPY);
            view->DrawBitmap(&source, source.Bounds(), scaled.Bounds(), B_FILTER_BITMAP_BILINEAR);
            scaled.Unlock();
            for (int32 i = 3; i < scaled.BitsLength(); i += 4)
                static_cast<uint8_t*>(scaled.Bits())[i] = 255;
            masked->PushState();
            WebCore::undoTransformForBitmap(*masked, one.rect);
            masked->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            masked->DrawBitmap(&scaled, place.LeftTop());
            masked->PopState();
            masked->PopState();
        } else {
            // Of a piece that the clipping leaves nothing of, draw() has nothing to say. For all others it has to be the same.
            BRegion clipping;
            masked->GetClippingRegion(&clipping);
            const bool isDrawn = way == Way::Split && painter.draw(*masked, *plain, source, one.rect, one.clips);
            if (!isDrawn)
                WebCore::drawVideoBitmap(*masked, source, one.rect);
            if (clipping.CountRects()) {
                result.isUndone = isDrawn && (isFirst || result.isUndone);
                isFirst = false;
            } else if (isDrawn)
                failures++, printf("FAIL: %s: draw() says that it drew where nothing is to be drawn\n", one.name.c_str());
        }
        if (masked->Transform() != before || masked->DrawingMode() != B_OP_ALPHA || plain->DrawingMode() != B_OP_COPY || !plain->TransformTo(B_VIEW_COORDINATES).IsIdentity())
            failures++, printf("FAIL: %s: the views' state is not restored\n", one.name.c_str());
        masked->PopState();
        masked->PopState();
    };
    if (one.repaints.empty())
        once(nullptr);
    for (auto& repaint : one.repaints)
        once(&repaint);
    masked->Sync();
    result.pixels.assign(static_cast<uint8_t*>(target.Bits()), static_cast<uint8_t*>(target.Bits()) + target.BitsLength());
    target.Unlock();
    return result;
}

void runRounded()
{
    using Clip = WebCore::RoundedClipHaiku;
    BBitmap* noise = makeSource(160, 120, Pattern::Noise);
    BBitmap* gradient = makeSource(160, 120, Pattern::Gradient);
    auto even = [](double left, double top, double right, double bottom, double radius) {
        Clip::Corner c { radius, radius };
        return Clip { left, top, right, bottom, c, c, c, c };
    };
    const BRect same(30, 20, 189, 139), large(10, 10, 329, 249), odd(17, 23, 266, 163), small(30, 20, 109, 79);
    std::vector<BRect> pieces;
    for (int y = 0; y < height; y += 37) {
        for (int x = 0; x < width; x += 53)
            pieces.push_back(BRect(x, y, x + 52, y + 36));
    }
    std::vector<RoundedCase> cases {
        { "the clip is the box", same, { even(30, 20, 190, 140, 12) } },
        { "the clip is the box, scaled up", large, { even(10, 10, 330, 250, 12) } },
        { "the clip is the box, scaled to an odd size", odd, { even(17, 23, 267, 164, 12) } },
        { "the clip is the box, scaled down", small, { even(30, 20, 110, 80, 12) } },
        { "as YouTube's: the box ends within a pixel", large, { even(10, 10, 329.5, 249.844, 12) } },
        { "all edges within a pixel", odd, { even(17.25, 23.4, 266.6, 163.3, 9.7) } },
        { "different corners", large, { { 10, 10, 330, 250, { 5, 5 }, { 40, 40 }, { 0, 0 }, { 23.5, 23.5 } } } },
        { "elliptical corners", large, { { 10, 10, 330, 250, { 60, 12 }, { 9, 50 }, { 30, 20 }, { 14.5, 33.3 } } } },
        { "no corners, edges within a pixel", large, { even(10.3, 10.6, 329.2, 249.1, 0) } },
        { "corners that meet: half the box", BRect(20, 20, 119, 99), { even(20, 20, 120, 100, 40) } },
        { "a circle", BRect(20, 20, 99, 99), { even(20, 20, 100, 100, 40) } },
        { "the clip is larger", odd, { even(5, 5, 300, 200, 20) } },
        { "the clip is larger, and the box reaches into two corners", odd, { even(10, 15, 300, 170, 40) } },
        { "the clip is smaller", large, { even(60.5, 50.5, 200.25, 180.75, 15) } },
        { "the clip is beside", odd, { even(150, 100, 380, 300, 25) } },
        { "the clip misses the box", odd, { even(300, 200, 400, 300, 25) } },
        { "two clips in each other", large, { even(10, 10, 330, 250, 30), even(20, 14, 320, 246, 12) } },
        { "two clips that cross", large, { even(0, 40, 200, 300, 25), even(100, 0, 400, 220, 18) } },
        { "three clips", large, { even(10, 10, 330, 250, 20), even(10.5, 12, 328, 249.5, 12), even(0, 0, 300, 240, 35) } },
        { "moved, partly out of view", large, { even(-60, -40, 260, 200, 12) }, true, { }, -70, -50 },
        { "moved, out at the other side", large, { even(210, 160, 530, 400, 12) }, true, { }, 200, 150 },
        { "zoomed 1.5 times", BRect(10, 10, 169, 129), { even(28, 22, 268, 202, 18) }, true, { }, 13, 7, 1.5 },
        { "zoomed 1.25 times, box ends within a pixel", BRect(8, 8, 167, 127), { even(23, 17, 222.4, 166.7, 15) }, true, { }, 13, 7, 1.25 },
        { "zoomed to a half", BRect(10, 10, 169, 129), { even(18, 12, 98, 72, 6) }, true, { }, 13, 7, 0.5 },
        { "zoomed 1.3 times, the picture itself ends within a pixel", BRect(11, 11, 163, 128), { even(27.3, 21.3, 226, 174, 15) }, false, { }, 13, 7, 1.3 },
        { "moved by a part of a pixel", large, { even(23.4, 17.5, 343.4, 257.5, 12) }, false, { }, 13.4, 7.5 },
        { "a very large radius", large, { even(10, 10, 330, 250, 120) } },
        { "with another clip, a rectangle", large, { even(10, 10, 330, 250, 12) }, true, { }, 0, 0, 1, [](BView& v) { v.ClipToRect(BRect(15, 12, 200, 245)); } },
        { "with a hole in the clipping", large, { even(10, 10, 330, 250, 12) }, true, { }, 0, 0, 1, [](BView& v) { v.ClipToInverseRect(BRect(12, 12, 60, 60)); } },
    };
    // The same painted in pieces, some of which cut through corners.
    for (size_t i = 0, count = cases.size(); i < count; i++) {
        auto one = cases[i];
        one.name += ", in pieces";
        one.repaints = pieces;
        cases.push_back(one);
    }
    {
        RoundedCase one { "only a corner is painted", large, { even(10, 10, 330, 250, 12) } };
        one.repaints = { BRect(0, 0, 15, 14), BRect(322, 243, 340, 260) };
        cases.push_back(one);
        one.name = "only the inside is painted";
        one.repaints = { BRect(100, 100, 150, 160) };
        cases.push_back(one);
    }
    for (auto& one : cases) {
        // With every pixel different: exactly what scaling first gives, up to the rounding of a scaler that starts elsewhere.
        // Where it is not split, that is another scaler: nothing to compare.
        // app_server's mask is too faint in the view's first column if the shape goes on to the left of the view: whatever is drawn
        // through it has a pale line there. The split has not, so there the picture without any clip is what is right.
        const bool isCut = one.clips[0].left < 0;
        auto withFirstColumn = [&](Result result, BBitmap& source) {
            if (!isCut)
                return result;
            auto unclipped = one;
            unclipped.clips.clear();
            const auto right = paintRounded(source, unclipped, Way::ScaledFirst);
            for (int y = 0; y < one.clips[0].bottom; y++) // Its corners there are out of view.
                memcpy(&result.pixels[y * width * 4], &right.pixels[y * width * 4], 4);
            return result;
        };
        if (one.isSplit)
            compare("rounded, " + one.name + ", against scaling first", withFirstColumn(paintRounded(*noise, one, Way::ScaledFirst), *noise), paintRounded(*noise, one, Way::Split), 1, true);
        // Against the usual way: the same but for the other scaler, see above, and one level more for the rounding of the mask.
        compare("rounded, " + one.name + ", against the usual way", withFirstColumn(paintRounded(*gradient, one, Way::Masked), *gradient), paintRounded(*gradient, one, Way::Split), 4, one.isSplit);
    }
}

/**
 * No rounded clips: the painter's result against what it has to be. Inside the box and the clipping the scaled picture, opaque whatever
 * was there, and everywhere else the pixels from before: also a larger picture of before, as the bars beside a smaller one.
 */
void runSquare()
{
    struct Case {
        const char* name;
        BRect rect;
        std::vector<BRect> repaints { };
        double tx { 0 };
        double ty { 0 };
        double zoom { 1 };
        std::function<void(BView&)> clip { }; // In view pixels, before the transform.
        std::function<bool(int, int)> isVisible { [](int, int) { return true; } };
        bool isLeftToOthers { false }; // draw() has to return false, and to draw nothing.
    };
    std::vector<BRect> pieces;
    for (int y = 0; y < height; y += 37) {
        for (int x = 0; x < width; x += 53)
            pieces.push_back(BRect(x, y, x + 52, y + 36));
    }
    const Case cases[] = {
        { "not scaled", BRect(30, 20, 189, 139) },
        { "scaled up", BRect(10, 10, 329, 249) },
        { "scaled to an odd size", BRect(17, 23, 266, 163) },
        { "scaled down", BRect(30, 20, 109, 79) },
        { "scaled up, in pieces", BRect(10, 10, 329, 249), pieces },
        { "not scaled, in pieces", BRect(30, 20, 189, 139), pieces },
        { "moved, partly out of view", BRect(10, 10, 329, 249), { }, -70, -50 },
        { "moved, out at the other side", BRect(10, 10, 329, 249), { }, 200, 150 },
        { "zoomed 1.5 times", BRect(10, 10, 169, 129), { }, 13, 7, 1.5 },
        { "with a rectangle to clip to", BRect(10, 10, 329, 249), { }, 0, 0, 1, [](BView& v) { v.ClipToRect(BRect(15, 12, 200, 245)); }, [](int x, int y) { return x >= 15 && x <= 200 && y >= 12 && y <= 245; } },
        { "with a hole in the clipping", BRect(10, 10, 329, 249), { }, 0, 0, 1, [](BView& v) { v.ClipToInverseRect(BRect(12, 12, 60, 60)); }, [](int x, int y) { return x < 12 || x > 60 || y < 12 || y > 60; } },
        // What a clipping region that could not be read looks like, too: draw() must not say that it drew.
        { "with nothing left by the clipping", BRect(10, 10, 329, 249), { }, 0, 0, 1, [](BView& v) { v.ClipToRect(BRect()); }, [](int, int) { return false; }, true },
    };
    static auto& painter = *new WebCore::RoundedClipPainterHaiku;
    BBitmap* source = makeSource(160, 120, Pattern::Noise);
    for (auto& one : cases) {
        const BRect place(std::round(one.rect.left * one.zoom + one.tx), std::round(one.rect.top * one.zoom + one.ty),
            std::round((one.rect.right + 1) * one.zoom + one.tx) - 1, std::round((one.rect.bottom + 1) * one.zoom + one.ty) - 1);
        BBitmap scaled(place.OffsetToCopy(B_ORIGIN), B_RGB32, true);
        auto* scaler = new BView(scaled.Bounds(), "", 0, 0);
        scaled.AddChild(scaler);
        scaled.Lock();
        scaler->SetDrawingMode(B_OP_COPY);
        scaler->DrawBitmap(source, source->Bounds(), scaled.Bounds(), B_FILTER_BITMAP_BILINEAR);
        scaled.Unlock();

        BBitmap target(BRect(0, 0, width - 1, height - 1), B_RGBA32, true);
        auto* view = new BView(target.Bounds(), "", 0, 0);
        auto* plain = new BView(target.Bounds(), "", 0, 0);
        target.AddChild(view);
        target.AddChild(plain);
        target.Lock();
        view->Sync();
        // Transparent, half transparent and opaque, all with colors.
        auto before = [](int x, int y, int channel) -> uint8_t { return channel == 3 ? (x / 16 + y / 16) % 3 * 127 : x * 3 + y * 5 + channel * 70; };
        auto* bits = static_cast<uint8_t*>(target.Bits());
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                for (int channel = 0; channel < 4; channel++)
                    bits[y * target.BytesPerRow() + x * 4 + channel] = before(x, y, channel);
            }
        }
        bool isDrawn = true;
        for (auto& repaint : one.repaints.empty() ? std::vector<BRect> { target.Bounds() } : one.repaints) {
            view->PushState();
            view->ClipToRect(repaint);
            if (one.clip)
                one.clip(*view);
            transform(*view, one.tx, one.ty, one.zoom, one.zoom);
            isDrawn = painter.draw(*view, *plain, *source, one.rect, { }) && isDrawn;
            view->PopState();
            view->PopState();
        }
        view->Sync();
        int most = 0, wrongAlpha = 0, wrongOutside = 0;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                const uint8_t* pixel = bits + y * target.BytesPerRow() + x * 4;
                if (!place.Contains(BPoint(x, y)) || !one.isVisible(x, y)) {
                    for (int channel = 0; channel < 4; channel++)
                        wrongOutside += pixel[channel] != before(x, y, channel);
                    continue;
                }
                const uint8_t* right = static_cast<uint8_t*>(scaled.Bits()) + (y - static_cast<int>(place.top)) * scaled.BytesPerRow() + (x - static_cast<int>(place.left)) * 4;
                for (int channel = 0; channel < 3; channel++)
                    most = std::max(most, std::abs(pixel[channel] - right[channel]));
                wrongAlpha += pixel[3] != 255;
            }
        }
        target.Unlock();
        const bool isRight = isDrawn != one.isLeftToOthers && most <= 1 && !wrongAlpha && !wrongOutside; // 1: a scaler that starts elsewhere rounds differently.
        failures += !isRight;
        printf("%s: square, %s: drawn %d, largest difference %d, %d not opaque, %d changed outside\n", isRight ? "PASS" : "FAIL", one.name, isDrawn, most, wrongAlpha, wrongOutside);
    }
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
    runRounded();
    // In a canvas or a layer: what the video does not cover is transparent, and the video is not.
    background = { 0, 0, 0, 0 };
    printf("== on transparent ground\n");
    run();
    runRounded();
    runSquare();
    printf("%s: %d failures\n", failures ? "FAILED" : "PASSED", failures);
    return !!failures;
}
