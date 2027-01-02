/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "RoundedClipHaiku.h"
#include "VideoBitmapDrawingHaiku.h"
#include <Region.h>
#include <Shape.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace WebCore {

/**
 * @brief Draws an opaque bitmap under rounded clips without having all of it go through app_server's alpha mask.
 *
 * ClipToShape() makes an alpha mask, and with one app_server draws scaled or blended bitmaps pixel by pixel, 5 to 14 times
 * slower. But the mask only matters at the rim: the corners, and edges that are not on whole pixels. So the inside is drawn by
 * another view of the same target, which has no mask. The rim is scaled in the same way into a small bitmap first, tile by
 * tile, and goes from there through the mask, unscaled: masking a part of the large bitmap would still go through all of it.
 *
 * If the rim belongs to one clip, it does not go through the mask of all of the box either, which app_server may have to make for
 * each picture, but through small ones: of the four corners, and of the edges that are not on whole pixels. Their shapes are parts
 * of the clip's, so what they cover is the same.
 *
 * Without rounded clips all is inside. That is still faster than drawVideoBitmap(), which has to keep what a mask covers in part:
 * the black it puts under a scaled bitmap, for the alpha, is blended pixel by pixel. Here it can be copied.
 */
class RoundedClipPainterHaiku {
public:
    /**
     * @brief Draws @a bitmap into @a rect of @a masked, or returns false and draws nothing: then the usual way has to do.
     * @param masked the view with the clips, in the state to draw in. Its bitmap and the calling thread's lock on it stay.
     * @param plain a view of the same size on the same target, without transform, clips or anything else set.
     * @param clips all that made the mask of @a masked; none if it has no mask. The rest of its clipping is a region, and app_server knows that.
     * @param willCover called before the first pixel is drawn, when nothing can fail any more, with those that will be covered fully.
     */
    bool draw(BView& masked, BView& plain, const BBitmap& bitmap, BRect rect, std::span<const RoundedClipHaiku> clips, const std::function<void(const BRegion&)>& willCover = { })
    {
        auto place = wholePixelsForBitmap(masked.TransformTo(B_VIEW_COORDINATES), rect);
        if (!place)
            return false;
        const auto zones = zonesOfRim(*place, clips);
        BRegion inside;
        BRegion rim;
        split(*place, clips, inside, rim);
        BRegion clipping;
        masked.GetClippingRegion(&clipping); // In view pixels, whatever the transform.
        // Nothing to draw, or app_server did not answer: BView does not say which. The usual way does not need to know.
        if (!clipping.CountRects())
            return false;
        inside.IntersectWith(&clipping);
        rim.IntersectWith(&clipping);
        m_tiles.clear();
        m_cells = { };
        if (zones) {
            for (size_t i = 0; i < zones->size(); i++) {
                BRegion part((*zones)[i].pixels);
                part.IntersectWith(&rim);
                if (!layOut(part, i))
                    return false;
            }
        } else if (!layOut(rim, 0))
            return false;
        if (!m_tiles.empty() && !prepareTiles())
            return false;

        // For the tiles, and first, as this is the last thing that can fail.
        masked.PushState();
        const bool hasTransform = !masked.TransformTo(B_VIEW_COORDINATES).IsIdentity();
        if (hasTransform && !undoTransformForBitmap(masked, rect)) {
            masked.PopState();
            return false;
        }

        if (willCover)
            willCover(inside);

        const bool isScaled = place->Size() != bitmap.Bounds().Size();
        if (inside.CountRects()) {
            plain.PushState();
            plain.ConstrainClippingRegion(&inside);
            plain.SetDrawingMode(B_OP_COPY);
            if (isScaled) {
                // app_server's fast scaler leaves the alpha in the target as it is, 0 in a layer. The bitmap covers all of this.
                plain.SetHighColor(0, 0, 0, 255);
                plain.FillRect(*place, B_SOLID_HIGH);
            }
            plain.DrawBitmapAsync(&bitmap, bitmap.Bounds(), *place, B_FILTER_BITMAP_BILINEAR);
            plain.PopState();
        }
        if (!m_tiles.empty()) {
            for (auto& tile : m_tiles) {
                m_tileView->PushState();
                m_tileView->ClipToRect(tile.cell);
                m_tileView->SetDrawingMode(B_OP_COPY);
                m_tileView->DrawBitmapAsync(&bitmap, bitmap.Bounds(), place->OffsetByCopy(tile.cell.LeftTop() - tile.target.LeftTop()), B_FILTER_BITMAP_BILINEAR);
                m_tileView->PopState();
            }
            m_tileView->Sync(); // They are another window's drawing for app_server, which does not wait for it by itself.

            auto drawTiles = [&](BView& view, size_t zone) {
                view.SetDrawingMode(B_OP_ALPHA); // As drawVideoBitmap() does for what is not scaled.
                view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
                for (auto& tile : m_tiles) {
                    if (tile.zone == zone)
                        view.DrawBitmapAsync(m_tileBitmap.get(), tile.cell, tile.target);
                }
            };
            if (!zones)
                drawTiles(masked, 0);
            for (size_t i = 0; zones && i < zones->size(); i++) {
                if (std::none_of(m_tiles.begin(), m_tiles.end(), [&](auto& tile) { return tile.zone == i; }))
                    continue;
                BShape shape = (*zones)[i].shape();
                plain.PushState();
                plain.MovePenTo(B_ORIGIN);
                plain.ClipToShape(&shape);
                drawTiles(plain, i);
                plain.PopState();
            }
        }
        if (hasTransform)
            masked.PopState();
        masked.PopState();
        masked.Sync(); // Both views are in one window, so this waits for the other one's drawing too. The bitmap is free now.
        return true;
    }

