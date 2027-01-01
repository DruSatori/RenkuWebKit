/*
 * Copyright (C) 2007 Ryan Leavengood <leavengood@gmail.com>
 *
 * All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE COMPUTER, INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE COMPUTER, INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"

#include "FontCascade.h"
#include "FontDescription.h"
#include "FontInlines.h"
#include "FontSelector.h"
#include "GraphicsContextHaiku.h"
#include "ImageBuffer.h"
#include "ShadowBlur.h"
#include "TextEncoding.h"
#include "NotImplemented.h"
#include <wtf/text/CString.h>
#include <Font.h>
#include <String.h>
#include <UnicodeChar.h>
#include <View.h>


namespace WebCore {

// What the glyphs can touch. app_server may take a glyph from another font, so their outlines alone don't tell: it is
// at least a box of the font's height with half of its size more at the sides.
static FloatRect boundsOfGlyphs(const FontBase& fontBase, std::span<const GlyphBufferGlyph> glyphs, std::span<const GlyphBufferAdvance> advances, const FloatPoint& point)
{
    auto& font = static_cast<const Font&>(fontBase); // SharedFont, the other one, is only for the GPU process, which this port does not have
    FloatRect bounds;
    float x = point.x();
    for (size_t i = 0; i < glyphs.size(); i++) {
        FloatRect outline = font.boundsForGlyph(glyphs[i]);
        outline.move(x, point.y());
        bounds.unite(outline);
        x += advances[i].width();
    }
    const float size = font.platformData().size();
    const auto& metrics = font.fontMetrics();
    const float left = std::min(point.x(), x);
    bounds.unite(FloatRect(left - size / 2, point.y() - metrics.ascent() - size / 4, std::abs(x - point.x()) + size, metrics.ascent() + metrics.descent() + size / 2));
    bounds.inflate(1); // soft edges
    return bounds;
}

// Their shadow as well.
static FloatRect boundsForDrawing(const GraphicsContext& context, const FontBase& font, std::span<const GlyphBufferGlyph> glyphs, std::span<const GlyphBufferAdvance> advances, const FloatPoint& point)
{
    FloatRect bounds = boundsOfGlyphs(font, glyphs, advances, point);
    if (auto shadow = context.dropShadow()) {
        FloatRect shadowBounds = bounds;
        shadowBounds.move(shadow->offset);
        shadowBounds.inflate(std::ceil(1.4f * shadow->radius) + 2); // as Style::paintingExtent(), and what ShadowBlur leaves empty around it
        bounds.unite(shadowBounds);
    }
    return bounds;
}

void FontCascade::drawGlyphs(GraphicsContext& graphicsContext, const FontBase& font,
    std::span<const GlyphBufferGlyph> glyphs, std::span<const GlyphBufferAdvance> advances,
    const FloatPoint& point, WebCore::FontSmoothingMode smoothing)
{
    auto& context = static_cast<GraphicsContextHaiku&>(graphicsContext);
    if (context.isNothingVisible())
        return;
    using DrawingScope = GraphicsContextHaiku::DrawingScope;
    std::optional<DrawingScope> drawing;
    if (context.isWaiting() && context.drawsOnPage())
        drawing.emplace(context, boundsForDrawing(context, font, glyphs, advances, point), DrawingScope::Kind::Text);
    BView* view = graphicsContext.platformContext();
    view->PushState();

    BFont bfont = *font.platformData().font();

    if (smoothing == FontSmoothingMode::None)
        bfont.SetFlags(B_DISABLE_ANTIALIASING);
    else
        bfont.SetFlags(B_FORCE_ANTIALIASING);
    view->SetFont(&bfont);

    BPoint offsets[glyphs.size()];
    char buffer[4];
    BString utf8;
    int32 realGlyphCount = 0;
    float offset = point.x();
    for (unsigned i = 0; i < glyphs.size(); i++) {
        Glyph glyph = glyphs[i];
        if (glyph == 0) {
            if (advances[i].width() == 0.0) {
                // These are fake glyphs to keep GlyphBuffer vectors in sync with text runs
                // when a surrogate pair is found (cf. addToGlyphBuffer in WidthIterator.cpp).
                continue;
            }
            glyph = 0xfdd1;
        }

        offsets[realGlyphCount].x = offset;
        offsets[realGlyphCount].y = point.y();
        offset += advances[i].width();

        char* tmp = buffer;
        BUnicodeChar::ToUTF8(glyph, &tmp);
        utf8.Append(buffer, tmp - buffer);
        realGlyphCount++;
    }

    auto draw = [&](rgb_color color, const BPoint& offset, bool isShadow) {
        // B_OP_OVER takes what is below for opaque: on a transparent canvas the soft edges would be mixed with black.
        view->SetDrawingMode(isShadow || color.alpha < 255 || context.isInTransparencyLayer() || context.isForImageBuffer() ? B_OP_ALPHA : B_OP_OVER);
        view->SetHighColor(color);
        for (int32 i = 0; i < realGlyphCount; i++)
            offsets[i] += offset;
        view->DrawString(utf8, offsets, realGlyphCount);
    };
    // Each run draws its own shadow, as in the other ports. A text that is not filled casts none.
    BPoint back;
    auto shadow = context.textDrawingMode().contains(TextDrawingMode::Fill) ? context.textShadow() : std::nullopt;
    if (shadow && shadow->isBlurred()) {
        // The glyphs into a bitmap, of which ShadowBlur takes the alpha alone: subpixel antialiasing leaves no colors in the shadow.
        // Nothing is kept for the next time: what is found by its text could tell one site what another one shows.
        ShadowBlur blur(*shadow, context.shadowsIgnoreTransforms());
        blur.drawShadowLayer(context.getCTM(), context.clipBounds(), boundsOfGlyphs(font, glyphs, advances, point),
            [&](GraphicsContext& shadowContext) {
                BView* shadowView = shadowContext.platformContext();
                shadowView->PushState();
                shadowView->SetFont(&bfont);
                shadowView->SetDrawingMode(B_OP_ALPHA);
                shadowView->SetHighColor(0, 0, 0);
                shadowView->DrawString(utf8, offsets, realGlyphCount);
                shadowView->PopState();
            },
            [&](ImageBuffer& image, const FloatPoint& origin, const FloatSize& size) {
                GraphicsContextStateSaver stateSaver(context);
                context.clearDropShadow();
                if (context.alpha() != 1)
                    context.setAlpha(1); // is in the shadow's color
                context.drawImageBuffer(image, FloatRect(origin, size), FloatRect({ }, size));
            });
    } else if (shadow) {
        const BPoint offset(shadow->offset.width(), shadow->offset.height());
        draw(shadow->color, offset, true);
        back = -offset;
    }
    draw(context.viewColor(context.fillColor()), back, false);
    view->PopState();
}

Path Font::platformPathForGlyph(Glyph glyph) const
{
	notImplemented();
	UNUSED_PARAM(glyph);
	
	return Path();
}

bool FontCascade::canUseGlyphDisplayList(const Style::ComputedStyle&)
{
    return true;
}

ResolvedEmojiPolicy FontCascade::resolveEmojiPolicy(FontVariantEmoji fontVariantEmoji, char32_t)
{
    // FIXME: https://bugs.webkit.org/show_bug.cgi?id=259205 We can't return RequireText or RequireEmoji
    // unless we have a way of knowing whether a font/glyph is color or not.
    switch (fontVariantEmoji) {
    case FontVariantEmoji::Normal:
    case FontVariantEmoji::Unicode:
        return ResolvedEmojiPolicy::NoPreference;
    case FontVariantEmoji::Text:
        return ResolvedEmojiPolicy::RequireText;
    case FontVariantEmoji::Emoji:
        return ResolvedEmojiPolicy::RequireEmoji;
    }
    return ResolvedEmojiPolicy::NoPreference;
}

} // namespace WebCore

