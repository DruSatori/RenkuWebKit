/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <AffineTransform.h>
#include <Bitmap.h>
#include <Rect.h>
#include <View.h>
#include <cmath>
#include <optional>

namespace WebCore {

/**
 * @brief The pixels that a bitmap drawn at @a rect under @a transform covers, or nothing if there are none that it covers exactly:
 * the transform is not a translation with a positive scale, or the edges are not on whole pixels, as they are antialiased then.
 */
inline std::optional<BRect> wholePixelsForBitmap(const BAffineTransform& transform, BRect rect)
{
    if (!transform.IsDilation() || transform.sx <= 0 || transform.sy <= 0)
        return std::nullopt;

    // app_server rounds before it transforms (align_rect_to_pixels()), and a BRect's last pixel is inside it.
    BRect rounded = rect;
    rounded.OffsetTo(std::round(rounded.left), std::round(rounded.top));
    double edges[] = {
        rounded.left * transform.sx + transform.tx, rounded.top * transform.sy + transform.ty,
        (std::round(rounded.right) + 1) * transform.sx + transform.tx, (std::round(rounded.bottom) + 1) * transform.sy + transform.ty
    };
    for (double& edge : edges) {
        // It rasterizes in 1/256 of a pixel; what is less than half of that off is on the pixel.
        double whole = std::round(edge);
        if (std::abs(edge - whole) > 1.0 / 1024)
            return std::nullopt;
        edge = whole;
    }
    // Its fast bilinear scaler divides by the size less one.
    if (edges[2] - edges[0] < 2 || edges[3] - edges[1] < 2)
        return std::nullopt;

    return BRect(edges[0], edges[1], edges[2] - 1, edges[3] - 1);
}

/**
 * @brief Undoes the view's transform if a bitmap drawn at @a rect then covers the same pixels, and returns where to draw it.
 *
 * WebKit draws everything under a transform, and app_server then takes a path for bitmaps that is 8 to 60 times slower than
 * without, always if it scales them. Call this in a state of its own (BView::PushState()); it pushes another one, in which
 * the transform is undone.
 *
 * The clipping stays where it is: app_server keeps clips and alpha masks in view pixels, as they were when they were made.
 *
 * It returns nothing, and changes nothing, if there is no transform, if it is not a translation with a positive scale, or if
 * the edges are not on whole pixels, as they are antialiased then. The transform is that of all states of the view. An origin
 * or scale of the view (BView::SetOrigin(), SetScale(), which WebKit does not use) that would make a difference leaves a
 * rest, and so the transform stays then too.
 */
inline std::optional<BRect> undoTransformForBitmap(BView& view, BRect rect)
{
    const BAffineTransform transform = view.TransformTo(B_VIEW_COORDINATES);
    if (transform.IsIdentity())
        return std::nullopt;
    const auto place = wholePixelsForBitmap(transform, rect);
    if (!place)
        return std::nullopt;

    // First the scale, then the translation, in a state of its own: only so do they cancel out exactly for every offset, and
    // app_server takes no less for no transform (1e-14). Else parts of one picture could be scaled in different ways.
    const BAffineTransform unscale(1 / transform.sx, 0, 0, 1 / transform.sy, 0, 0);
    const BAffineTransform unscaled = transform * unscale;
    auto cancel = [](double offset, double scale) {
        for (double candidate : { -offset, std::nextafter(-offset, INFINITY), std::nextafter(-offset, -INFINITY) }) {
            if (!(candidate * scale + offset))
                return candidate;
        }
        return -offset;
    };
    view.SetTransform(unscale);
    view.PushState();
    view.SetTransform(BAffineTransform(1, 0, 0, 1, cancel(unscaled.tx, unscaled.sx), cancel(unscaled.ty, unscaled.sy)));
    if (!view.TransformTo(B_VIEW_COORDINATES).IsIdentity()) {
        view.PopState();
        view.SetTransform(BAffineTransform());
        return std::nullopt;
    }
    return place;
}

/** @brief Draws @a bitmap, all of it and opaque, into @a rect of the view, and leaves the view's state as it was. */
inline void drawVideoBitmap(BView& view, const BBitmap& bitmap, BRect rect)
{
    view.PushState();
    view.SetDrawingMode(B_OP_COPY);
    auto place = undoTransformForBitmap(view, rect);
    if (place) {
        rect = *place;
        if (rect.Size() == bitmap.Bounds().Size()) {
            // For opaque pixels this is the same as B_OP_COPY, and nearly as fast. But that one, if it need not transform or scale,
            // ignores how much of a pixel an alpha mask covers: rounded corners would be jagged. Not for scaling, where
            // this one is a few levels too dark, and B_OP_COPY does it right.
            view.SetDrawingMode(B_OP_ALPHA);
            view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        } else {
            // app_server's fast scaler leaves the alpha in the target as it is: 0 in a canvas or a layer. Black put under what
            // is there makes it 255 and keeps the colors.
            view.SetDrawingMode(B_OP_ALPHA);
            view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE_DESTINATION_OVER);
            view.SetHighColor(0, 0, 0, 255);
            view.FillRect(rect, B_SOLID_HIGH);
            view.SetDrawingMode(B_OP_COPY);
        }
    }
    view.DrawBitmap(&bitmap, bitmap.Bounds(), rect, B_FILTER_BITMAP_BILINEAR);
    if (place)
        view.PopState();
    view.PopState();
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