    /**
     * @brief Divides the pixels of @a place that @a clips leave visible into those the mask covers fully and the rest.
     *
     * A pixel is inside if each clip covers all of it: it is within the edges, and not in a corner's box.
     */
    static void split(BRect place, std::span<const RoundedClipHaiku> clips, BRegion& inside, BRegion& rim)
    {
        inside.Set(place);
        rim.Set(place);
        for (auto& clip : clips) {
            BRegion covered(BRect(std::ceil(clip.left), std::ceil(clip.top), std::floor(clip.right) - 1, std::floor(clip.bottom) - 1));
            auto exclude = [&](double left, double top, double right, double bottom) {
                if (left < right && top < bottom)
                    covered.Exclude(BRect(std::floor(left), std::floor(top), std::ceil(right) - 1, std::ceil(bottom) - 1));
            };
            exclude(clip.left, clip.top, clip.left + clip.topLeft.width, clip.top + clip.topLeft.height);
            exclude(clip.right - clip.topRight.width, clip.top, clip.right, clip.top + clip.topRight.height);
            exclude(clip.left, clip.bottom - clip.bottomLeft.height, clip.left + clip.bottomLeft.width, clip.bottom);
            exclude(clip.right - clip.bottomRight.width, clip.bottom - clip.bottomRight.height, clip.right, clip.bottom);
            inside.IntersectWith(&covered);
            BRegion touched(BRect(std::floor(clip.left), std::floor(clip.top), std::ceil(clip.right) - 1, std::ceil(clip.bottom) - 1));
            rim.IntersectWith(&touched);
        }
        rim.Exclude(&inside);
    }

    /** @brief Whether draw() gets by without the mask of its first view, if the bitmap can be drawn on whole pixels at all. */
    static bool needsNoMask(BRect place, std::span<const RoundedClipHaiku> clips) { return zonesOfRim(place, clips).has_value(); }

private:
    /** @brief A corner of a rounded clip or the edge between two, with the pixels it covers in part. */
    struct Zone {
        BRect pixels;
        RoundedClipHaiku clip; /**< Cut to these pixels. No more than one corner is left. */

