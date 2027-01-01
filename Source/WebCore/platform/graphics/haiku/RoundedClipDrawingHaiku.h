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
#include <algorithm>
#include <memory>
#include <span>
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
     */
    bool draw(BView& masked, BView& plain, const BBitmap& bitmap, BRect rect, std::span<const RoundedClipHaiku> clips)
    {
        auto place = wholePixelsForBitmap(masked.TransformTo(B_VIEW_COORDINATES), rect);
        if (!place)
            return false;
        BRegion inside;
        BRegion rim;
        split(*place, clips, inside, rim);
        BRegion clipping;
        masked.GetClippingRegion(&clipping); // In view pixels, whatever the transform.
        inside.IntersectWith(&clipping);
        rim.IntersectWith(&clipping);
        if (!layOut(rim) || (!m_tiles.empty() && !prepareTiles()))
            return false;

        // For the tiles, and first, as this is the last thing that can fail.
        masked.PushState();
        const bool hasTransform = !masked.TransformTo(B_VIEW_COORDINATES).IsIdentity();
        if (hasTransform && !undoTransformForBitmap(masked, rect)) {
            masked.PopState();
            return false;
        }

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

            masked.SetDrawingMode(B_OP_ALPHA); // As drawVideoBitmap() does for what is not scaled.
            masked.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            for (auto& tile : m_tiles)
                masked.DrawBitmapAsync(m_tileBitmap.get(), tile.cell, tile.target);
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

private:
    static constexpr int tileBitmapWidth = 256;
    static constexpr int tileBitmapHeight = 512;
    static constexpr size_t mostTiles = 64;

    struct Tile {
        BRect target; /**< In the view. */
        BRect cell; /**< In the small bitmap. */
    };

    /** @brief Finds a place in the small bitmap for each part of @a rim, in rows. False if they are too many or too large. */
    bool layOut(const BRegion& rim)
    {
        m_tiles.clear();
        int x = 0, y = 0, rowHeight = 0;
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
                    m_tiles.push_back({ BRect(left, top, left + width - 1, top + height - 1), BRect(x, y, x + width - 1, y + height - 1) });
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
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