        /** @brief As PathHaiku::add(PathRoundedRect), the same curve in the same direction. */
        BShape shape() const
        {
            const float scale = 1.0f - 0.5522847498f;
            const float left = clip.left, top = clip.top, right = clip.right, bottom = clip.bottom;
            BShape shape;
            auto curve = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
                BPoint points[3] = { BPoint(x1, y1), BPoint(x2, y2), BPoint(x3, y3) };
                shape.BezierTo(points);
            };
            auto [rx, ry] = std::pair<float, float>(clip.topRight.width, clip.topRight.height);
            shape.MoveTo(BPoint(right - rx, top));
            if (rx && ry)
                curve(right - scale * rx, top, right, top + scale * ry, right, top + ry);
            std::tie(rx, ry) = std::pair<float, float>(clip.bottomRight.width, clip.bottomRight.height);
            shape.LineTo(BPoint(right, bottom - ry));
            if (rx && ry)
                curve(right, bottom - scale * ry, right - scale * rx, bottom, right - rx, bottom);
            std::tie(rx, ry) = std::pair<float, float>(clip.bottomLeft.width, clip.bottomLeft.height);
            shape.LineTo(BPoint(left + rx, bottom));
            if (rx && ry)
                curve(left + scale * rx, bottom, left, bottom - scale * ry, left, bottom - ry);
            std::tie(rx, ry) = std::pair<float, float>(clip.topLeft.width, clip.topLeft.height);
            shape.LineTo(BPoint(left, top + ry));
            if (rx && ry)
                curve(left, top + scale * ry, left + scale * rx, top, left + rx, top);
            shape.Close();
            return shape;
        }
    };

    /**
     * @brief The corners and edges of the one clip that has a part of @a place at its rim. Empty if none has.
     *
     * Nothing if there are several, or if they do not come apart: corners that meet, or a box of a few pixels.
     */
    static std::optional<std::vector<Zone>> zonesOfRim(BRect place, std::span<const RoundedClipHaiku> clips)
    {
        const RoundedClipHaiku* only = nullptr;
        for (auto& clip : clips) {
            BRegion inside, rim;
            split(place, { &clip, 1 }, inside, rim);
            if (rim.CountRects() && std::exchange(only, &clip))
                return std::nullopt;
            if (!rim.CountRects() && !inside.CountRects())
                return std::nullopt; // Nothing is visible.
        }
        std::vector<Zone> zones;
        if (!only)
            return zones;

        const RoundedClipHaiku& clip = *only;
        const double left = std::floor(clip.left), top = std::floor(clip.top), right = std::ceil(clip.right), bottom = std::ceil(clip.bottom);
        // Where the corners end and the edge between them begins, in whole pixels.
        const double topFrom = std::max(std::ceil(clip.left + clip.topLeft.width), std::ceil(clip.left)), topTo = std::min(std::floor(clip.right - clip.topRight.width), std::floor(clip.right));
        const double bottomFrom = std::max(std::ceil(clip.left + clip.bottomLeft.width), std::ceil(clip.left)), bottomTo = std::min(std::floor(clip.right - clip.bottomRight.width), std::floor(clip.right));
        const double leftFrom = std::max(std::ceil(clip.top + clip.topLeft.height), std::ceil(clip.top)), leftTo = std::min(std::floor(clip.bottom - clip.bottomLeft.height), std::floor(clip.bottom));
        const double rightFrom = std::max(std::ceil(clip.top + clip.topRight.height), std::ceil(clip.top)), rightTo = std::min(std::floor(clip.bottom - clip.bottomRight.height), std::floor(clip.bottom));
        const double sides[] = { topFrom - left, right - topTo, bottomFrom - left, right - bottomTo, leftFrom - top, bottom - leftTo, rightFrom - top, bottom - rightTo };
        if (std::max(topFrom, bottomFrom) >= std::min(topTo, bottomTo) || std::max(leftFrom, rightFrom) >= std::min(leftTo, rightTo)
            || std::any_of(std::begin(sides), std::end(sides), [](double side) { return side > tileBitmapWidth; }))
            return std::nullopt;

        auto add = [&](double fromX, double fromY, double toX, double toY, RoundedClipHaiku::Corner RoundedClipHaiku::* corner) {
            if (fromX >= toX || fromY >= toY)
                return;
            RoundedClipHaiku part { std::max(clip.left, fromX), std::max(clip.top, fromY), std::min(clip.right, toX), std::min(clip.bottom, toY) };
            if (corner)
                part.*corner = clip.*corner;
            zones.push_back({ BRect(fromX, fromY, toX - 1, toY - 1), part });
        };
        add(left, top, topFrom, leftFrom, &RoundedClipHaiku::topLeft);
        add(topTo, top, right, rightFrom, &RoundedClipHaiku::topRight);
        add(left, leftTo, bottomFrom, bottom, &RoundedClipHaiku::bottomLeft);
        add(bottomTo, rightTo, right, bottom, &RoundedClipHaiku::bottomRight);
        // Edges on whole pixels have no pixels of their own.
        add(topFrom, top, topTo, std::ceil(clip.top), nullptr);
        add(bottomFrom, std::floor(clip.bottom), bottomTo, bottom, nullptr);
        add(left, leftFrom, std::ceil(clip.left), leftTo, nullptr);
        add(std::floor(clip.right), rightFrom, right, rightTo, nullptr);
        return zones;
    }

    static constexpr int tileBitmapWidth = 256;
    static constexpr int tileBitmapHeight = 512;
    static constexpr size_t mostTiles = 64;

    struct Tile {
        BRect target; /**< In the view. */
        BRect cell; /**< In the small bitmap. */
        size_t zone; /**< Which mask it goes through. */
    };

    /** @brief Finds a place in the small bitmap for each part of @a rim, in rows after those there already. False if they are too many or too large. */
    bool layOut(const BRegion& rim, size_t zone)
    {
        auto& [x, y, rowHeight] = m_cells;
        for (int32 i = 0; i < const_cast<BRegion&>(rim).CountRects(); i++) {
            const clipping_rect part = const_cast<BRegion&>(rim).RectAtInt(i);
            for (int top = part.top; top <= part.bottom; top += tileBitmapWidth) {
                for (int left = part.left; left <= part.right; left += tileBitmapWidth) {
                    const int width = std::min(part.right - left + 1, tileBitmapWidth);
                    const int height = std::min(part.bottom - top + 1, tileBitmapWidth);
                    if (x + width > tileBitmapWidth) {
                        y += std::exchange(rowHeight, 0);
                        x = 0;
                    }
                    if (y + height > tileBitmapHeight || m_tiles.size() == mostTiles)
                        return false;
                    m_tiles.push_back({ BRect(left, top, left + width - 1, top + height - 1), BRect(x, y, x + width - 1, y + height - 1), zone });
                    x += width;
                    rowHeight = std::max(rowHeight, height);
                }
            }
        }
        return true;
    }

    bool prepareTiles()
    {
        if (m_tileBitmap)
            return m_tileView;
        m_tileBitmap = std::make_unique<BBitmap>(BRect(0, 0, tileBitmapWidth - 1, tileBitmapHeight - 1), B_RGB32, true);
        if (m_tileBitmap->InitCheck() != B_OK || !m_tileBitmap->Lock())
            return false; // Stays so.
        // Opaque, and it stays opaque: see above.
        std::fill_n(static_cast<uint32_t*>(m_tileBitmap->Bits()), m_tileBitmap->BitsLength() / 4, 0xff000000);
        m_tileView = new BView(m_tileBitmap->Bounds(), "rounded clip", 0, 0);
        m_tileBitmap->AddChild(m_tileView);
        return true;
    }

    std::unique_ptr<BBitmap> m_tileBitmap; /**< Locked by the thread that draws, as long as it is there. */
    BView* m_tileView { nullptr }; /**< The bitmap's. */
    std::vector<Tile> m_tiles;
    struct {
        int x { 0 }, y { 0 }, rowHeight { 0 };
    } m_cells; /**< Where the next tile goes. */
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
