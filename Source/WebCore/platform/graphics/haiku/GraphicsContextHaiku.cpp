/*
 * Copyright (C) 2007 Ryan Leavengood <leavengood@gmail.com>
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
 * Copyright (C) 2015 Julian Harnath <julian.harnath@rwth-aachen.de>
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
#include "GraphicsContextHaiku.h"

#include "AffineTransform.h"
#include "Color.h"
#include "ColorInterpolation.h"
#include "DisplayListRecorder.h"
#include "Gradient.h"
#include "ImageBuffer.h"
#include "NotImplemented.h"
#include "Path.h"
#include "RoundedClipDrawingHaiku.h"
#include "TransformationMatrix.h"
#include "ShadowBlur.h"
#include "SoftwareBlendHaiku.h"

#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/SetForScope.h>
#include <wtf/text/CString.h>
#include <wtf/text/TextStream.h>
#include <Bitmap.h>
#include <GraphicsDefs.h>
#include <Picture.h>
#include <Region.h>
#include <Shape.h>
#include <Window.h>
#include <stdio.h>

//#define TRACE_GRAPHICS_HAIKU
#ifdef TRACE_GRAPHICS_HAIKU
#	define HGTRACE(x) printf x
#else
#	define HGTRACE(x) ;
#endif

namespace {

class BlendModeGuard {
    BView* m_view;
    source_alpha m_sa;
    alpha_function m_af;
public:
    BlendModeGuard(BView* view): m_view(view) {
        m_view->GetBlendingMode(&m_sa, &m_af);
    }
    
    ~BlendModeGuard() {
        m_view->SetBlendingMode(m_sa, m_af);
    }
};

}

namespace WebCore {

// The blend modes that popLayer blends in software; the others (normal, plus-*) go to app_server.
static std::optional<SoftwareBlend::Mode> softwareBlendMode(BlendMode mode)
{
    switch (mode) {
    case BlendMode::Multiply: return SoftwareBlend::Mode::Multiply;
    case BlendMode::Screen: return SoftwareBlend::Mode::Screen;
    case BlendMode::Overlay: return SoftwareBlend::Mode::Overlay;
    case BlendMode::Darken: return SoftwareBlend::Mode::Darken;
    case BlendMode::Lighten: return SoftwareBlend::Mode::Lighten;
    case BlendMode::ColorDodge: return SoftwareBlend::Mode::ColorDodge;
    case BlendMode::ColorBurn: return SoftwareBlend::Mode::ColorBurn;
    case BlendMode::HardLight: return SoftwareBlend::Mode::HardLight;
    case BlendMode::SoftLight: return SoftwareBlend::Mode::SoftLight;
    case BlendMode::Difference: return SoftwareBlend::Mode::Difference;
    case BlendMode::Exclusion: return SoftwareBlend::Mode::Exclusion;
    case BlendMode::Hue: return SoftwareBlend::Mode::Hue;
    case BlendMode::Saturation: return SoftwareBlend::Mode::Saturation;
    case BlendMode::Color: return SoftwareBlend::Mode::Color;
    case BlendMode::Luminosity: return SoftwareBlend::Mode::Luminosity;
    default: return std::nullopt;
    }
}

// Creating a BBitmap that accepts views costs several app_server round trips, which halved the
// paint rate of a page with 60 opacity layers, so layer bitmaps are pooled (main thread only: the
// pooled bitmaps stay locked by the thread that created them).
static constexpr size_t layerPoolSize = 4;
static Vector<RefPtr<BitmapRef>>& layerPool()
{
    static NeverDestroyed<Vector<RefPtr<BitmapRef>>> pool;
    return pool;
}

static RefPtr<BitmapRef> takeLayerBitmap(int32 width, int32 height)
{
    bool pooled = isMainThread();
    if (pooled) {
        // popLayer draws the bitmap asynchronously: prefer one app_server is done with. Waiting for
        // another is worth it only once the pool is full; until then a new bitmap grows the pool.
        auto& pool = layerPool();
        std::optional<size_t> found;
        for (size_t i = 0; i < pool.size(); ++i) {
            BRect bounds = pool[i]->Bounds();
            if (bounds.IntegerWidth() + 1 < width || bounds.IntegerHeight() + 1 < height)
                continue;
            if (!asyncReadPending(*pool[i])) {
                found = i;
                break;
            }
            if (!found && pool.size() == layerPoolSize)
                found = i;
        }
        if (found) {
            auto bitmap = WTF::move(pool[*found]);
            pool.removeAt(*found);
            syncAsyncReader(*bitmap); // pushLayer clears the pixels
            return bitmap;
        }
    }
    // Rounded up so a pooled bitmap fits more layers.
    if (pooled) {
        width = roundUpToMultipleOf(64, width);
        height = roundUpToMultipleOf(64, height);
    }
    auto bitmap = adoptRef(new BitmapRef(BRect(0, 0, width - 1, height - 1), B_RGBA32, true));
    if (!bitmap->IsValid())
        return nullptr;
    bitmap->AddChild(new BView(bitmap->Bounds(), "WebKit layer", 0, 0));
    bitmap->Lock();
    return bitmap;
}

static void returnLayerBitmap(RefPtr<BitmapRef>&& bitmap)
{
    if (!isMainThread())
        return;
    auto& pool = layerPool();
    if (pool.size() < layerPoolSize)
        pool.append(WTF::move(bitmap));
}

// app_server's bilinear filter reads 2x2 source pixels per destination pixel, so an image drawn at
// less than half its size aliases (moire, jagged edges). Like a mipmap level, a reduced copy averages
// 2^levelX x 2^levelY blocks (weighted by alpha, the pixels being unpremultiplied) and leaves bilinear
// at most a 2x reduction.
static RefPtr<BitmapRef> boxReducedBitmap(BBitmap& source, int levelX, int levelY)
{
    int width = source.Bounds().IntegerWidth() + 1;
    int height = source.Bounds().IntegerHeight() + 1;
    int reducedWidth = (width + (1 << levelX) - 1) >> levelX;
    int reducedHeight = (height + (1 << levelY) - 1) >> levelY;
    RefPtr<BitmapRef> reduced = adoptRef(new BitmapRef(BRect(0, 0, reducedWidth - 1, reducedHeight - 1), 0, B_RGBA32));
    if (!reduced->IsValid())
        return nullptr;

    // Per destination pixel of one row: sums of color * alpha (3), alpha and pixel count.
    Vector<uint64_t> sums(reducedWidth * 5);
    const uint8* sourceBits = static_cast<const uint8*>(source.Bits());
    uint8* reducedRow = static_cast<uint8*>(reduced->Bits());
    for (int y0 = 0; y0 < height; y0 += 1 << levelY, reducedRow += reduced->BytesPerRow()) {
        sums.fill(0);
        for (int y = y0; y < std::min(height, y0 + (1 << levelY)); y++) {
            const uint8* pixel = sourceBits + y * source.BytesPerRow();
            for (int x = 0; x < width; x++, pixel += 4) {
                uint64_t* sum = &sums[(x >> levelX) * 5];
                sum[0] += pixel[0] * pixel[3];
                sum[1] += pixel[1] * pixel[3];
                sum[2] += pixel[2] * pixel[3];
                sum[3] += pixel[3];
                sum[4]++;
            }
        }
        for (int x = 0; x < reducedWidth; x++) {
            const uint64_t* sum = &sums[x * 5];
            uint8* pixel = reducedRow + x * 4;
            for (int c = 0; c < 3; c++)
                pixel[c] = sum[3] ? (sum[c] + sum[3] / 2) / sum[3] : 0;
            pixel[3] = (sum[3] + sum[4] / 2) / sum[4];
        }
    }
    return reduced;
}

// Reduced copies by source bitmap and level, most recently used last. An entry keeps its source alive,
// so a source's address cannot be reused while it is cached; it is dropped once the cache holds the only
// reference to the source, and the oldest go past reducedCacheBytes or reducedCacheEntries (lookups scan
// the list). Main thread only.
// shortcut: dead sources are only dropped on the next reduced draw, so they can outlive their image until
// then; add a memory-pressure hook if that shows up.
struct ReducedImage {
    RefPtr<BitmapRef> source;
    RefPtr<BitmapRef> reduced;
    int levelX;
    int levelY;
};
static constexpr size_t reducedCacheBytes = 32 * 1024 * 1024;
static constexpr size_t reducedCacheEntries = 256;
static Vector<ReducedImage>& reducedImages()
{
    static NeverDestroyed<Vector<ReducedImage>> cache;
    return cache;
}

static int reductionLevel(float scale)
{
    // Halvings that leave a scale of 0.5 or more; none at 0.5 itself, where bilinear averages 2x2 exactly.
    return scale > 0 && scale < 0.5f ? std::min(15, static_cast<int>(std::floor(std::log2(1 / scale)))) : 0;
}

// A copy of image reduced for drawing at scaleX x scaleY of its size, or nullptr to draw image itself.
// Only bitmaps that own pixels nothing draws into are reduced: decoded images (ImageBuffer targets
// accept views, shared-memory bitmaps carry onDestroy).
static RefPtr<BitmapRef> reducedBitmapFor(BitmapRef& image, float scaleX, float scaleY, int& levelX, int& levelY)
{
    levelX = reductionLevel(scaleX);
    levelY = reductionLevel(scaleY);
    if ((!levelX && !levelY) || !isMainThread() || image.ColorSpace() != B_RGBA32
        || (image.Flags() & B_BITMAP_ACCEPTS_VIEWS) || image.onDestroy)
        return nullptr;

    auto& cache = reducedImages();
    cache.removeAllMatching([&](auto& entry) { return entry.source->hasOneRef(); });
    for (size_t i = 0; i < cache.size(); i++) {
        if (cache[i].source.get() != &image || cache[i].levelX != levelX || cache[i].levelY != levelY)
            continue;
        auto entry = std::move(cache[i]);
        cache.removeAt(i);
        cache.append(std::move(entry));
        return cache.last().reduced;
    }

    RefPtr<BitmapRef> reduced = boxReducedBitmap(image, levelX, levelY);
    if (!reduced || static_cast<size_t>(reduced->BitsLength()) > reducedCacheBytes)
        return reduced;
    size_t bytes = reduced->BitsLength();
    for (auto& entry : cache)
        bytes += entry.reduced->BitsLength();
    while (!cache.isEmpty() && (bytes > reducedCacheBytes || cache.size() >= reducedCacheEntries)) {
        bytes -= cache.first().reduced->BitsLength();
        cache.removeAt(0);
    }
    cache.append({ &image, reduced, levelX, levelY });
    return reduced;
}

static alpha_function alphaFunctionFor(CompositeOperator, BlendMode);

// These alpha functions of app_server mix source and destination, but add the source color without
// multiplying it by its alpha: on an opaque destination a translucent source comes out too bright, and
// overflows to dark. A source premultiplied by the global alpha is right there.
// shortcut: colors and images with an alpha of their own still have the problem, as do the operators that
// leave a translucent destination (destination-out, xor). Drop this when app_server handles alpha itself.
static bool needsPremultipliedSource(alpha_function function)
{
    return function == B_ALPHA_COMPOSITE_SOURCE_ATOP || function == B_ALPHA_COMPOSITE_LIGHTEN
        || function == B_ALPHA_COMPOSITE_DARKEN || function == B_ALPHA_COMPOSITE_DIFFERENCE;
}

Color colorWithGlobalAlpha(const Color& color, float globalAlpha, bool premultiplied)
{
    if (globalAlpha == 1)
        return color;
    if (!premultiplied)
        return color.colorWithAlphaMultipliedBy(globalAlpha);
    auto [r, g, b, a] = color.toColorTypeLossy<SRGBA<uint8_t>>().resolved();
    auto scale = [globalAlpha](uint8_t value) {
        return static_cast<uint8_t>(std::lround(value * globalAlpha));
    };
    return SRGBA<uint8_t> { scale(r), scale(g), scale(b), scale(a) };
}

// The alpha function the view has to have for the state. Inside a SoftwareBlendScope everything is drawn
// source-over, and popLayer applies the operator and the blend mode.
alpha_function GraphicsContextHaiku::viewAlphaFunction() const
{
    if (!m_layers.isEmpty() && m_layers.last().drawScope)
        return B_ALPHA_COMPOSITE;
    return alphaFunctionFor(compositeOperation(), compositeMode().blendMode);
}

bool GraphicsContextHaiku::premultipliesGlobalAlpha() const
{
    return alpha() < 1 && needsPremultipliedSource(viewAlphaFunction());
}

// Draws one primitive with a blend mode app_server lacks (background-blend-mode, canvas
// globalCompositeOperation): the primitive goes into a layer the size of its device bounds, which
// popLayer then blends onto the destination. Does nothing for normal blending or inside another scope.
// Bitmaps also pass their operator and the global alpha: only source-over can apply that to a bitmap in
// app_server (applyGlobalAlphaToBitmaps), with other operators it becomes the opacity of such a layer.
class SoftwareBlendScope {
public:
    SoftwareBlendScope(GraphicsContextHaiku& context, BlendMode mode, const FloatRect& userRect, CompositeOperator op = CompositeOperator::SourceOver, float opacity = 1)
    {
        bool needsLayer = softwareBlendMode(mode) || (opacity < 1 && alphaFunctionFor(op, mode) != B_ALPHA_COMPOSITE);
        if (!needsLayer || (!context.m_layers.isEmpty() && context.m_layers.last().drawScope))
            return;
        BPoint corners[4] = { userRect.minXMinYCorner(), userRect.maxXMinYCorner(), userRect.minXMaxYCorner(), userRect.maxXMaxYCorner() };
        BAffineTransform(context.viewTransform()).Apply(corners, 4);
        BRect deviceRect(std::min({ corners[0].x, corners[1].x, corners[2].x, corners[3].x }), std::min({ corners[0].y, corners[1].y, corners[2].y, corners[3].y }),
            std::max({ corners[0].x, corners[1].x, corners[2].x, corners[3].x }), std::max({ corners[0].y, corners[1].y, corners[2].y, corners[3].y }));
        context.pushLayer(opacity, op, mode, true, &deviceRect);
        m_context = &context;
    }
    ~SoftwareBlendScope()
    {
        if (m_context)
            m_context->popLayer();
    }
    bool active() const { return m_context; }

private:
    GraphicsContextHaiku* m_context { nullptr };
};

GraphicsContextHaiku::GraphicsContextHaiku(BView* view, RefPtr<BitmapRef> bitmap, bool freshView)
    : GraphicsContext(IsDeferred::No, {
        GraphicsContextState::Change::StrokeThickness,
        GraphicsContextState::Change::StrokeBrush,
        GraphicsContextState::Change::Alpha,
        GraphicsContextState::Change::StrokeStyle,
        GraphicsContextState::Change::FillBrush,
        GraphicsContextState::Change::FillRule,
        GraphicsContextState::Change::CompositeMode,
    })
    , m_bitmap(bitmap)
    , m_view(view)
    , m_painter(nullptr)
    , m_targetBitmap(bitmap.get())
    , m_strokeStyle(B_SOLID_HIGH)
{
    HGTRACE(("============= GraphicsContextHaiku new %p =============\n", view));
    if (freshView) {
        m_cached.clip = m_view->Bounds();
        m_cached.lineMode = CachedState::LineMode { B_BUTT_CAP, B_MITER_JOIN, B_DEFAULT_MITER_LIMIT };
    } else {
        // The view can come with states already pushed (WebKitLegacy pushes one). Assumes no
        // SetOrigin/SetScale, which WebKit does not use.
        BAffineTransform local = m_view->Transform();
        BAffineTransform composite = m_view->TransformTo(B_VIEW_COORDINATES);
        m_cached.local = AffineTransform(local.sx, local.shy, local.shx, local.sy, local.tx, local.ty);
        m_cached.base = AffineTransform(composite.sx, composite.shy, composite.shx, composite.sy, composite.tx, composite.ty);
        if (!m_cached.local.isIdentity())
            m_cached.base *= m_cached.local.inverse().value_or(AffineTransform());
        didClipToMask(); // It may have been.
    }
    didUpdateState(m_state);

    m_view->SetDrawingMode(B_OP_ALPHA);
    m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
}

GraphicsContextHaiku::~GraphicsContextHaiku()
{
    HGTRACE(("============= GraphicsContextHaiku destroy %p =============\n", m_view));
#if ENABLE(MEDIA_SOURCE)
    sendHeldFills();
#endif
    syncAsyncReads(); // the bitmaps read may change or go away once nothing tracks them
    if (m_asyncReader)
        m_asyncReader->context = nullptr;
#if ENABLE(MEDIA_SOURCE)
    if (m_unclippedView) {
        m_unclippedView->RemoveSelf();
        delete m_unclippedView;
    }
#endif
}

bool asyncReadPending(const BitmapRef& bitmap)
{
    // Async reads are only made on the main thread (readAsync). A wait since the read covers it.
    return isMainThread() && bitmap.asyncReader && bitmap.asyncReader->context
        && bitmap.asyncReader->syncCount == bitmap.asyncReadSyncCount;
}

void syncAsyncReader(BitmapRef& bitmap)
{
    if (asyncReadPending(bitmap))
        bitmap.asyncReader->context->syncAsyncReads();
}

// app_server reads a bitmap's pixels only when it gets to the draw: BView::DrawBitmap is
// DrawBitmapAsync followed by Sync, a round trip that also waits for everything queued before it.
// To draw without it the bitmap must not change nor go away until app_server has read it, so it
// records this context as its asyncReader and whatever changes or deletes it syncs this context
// first: willDraw (its own context), ImageBuffer putPixelBuffer and pool reuse, ~BitmapRef.
// Only on the main thread, into a bitmap this context keeps alive (so its view is there to sync),
// and not for bitmaps on shared memory (onDestroy), which another process may write.
bool GraphicsContextHaiku::readAsync(BitmapRef& image)
{
    if (!isMainThread() || !m_bitmap || image.onDestroy)
        return false;
    if (!m_asyncReader) {
        m_asyncReader = adoptRef(new AsyncBitmapReader);
        m_asyncReader->context = this;
    }
    if (image.asyncReader != m_asyncReader) {
        syncAsyncReader(image); // one reader at a time
        image.asyncReader = m_asyncReader;
    }
    image.asyncReadSyncCount = m_asyncReader->syncCount;
    m_hasAsyncReads = true;
    return true;
}

void GraphicsContextHaiku::syncAsyncReads()
{
    if (!std::exchange(m_hasAsyncReads, false))
        return;
    // The draws went to the current view or, before an open layer began, to a view below it
    // (popLayer syncs the layers that ended).
    for (auto& layer : m_layers) {
        if (layer.bitmap)
            layer.parentView->Sync();
    }
    m_view->Sync();
    m_asyncReader->syncCount++; // m_hasAsyncReads implies a reader
    m_retiredFillBitmaps.clear(); // nothing reads them any more
}

void GraphicsContextHaiku::syncDrawing()
{
#if ENABLE(MEDIA_SOURCE)
    sendHeldFills();
#endif
    if (!m_asyncReader) {
        m_view->Sync();
        return;
    }
    m_hasAsyncReads = true; // so that syncAsyncReads waits even without reads, and counts it
    syncAsyncReads();
}

// ClipToShape makes app_server draw an alpha mask of the shape's size at once: 3.5 ms for one of
// 1300x732 that is not in its cache. WebCore sets the clip of a rounded box again for each layer in it,
// and most of those paint nothing. So from such a clip on, all that changes the view's state waits, in
// its order, for the next drawing (willDraw), and restore() drops what is still waiting since its save().
// app_server gets the calls it would get without this, in the same order. Only what comes between the
// last drawing in a state and its end is missing. So nothing has to be worked out again (transform, fill
// rule, order of the clips), and there are never more masks than without it.
//
// While nothing waits, calls go to the view at once. So a drawing method may use m_view directly after
// willDraw(); anything else that changes the view's state has to use changeView, and what reads it from
// app_server has to call sendWaitingCalls first.
template<typename Call> void GraphicsContextHaiku::changeView(Call&& call)
{
    if (m_waitingCalls.isEmpty()) {
        call(*m_view);
        if (m_keptCalls) // the state it is made in goes away after the drawing
            m_keptCalls->append({ std::forward<Call>(call) });
        return;
    }
    addWaitingCall({ std::forward<Call>(call) });
}

// All that waits goes through here. A page can change the state of a canvas for ever without drawing:
// what waits is sent when it gets too much, and the waiting begins anew with this call.
void GraphicsContextHaiku::addWaitingCall(WaitingCall&& waiting)
{
    static constexpr size_t mostWaitingCalls = 1024;
    if (m_waitingCalls.isEmpty())
        m_replayedCalls = m_replayedSoftCalls = 0;
    if (m_waitingCalls.size() >= mostWaitingCalls)
        sendWaitingCalls();
    m_waitingCalls.append(WTF::move(waiting));
}

// app_server keeps each of these clips as a mask that refers to the one before it, and handles long
// chains of masks recursively. Pages nest a few. So there is a limit, after which a clip only goes to a
// box that contains it, which is a region and no mask: too much may be visible then, but nothing is
// missing. The count belongs to the state of the view, like the masks: save() and restore() carry it, and
// the view of a layer starts without any.
#ifndef HAIKU_MOST_MASK_CLIPS
#define HAIKU_MOST_MASK_CLIPS 200 // tests build with less
#endif
bool GraphicsContextHaiku::mayAddMaskClip()
{
    if (m_cached.maskClips >= HAIKU_MOST_MASK_CLIPS)
        return false;
    m_cached.maskClips++;
    return true;
}

// A box that contains the shape, empty if a number in it is none. BShape::Bounds() does not do for arcs: it takes their radii for points.
static FloatRect boxContaining(BShape& shape)
{
    class Box final : public BShapeIterator {
    public:
        status_t IterateMoveTo(BPoint* point) final { m_first = *point; return add(1, point); }
        status_t IterateLineTo(int32 count, BPoint* points) final { return add(count, points); }
        status_t IterateBezierTo(int32 count, BPoint* points) final { return add(count * 3, points); }
        status_t IterateClose() final { m_last = m_first; return B_OK; }
        status_t IterateArcTo(float& rx, float& ry, float&, bool, bool, BPoint& end) final
        {
            // No two points of an ellipse are further apart than its longer axis. Radii that are too
            // short for the distance are made longer.
            float distance = std::hypot(end.x - m_last.x, end.y - m_last.y);
            float smaller = std::min(std::abs(rx), std::abs(ry));
            float reach = 2 * std::max(std::abs(rx), std::abs(ry)) * (smaller > 0 ? std::max(1.f, distance / (2 * smaller)) : 1) + distance + 1;
            BPoint start = m_last;
            BPoint corners[2] = { BPoint(start.x - reach, start.y - reach), BPoint(start.x + reach, start.y + reach) };
            add(2, corners);
            return add(1, &end);
        }
        FloatRect rect() const
        {
            return m_isEmpty || !m_isFinite ? FloatRect() : FloatRect(m_left, m_top, m_right - m_left, m_bottom - m_top);
        }

    private:
        status_t add(int32 count, BPoint* points)
        {
            for (int32 i = 0; i < count; i++) {
                if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y))
                    m_isFinite = false;
                m_last = points[i];
                m_left = m_isEmpty ? m_last.x : std::min(m_left, m_last.x);
                m_top = m_isEmpty ? m_last.y : std::min(m_top, m_last.y);
                m_right = m_isEmpty ? m_last.x : std::max(m_right, m_last.x);
                m_bottom = m_isEmpty ? m_last.y : std::max(m_bottom, m_last.y);
                m_isEmpty = false;
            }
            return B_OK;
        }
        BPoint m_first; // of the subpath, where closing it leads back to
        BPoint m_last;
        float m_left { 0 }, m_top { 0 }, m_right { 0 }, m_bottom { 0 };
        bool m_isEmpty { true };
        bool m_isFinite { true };
    } box;
    box.Iterate(&shape);
    return box.rect();
}

// The box of the shape's points under the transform, as app_server determines it for the mask it makes: with the radii and angles of arcs as
// if they were points, and not the box of a turned box. Empty if a number is none.
static FloatRect boxOfPoints(BShape& shape, const BAffineTransform& transform)
{
    class Box final : public BShapeIterator {
    public:
        explicit Box(const BAffineTransform& transform)
            : m_transform(transform)
        {
        }
        status_t IterateMoveTo(BPoint* point) final { return add(*point); }
        status_t IterateLineTo(int32 count, BPoint* points) final { return add(count, points); }
        status_t IterateBezierTo(int32 count, BPoint* points) final { return add(count * 3, points); }
        status_t IterateArcTo(float& rx, float& ry, float& angle, bool, bool, BPoint& end) final
        {
            add(BPoint(rx, ry));
            add(BPoint(angle, 0));
            return add(end);
        }
        FloatRect rect() const { return m_isFinite && m_left <= m_right ? FloatRect(m_left, m_top, m_right - m_left, m_bottom - m_top) : FloatRect(); }

    private:
        status_t add(int32 count, const BPoint* points)
        {
            for (int32 i = 0; i < count; i++)
                add(points[i]);
            return B_OK;
        }
        status_t add(BPoint point)
        {
            m_transform.Apply(&point);
            m_isFinite &= std::isfinite(point.x) && std::isfinite(point.y);
            m_left = std::min(m_left, point.x);
            m_top = std::min(m_top, point.y);
            m_right = std::max(m_right, point.x);
            m_bottom = std::max(m_bottom, point.y);
            return B_OK;
        }
        const BAffineTransform m_transform;
        float m_left { INFINITY }, m_top { INFINITY }, m_right { -INFINITY }, m_bottom { -INFINITY };
        bool m_isFinite { true };
    } box(transform);
    box.Iterate(&shape);
    return box.rect();
}

// Clips to whole view pixels that contain all of the box, under any transform. If the box has no area,
// nor has the shape in it, and nothing stays visible.
void GraphicsContextHaiku::clipToBox(const FloatRect& box)
{
    if (box.isEmpty()) {
        changeView([](BView& view) { view.ClipToRect(BRect()); });
        m_cached.clip = BRect();
        return;
    }

    // In view pixels, for ClipToRect() makes a mask of a turned rectangle, and nothing visible of a
    // mirrored one. Only this state's own part of the transform can be changed: if that does not undo
    // the others exactly, go without this clip, which leaves more visible, not less.
    auto undo = m_cached.base.inverse();
    if (!undo || !(BAffineTransform(m_cached.base) * BAffineTransform(*undo)).IsDilation())
        return;
    FloatRect device = viewTransform().mapRect(box);
    BRect pixels(floorf(device.x()), floorf(device.y()), ceilf(device.maxX()), ceilf(device.maxY()));
    changeView([pixels, undo = BAffineTransform(*undo), local = BAffineTransform(m_cached.local)](BView& view) {
        view.SetTransform(undo);
        view.ClipToRect(pixels);
        view.SetTransform(local);
    });
    if (m_cached.clip)
        m_cached.clip = *m_cached.clip & pixels;
}

// Whether a clip to what is inside or outside of a shape can change what is visible, by its box in view pixels alone. If not, app_server
// does not get it: a mask costs it as much as all of the shape, however much of it is in view. If nothing stays visible, it gets an empty
// region instead, once, and WebKit draws nothing any more until the state is restored.
bool GraphicsContextHaiku::mayChangeVisible(const FloatRect& pixels, Keeps keeps)
{
    if (isNothingVisible())
        return false;

    BRect visible = m_cached.clip ? *m_cached.clip : m_view->Bounds();
    if (m_cached.maskBox)
        visible = visible & *m_cached.maskBox;
    // With numbers that are none, or without an area, the shape contains nothing.
    const bool hasArea = !pixels.isEmpty() && std::isfinite(pixels.x()) && std::isfinite(pixels.y()) && std::isfinite(pixels.maxX()) && std::isfinite(pixels.maxY());

    if (keeps == Keeps::Outside) {
        // It has to take something away: a shape just beside what is visible does not. Larger numbers do not fit into app_server's.
        static constexpr float largest = 1 << 24;
        static constexpr float least = 1.f / 256;
        return hasArea && pixels.x() >= -largest && pixels.y() >= -largest && pixels.maxX() <= largest && pixels.maxY() <= largest
            && pixels.x() <= visible.right + 1 - least && pixels.y() <= visible.bottom + 1 - least
            && pixels.maxX() >= visible.left + least && pixels.maxY() >= visible.top + least;
    }

    // One pixel more on each side for the edges.
    const BRect kept(std::max(std::floor(pixels.x()) - 1, visible.left), std::max(std::floor(pixels.y()) - 1, visible.top),
        std::min(std::ceil(pixels.maxX()), visible.right), std::min(std::ceil(pixels.maxY()), visible.bottom));
    if (hasArea && kept.IsValid()) {
        m_cached.maskBox = kept;
        return true;
    }
    changeView([](BView& view) { view.ClipToRect(BRect()); });
    m_cached.clip = BRect();
    return false;
}

// For a clip that becomes an alpha mask. Returns whether it does.
bool GraphicsContextHaiku::clipToMask(Function<void(BView&)>&& call, BShape& shape, Keeps keeps)
{
    const FloatRect box = keeps == Keeps::Inside ? boxContaining(shape) : FloatRect();
    if (!mayChangeVisible(keeps == Keeps::Inside ? viewTransform().mapRect(box) : boxOfPoints(shape, viewTransform()), keeps))
        return false;
    if (mayAddMaskClip()) {
        addWaitingCall({ WTF::move(call), false, true });
        return true;
    }
    if (keeps == Keeps::Inside)
        clipToBox(box);
    return false;
}

// For a clip to a rectangle: part of the clipping region, or a mask as well if it is turned.
void GraphicsContextHaiku::changeClip(Function<void(BView&)>&& call, const FloatRect& rect, Keeps keeps)
{
    if (isNothingVisible())
        return;
    if (BAffineTransform(viewTransform()).IsDilation())
        changeView(WTF::move(call));
    else {
        // As a BRect it ends one pixel earlier, and app_server turns its corners. What is taken away has to be there by that measure, too.
        const BRect corners = keeps == Keeps::Inside ? BRect(rect.x(), rect.y(), rect.maxX(), rect.maxY()) : BRect(rect);
        BShape shape;
        shape.MoveTo(corners.LeftTop());
        shape.LineTo(corners.RightTop());
        shape.LineTo(corners.RightBottom());
        shape.LineTo(corners.LeftBottom());
        shape.Close();
        if (clipToMask(WTF::move(call), shape, keeps))
            didClipToMask();
    }
}

void GraphicsContextHaiku::sendWaitingCalls() const
{
    for (auto& waiting : std::exchange(m_waitingCalls, { }))
        waiting.call(*m_view);
}

// Called before every drawing call.
void GraphicsContextHaiku::willDraw() const
{
    sendWaitingCalls();
    m_hasPendingDrawing = true;
    if (m_bitmap)
        syncAsyncReader(*m_bitmap); // another context may still have to read the old pixels
#if ENABLE(MEDIA_SOURCE)
    if (!m_keepsHeldFills)
        sendHeldFills();
#endif
}

// Whether the mask is full in every pixel that touches the rectangle. By geometry alone: a corner of the
// rectangle that is in the box of a rounded corner has to be inside the ellipse, by a pixel, as the pixels
// at its rim are covered in part, and app_server gets the ellipse as Bezier curves.
bool GraphicsContextHaiku::RoundedClip::covers(const FloatRect& drawn) const
{
    const FloatRect& box = rect.rect();
    if (drawn.x() < std::ceil(box.x()) || drawn.y() < std::ceil(box.y()) || drawn.maxX() > std::floor(box.maxX()) || drawn.maxY() > std::floor(box.maxY()))
        return false;
    auto isInside = [](const FloatSize& radius, float fromLeft, float fromTop) { // the distances of a corner of drawn from the same corner of the box
        if (fromLeft >= radius.width() || fromTop >= radius.height())
            return true;
        const float width = radius.width() - 1, height = radius.height() - 1;
        if (width <= 0 || height <= 0)
            return false;
        const float x = (radius.width() - fromLeft) / width, y = (radius.height() - fromTop) / height;
        return x * x + y * y <= 1;
    };
    const auto& radii = rect.radii();
    const float left = drawn.x() - box.x(), top = drawn.y() - box.y(), right = box.maxX() - drawn.maxX(), bottom = box.maxY() - drawn.maxY();
    return isInside(radii.topLeft(), left, top) && isInside(radii.topRight(), right, top)
        && isInside(radii.bottomLeft(), left, bottom) && isInside(radii.bottomRight(), right, bottom);
}

// Most of what is drawn in a rounded box does not reach its corners, and there the mask changes nothing. app_server
// makes a mask as large as the shape, so for a small icon in a large box that is nearly all the work. Such a drawing
// goes to a state of its own, on top of the one it belongs to: it gets everything that waits but the masks, if all of
// them cover all of it. Afterwards that state goes away, and what waited goes on waiting, for something that needs the
// masks. If one of them is needed, all are handed over as before: in the state of its own it would be made for this
// drawing only, and again for the next one.
//
// Each such drawing sends again what waits, which is only worth it for a few. So there is a limit for all of them together,
// after which everything is handed over once, and the drawings that follow go to the view directly.
// Masks that were sent already stay. What the drawing itself changes in the state is noted and waits, too.
//
// Rectangles and bitmaps come out the same with a full mask and without one. Text and shapes do not: app_server cannot do subpixel
// antialiasing under a mask. Without it they look as they do where nothing is clipped (see drawsOnPage()).
GraphicsContextHaiku::DrawingScope::DrawingScope(GraphicsContextHaiku& context, const FloatRect& bounds, Kind kind)
    : m_context(context)
{
    // With other operators, a layer to blend or a shadow, more is touched than the bounds.
    auto& waiting = context.m_waitingCalls;
    if (waiting.isEmpty() || context.m_keptCalls || (context.hasDropShadow() && kind != Kind::Text) || context.compositeMode() != CompositeMode { CompositeOperator::SourceOver, BlendMode::Normal }) {
        context.willDraw();
        return;
    }

    FloatRect pixels = context.viewTransform().mapRect(bounds);
    const FloatRect whole(roundedIntRect(pixels));
    if (pixels != whole) { // The edges are antialiased, or rounded in some way.
        pixels = enclosingIntRect(pixels);
        pixels.inflate(1);
    }
    if (!waiting.containsIf([](auto& call) { return call.isMask; })
        || waiting.containsIf([&](auto& call) { return call.isMask && !(call.roundedClip && (kind == Kind::Video || call.roundedClip->covers(pixels))); })) {
        context.willDraw();
        return;
    }
    static constexpr size_t mostReplayedCalls = 64; // see Tools/haiku-tests/clips/many-in-box.html
    if (kind != Kind::Video) { // It is one drawing, and its mask is the dearest.
        static constexpr size_t mostReplayedSoftCalls = 4096;
        size_t& replayedCalls = kind != Kind::Shape ? context.m_replayedSoftCalls : context.m_replayedCalls;
        if (replayedCalls + waiting.size() > (kind != Kind::Shape ? mostReplayedSoftCalls : mostReplayedCalls)) {
            context.willDraw();
            return;
        }
        replayedCalls += waiting.size();
    }

    auto kept = std::exchange(waiting, { });
    context.m_view->PushState();
    m_pushedStates = 1;
    for (auto& call : kept) {
        if (call.isMask)
            continue;
        call.call(*context.m_view);
        m_pushedStates += call.isPushState;
    }
    context.m_keptCalls = WTF::move(kept);
    context.willDraw();
}

GraphicsContextHaiku::DrawingScope::~DrawingScope()
{
    if (!m_pushedStates)
        return;
    while (m_pushedStates--)
        m_context.m_view->PopState();
    ASSERT(m_context.m_waitingCalls.isEmpty());
    m_context.m_waitingCalls = *std::exchange(m_context.m_keptCalls, std::nullopt);
}

// Draws a filled rectangle with a stroked border.
void GraphicsContextHaiku::drawRect(const FloatRect& rect, float borderThickness)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("drawRect: [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    if (m_state.fillBrush().pattern())
        notImplemented();
    else if (m_state.fillBrush().gradient()) {
        m_state.fillBrush().gradient()->fill(*this, rect);
    } else
        m_view->FillRect(rect, B_SOLID_LOW);

    // TODO: Support gradients
    strokeRect(rect, borderThickness);
}

void GraphicsContextHaiku::drawNativeImage(const NativeImage& image, const FloatRect& destRect, const FloatRect& srcRect, RasterDrawingOptions options)
{
    if (isNothingVisible())
        return;
    HGTRACE(("drawNativeImage:  src([%f:%f] [%f:%f])\n", srcRect.x(), srcRect.y(), srcRect.width(), srcRect.height()));
    HGTRACE(("                 dest([%f:%f] [%f:%f])\n", destRect.x(), destRect.y(), destRect.width(), destRect.height()));
    RefPtr<BitmapRef> bitmap = image.platformImage();
    if (bitmap && imageInterpolationQualityForOptions(options) != InterpolationQuality::DoNotInterpolate && !srcRect.isEmpty()) {
        AffineTransform ctm = viewTransform();
        int levelX, levelY;
        if (auto reduced = reducedBitmapFor(*bitmap, destRect.width() * ctm.xScale() / srcRect.width(),
                destRect.height() * ctm.yScale() / srcRect.height(), levelX, levelY)) {
            FloatRect reducedSource = srcRect;
            reducedSource.scale(1.0f / (1 << levelX), 1.0f / (1 << levelY));
            drawBitmap(reduced.get(), destRect, reducedSource, options);
            return;
        }
    }
    drawBitmap(bitmap.get(), destRect, srcRect, options);
}

void GraphicsContextHaiku::drawBitmap(BitmapRef* image, const FloatRect& destRect, const FloatRect& srcRect, const RasterDrawingOptions& options)
{
    if (isNothingVisible())
        return;
    // The call has an operator and a blend mode of its own, whatever the state's are.
    std::optional<DrawingScope> drawing;
    if (options.compositeOperator() == CompositeOperator::SourceOver && options.blendMode() == BlendMode::Normal)
        drawing.emplace(*this, destRect);
    else
        willDraw();
    HGTRACE(("drawBitmap:  src([%f:%f] [%f:%f])\n", srcRect.x(), srcRect.y(), srcRect.width(), srcRect.height()));
    HGTRACE(("            dest([%f:%f] [%f:%f])\n", destRect.x(), destRect.y(), destRect.width(), destRect.height()));

    // Apply the image's operator and blend mode (background-blend-mode, canvas) for this draw only,
    // restoring through the state so m_state and the view stay in step.
    CompositeMode savedCompositeMode = compositeMode();
    SoftwareBlendScope blendScope(*this, options.blendMode(), destRect, options.compositeOperator(), alpha());
    if (blendScope.active())
        setCompositeOperation(CompositeOperator::SourceOver);
    else
        setCompositeOperation(options.compositeOperator(), options.blendMode());

    // Test using example site at
    // http://www.meyerweb.com/eric/css/edge/complexspiral/demo.html
    //m_view->SetDrawingMode(B_OP_ALPHA);

    uint32 flags = 0;

    // Default (most images) and Low also smooth, as the Cairo and Skia ports do;
    // only image-rendering: pixelated / crisp-edges asks for nearest neighbour.
    if (imageInterpolationQualityForOptions(options) != InterpolationQuality::DoNotInterpolate)
        flags |= B_FILTER_BITMAP_BILINEAR;

    auto draw = [&] {
        // DrawBitmapAsync alone lost shadows: ShadowBlur redrew its scratch buffer for the next shadow
        // before app_server had drawn it for the previous one. readAsync makes such writes wait.
        if (image && readAsync(*image))
            m_view->DrawBitmapAsync(image, BRect(srcRect), BRect(destRect), flags);
        else
            m_view->DrawBitmap(image, BRect(srcRect), BRect(destRect), flags);
    };

    const bool translucent = alpha() < 1 && !blendScope.active();
    if (translucent) {
        m_view->PushState();
        if (options.compositeOperator() == CompositeOperator::Copy)
            eraseForCopy(draw);
        applyGlobalAlphaToBitmaps();
    }
    draw();
    if (translucent)
        m_view->PopState();
    setCompositeMode(savedCompositeMode);
}

// app_server draws copy as source-over, so a translucent copy first erases what it is about to cover. With
// the same drawing call, because app_server rounds and antialiases a FillRect and a bitmap differently.
// shortcut: where the edge of the drawing or of the clip is antialiased, a pixel's color is scaled along
// with its alpha, which leaves it too dark and too translucent. Needs a source-copy mode in app_server.
template<typename Draw> void GraphicsContextHaiku::eraseForCopy(const Draw& draw)
{
    m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE_CLEAR);
    draw();
    m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
}

// app_server multiplies a bitmap's own alpha by the high color's in B_CONSTANT_ALPHA mode, which it has
// for source-over only. Between PushState and PopState, as the cached state does not see it.
void GraphicsContextHaiku::applyGlobalAlphaToBitmaps()
{
    if (alpha() == 1)
        return;
    m_view->SetHighColor(0, 0, 0, static_cast<uint8>(std::lround(alpha() * 255)));
    m_view->SetBlendingMode(B_CONSTANT_ALPHA, B_ALPHA_COMPOSITE);
}

// This is only used to draw borders.
// The line width is already accounted for, the points being not the center of
// the edges, but opposite corners of the rectangle containing the line.
void GraphicsContextHaiku::drawLine(const FloatPoint& point1, const FloatPoint& point2)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("drawline: [%f:%f] [%f:%f])\n", point1.x(), point1.y(), point2.x(), point2.y()));
    if (strokeStyle() == WebCore::StrokeStyle::NoStroke || !strokeColor().isVisible())
        return;

    BPoint start = point1;
    BPoint end = point2;
    // This test breaks for a vertical line as wide as long, but in that
    // case there's no information to tell vertical and horizontal apart.
    if (fabs(end.y - start.y - penSize()) < 1) {
        // Horizontal line
        end.y = start.y = (end.y + start.y) / 2;
        end.x--;
    } else {
        // Vertical line
        end.x = start.x = (end.x + start.x) / 2;
        end.y--;
    }
    m_view->StrokeLine(start, end, m_strokeStyle);
}

// This method is only used to draw the little circles used in lists.
void GraphicsContextHaiku::drawEllipse(const FloatRect& rect)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("drawEllipse: [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    if (m_state.fillBrush().pattern() || m_state.fillBrush().gradient() || fillColor().isVisible()) {
//        TODO: What's this shadow business?
        if (m_state.fillBrush().pattern())
            notImplemented();
        else if (m_state.fillBrush().gradient()) {
            const BGradient& gradient = m_state.fillBrush().gradient()->getHaikuGradient(alpha(), premultipliesGlobalAlpha());
            m_view->FillEllipse(rect, gradient);
        } else
            m_view->FillEllipse(rect, B_SOLID_LOW);
    }

    // TODO: Support gradients
    if (strokeStyle() != WebCore::StrokeStyle::NoStroke && strokeThickness() > 0.0f && strokeColor().isVisible())
        m_view->StrokeEllipse(rect, m_strokeStyle);
}

void GraphicsContextHaiku::strokeRect(const FloatRect& rect, float width)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("strokeRect: [%f:%f] [%f:%f] width:%f\n", rect.x(), rect.y(), rect.width(), rect.height(), width));
    if (strokeStyle() == WebCore::StrokeStyle::NoStroke || width <= 0.0f || !strokeColor().isVisible())
        return;

    float oldSize = penSize();
    setPenSize(width);
    // TODO stroke the shadow
    m_view->StrokeRect(rect, m_strokeStyle);
    setPenSize(oldSize);
}

// What a path can touch, with a pixel for its soft edge. Path::fastBoundingRect() doesn't contain all of an arc. Only asked for if something waits.
FloatRect GraphicsContextHaiku::boundsForDrawing(const Path& path, float reach) const
{
    if (!isWaiting())
        return { };
    FloatRect bounds = boxContaining(*path.platformPath());
    bounds.inflate(reach + 1);
    return bounds;
}

void GraphicsContextHaiku::strokePath(const Path& path)
{
    if (isNothingVisible())
        return;
    // A mitre can be as long as the limit allows, a square cap reaches as far as the corner of a square.
    const auto& lineMode = m_cached.lineMode;
    const float longest = !lineMode || lineMode->join == B_MITER_JOIN ? std::max(lineMode ? lineMode->miterLimit : 10.f, 1.5f) : 1.5f;
    std::optional<DrawingScope> drawing;
    if (drawsOnPage())
        drawing.emplace(*this, boundsForDrawing(path, std::max(strokeThickness(), 1.f) / 2 * longest), DrawingScope::Kind::Path);
    else
        willDraw();
    HGTRACE(("strokePath: (--todo print values)\n"));
    FloatRect strokeBounds = path.fastBoundingRect();
    strokeBounds.inflate(strokeThickness());
    SoftwareBlendScope blendScope(*this, compositeMode().blendMode, strokeBounds);
    m_view->MovePenTo(B_ORIGIN);

    // TODO: stroke the shadow (cf shadowAndStrokeCurrentCairoPath)

    if (m_state.strokeBrush().pattern())
        notImplemented();
    else if (m_state.strokeBrush().gradient()) {
        notImplemented();
//      BGradient* gradient = m_state.strokeGradient->platformGradient();
//      m_view->StrokeShape(shape(), *gradient);
    } else if (strokeColor().isVisible()) {
        m_view->StrokeShape(path.platformPath(), m_strokeStyle);
    }
}

#if ENABLE(MEDIA_SOURCE)
BView& GraphicsContextHaiku::unclippedView() const
{
    if (!m_unclippedView) {
        m_unclippedView = new BView(m_bitmap->Bounds(), "unclipped", 0, 0);
        m_bitmap->AddChild(m_unclippedView);
    }
    return *m_unclippedView;
}

// The visible pixels of a fill that can be held, if it is certain which these are and that each of them just gets the color. They may be
// none. edge: how far around it the fill is taken to reach when the masks are left out for it.
std::optional<BRect> GraphicsContextHaiku::pixelsToHold(const FloatRect& rect, const Color& color, float edge) const
{
    static constexpr float leastArea = 256 * 256; // as holding has its price, too
    const AffineTransform transform = viewTransform();
    const FloatRect pixels = transform.mapRect(rect);
    // For an opaque color copy is the same as source-over. The grounds of pages are painted so.
    const bool copies = compositeMode() == CompositeMode { CompositeOperator::Copy, BlendMode::Normal };
    if (pixels.area() < leastArea || !m_bitmap || !drawsOnPage() || !color.isOpaque() || alpha() != 1 || hasDropShadow()
        || (!copies && compositeMode() != CompositeMode { CompositeOperator::SourceOver, BlendMode::Normal })
        || m_keptCalls || !m_cached.clip || !m_cached.clipIsBox || !m_cached.roundedClips)
        return std::nullopt;
    // app_server rounds a rectangle before it scales it.
    auto isWhole = [](const FloatRect& rect) { return rect == FloatRect(roundedIntRect(rect)); };
    if (transform.b() || transform.c() || transform.a() <= 0 || transform.d() <= 0 || !isWhole(rect) || !isWhole(pixels))
        return std::nullopt;

    // Today's drawing would have the masks made, unless they cover all of it, seen or not. What comes after it must not find it otherwise,
    // for shapes have other edges under a mask. Nor does it hold under masks that app_server has already.
    const unsigned waitingMasks = std::count_if(m_waitingCalls.begin(), m_waitingCalls.end(), [](auto& call) { return call.isMask; });
    if (m_cached.maskClips != waitingMasks || (copies && waitingMasks))
        return std::nullopt;
    FloatRect reach = rect;
    reach.inflate(edge);
    const BRect all(enclosingIntRect(transform.mapRect(reach)));
    BRegion inside, rim;
    RoundedClipPainterHaiku::split(all, m_cached.roundedClips->span(), inside, rim);
    if (inside.CountRects() != 1 || inside.Frame() != all)
        return std::nullopt;
    return BRect(pixels) & *m_cached.clip & m_bitmap->Bounds();
}

void GraphicsContextHaiku::holdFill(const BRegion& pixels, const Color& color)
{
    static constexpr size_t mostHeldFills = 4;
    static constexpr int32 mostRects = 16; // of each: a drawing call for each of them
    for (auto& held : m_heldFills)
        held.pixels.Exclude(&pixels);
    std::erase_if(m_heldFills, [](auto& held) { return !held.pixels.CountRects(); });
    if (m_heldFills.size() >= mostHeldFills || std::any_of(m_heldFills.begin(), m_heldFills.end(), [](auto& held) { return held.pixels.CountRects() > mostRects; }))
        sendHeldFills();
    m_heldFills.push_back({ pixels, color });
    m_hasPendingDrawing = true;
}

// All of them, or only these pixels of them.
void GraphicsContextHaiku::sendHeldFills(const BRegion* only) const
{
    if (m_heldFills.empty())
        return;
    syncAsyncReader(*m_bitmap); // as willDraw() does
    BView& view = unclippedView();
    view.PushState();
    view.SetDrawingMode(B_OP_ALPHA);
    view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
    for (auto& held : m_heldFills) {
        BRegion pixels(held.pixels);
        if (only)
            pixels.IntersectWith(only);
        held.pixels.Exclude(&pixels);
        view.SetHighColor(held.color);
        for (int32 i = 0; i < pixels.CountRects(); i++)
            view.FillRect(pixels.RectAt(i), B_SOLID_HIGH);
    }
    view.PopState();
    std::erase_if(m_heldFills, [](auto& held) { return !held.pixels.CountRects(); });
}
#endif

void GraphicsContextHaiku::fillRect(const FloatRect& rect, const Color& color)
{
    if (isNothingVisible())
        return;
#if ENABLE(MEDIA_SOURCE)
    if (auto pixels = pixelsToHold(rect, color)) {
        if (pixels->IsValid())
            holdFill(BRegion(*pixels), color);
        return;
    }
#endif
    DrawingScope drawing(*this, rect);
    HGTRACE(("fillRect(color): [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    SoftwareBlendScope blendScope(*this, compositeMode().blendMode, rect);

    if (hasDropShadow()) {
        HGTRACE(("hasDropShadow begin\n"));
        const auto shadow = dropShadow();
        ShadowBlur contextShadow(*shadow, shadowsIgnoreTransforms());
        contextShadow.drawRectShadow(*this, FloatRoundedRect(rect));
        HGTRACE(("hasDropShadow end\n"));
    }
    
    fillRectWithColor(rect, color);
}

// Fills with the given color and the global alpha, whatever the view's high and low colors are.
void GraphicsContextHaiku::fillRectWithColor(const FloatRect& rect, const Color& baseColor)
{
    Color translucentColor;
    const Color& color = alpha() == 1 ? baseColor : (translucentColor = withGlobalAlpha(baseColor));
    DrawingScope drawing(*this, rect);
    // An opaque color just replaces the pixels, drawn source-over or copy (page backgrounds; the same
    // to app_server, see alphaFunctionFor): a plain FillRect does that and does not wait for
    // app_server. Only on whole device pixels though: app_server antialiases other edges (with
    // subpixel color fringes when that is on), which the bitmap path below does not.
    auto onWholePixels = [](const FloatRect& r) {
        return r.x() == std::round(r.x()) && r.y() == std::round(r.y()) && r.maxX() == std::round(r.maxX()) && r.maxY() == std::round(r.maxY());
    };
    const bool replaces = compositeOperation() == CompositeOperator::SourceOver || compositeOperation() == CompositeOperator::Copy;
    if (color.isOpaque() && replaces && compositeMode().blendMode == BlendMode::Normal
        && viewTransform().preservesAxisAlignment() && onWholePixels(viewTransform().mapRect(rect))) {
        rgb_color previous = highColor();
        m_view->SetHighColor(color);
        m_view->FillRect(BRect(rect), B_SOLID_HIGH);
        m_view->SetHighColor(previous);
        return;
    }

    // Other colors and operators keep the tiled bitmap, the path this port has always blended with
    // (it was written because FillRect did not follow the blending mode).
    const auto [r, g, b, a] = color.toColorTypeLossy<SRGBA<uint8_t>>().resolved();
    const uint32_t c = ((a << 24) | (r << 16) | (g << 8) | b);
    BitmapRef& bitmap = fillBitmap(c);
    auto draw = [&] {
        if (readAsync(bitmap))
            m_view->DrawTiledBitmapAsync(&bitmap, BRect(rect));
        else
            m_view->DrawTiledBitmap(&bitmap, BRect(rect));
    };
    if (compositeOperation() == CompositeOperator::Copy && !color.isOpaque())
        eraseForCopy(draw);
    draw();
}

BitmapRef& GraphicsContextHaiku::fillBitmap(uint32_t color)
{
    static constexpr size_t fillBitmapCount = 32;
    static constexpr size_t retiredFillBitmapCount = 32;
    for (auto& entry : m_fillBitmaps) {
        if (entry.color == color) {
            entry.lastUse = ++m_fillBitmapClock;
            return *entry.bitmap;
        }
    }
    // A BBitmap costs a round trip to app_server, but not a wait for the drawing queued before it.
    auto newBitmap = [] { return adoptRef(new BitmapRef(BRect(0, 0, 5, 5), B_RGBA32, false)); };
    FillBitmap* entry;
    if (m_fillBitmaps.size() < fillBitmapCount) {
        m_fillBitmaps.append({ newBitmap(), color, 0 }); // created on first use
        entry = &m_fillBitmaps.last();
    } else {
        entry = std::min_element(m_fillBitmaps.begin(), m_fillBitmaps.end(), [](auto& a, auto& b) { return a.lastUse < b.lastUse; });
        // app_server may not have drawn the old color yet: rather than wait for that (and all drawn
        // before it), keep the bitmap until the next syncAsyncReads and fill a new one.
        if (asyncReadPending(*entry->bitmap)) {
            if (m_retiredFillBitmaps.size() < retiredFillBitmapCount)
                m_retiredFillBitmaps.append(std::exchange(entry->bitmap, newBitmap()));
            else
                syncAsyncReads(); // bounds the retired ones
        }
        entry->color = color;
    }
    entry->lastUse = ++m_fillBitmapClock;
    uint32_t* bits = reinterpret_cast<uint32_t*>(entry->bitmap->Bits());
    std::fill(bits, bits + entry->bitmap->BitsLength() / 4, color);
    return *entry->bitmap;
}

void GraphicsContextHaiku::fillRect(const FloatRect& rect, RequiresClipToRect requiresClipToRect)
{
    if (isNothingVisible())
        return;
    DrawingScope drawing(*this, rect);
    HGTRACE(("fillRect: [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    SoftwareBlendScope blendScope(*this, compositeMode().blendMode, rect);
    if (RefPtr fillGradient = this->fillGradient()) {
        fillRect(rect, *fillGradient, fillGradientSpaceTransform(), requiresClipToRect);
        return;
    }    
    
    if (hasDropShadow()) {
        HGTRACE(("hasDropShadow begin\n"));
        const auto shadow = dropShadow();
        ShadowBlur contextShadow(*shadow, shadowsIgnoreTransforms());
        contextShadow.drawRectShadow(*this, FloatRoundedRect(rect));
        HGTRACE(("hasDropShadow end\n"));
    }
    fillRectWithColor(rect, state().fillBrush().color());
}

// Conic gradients are painted here and not by app_server: for years it has ignored their angle and run the colors half way around and
// back, and a version that is right takes another angle. This is the same with each.
void GraphicsContextHaiku::fillRectWithConicGradient(const FloatRect& rect, const Gradient& gradient, const Gradient::ConicData& data, const AffineTransform& gradientSpaceTransform)
{
    const FloatRect visible = intersection(rect, clipBounds());
    const auto inverse = gradientSpaceTransform.inverse();
    const auto& stops = gradient.stops().stops();
    if (visible.isEmpty() || !inverse || stops.isEmpty())
        return;

    // A page decides about these numbers, and below they become sizes and places in a table.
    const AffineTransform transform = getCTM();
    const double scaleX = transform.xScale(), scaleY = transform.yScale();
    const double numbers[] = { visible.x(), visible.y(), visible.width(), visible.height(), scaleX, scaleY, data.point0.x(), data.point0.y(), data.angleRadians,
        inverse->a(), inverse->b(), inverse->c(), inverse->d(), inverse->e(), inverse->f() };
    if (!std::ranges::all_of(numbers, [](double number) { return std::isfinite(number); }))
        return;

    // A pixel of the bitmap for each of the target, as far as that is turned or skewed about as many.
    constexpr float longest = 4096;
    const int width = std::clamp<float>(std::ceil(visible.width() * scaleX), 1, longest);
    const int height = std::clamp<float>(std::ceil(visible.height() * scaleY), 1, longest);
    Ref bitmap = adoptRef(*new BitmapRef(BRect(0, 0, width - 1, height - 1), 0, B_RGBA32));
    if (!bitmap->IsValid())
        return;

    // The colors of a full turn, at least two for each pixel along the edge.
    Vector<uint32_t> colors(std::max(256, 4 * (width + height)));
    size_t next = 0; // the first stop behind the color
    for (size_t i = 0; i < colors.size(); i++) {
        const float offset = (i + 0.5f) / colors.size();
        while (next < stops.size() && stops[next].offset <= offset)
            next++;
        rgb_color color;
        if (!next)
            color = stops.first().color;
        else if (next == stops.size())
            color = stops.last().color;
        else {
            const auto& from = stops[next - 1];
            const auto& to = stops[next];
            const float part = (offset - from.offset) / (to.offset - from.offset);
            color = interpolateColors(gradient.colorInterpolationMethod(), from.color, 1 - part, to.color, part);
        }
        colors[i] = static_cast<uint32_t>(color.alpha) << 24 | color.red << 16 | color.green << 8 | color.blue;
    }

    // From the bitmap's pixels to the gradient, in which the angle is clockwise from the top.
    AffineTransform toGradient = *inverse;
    toGradient.translate(visible.location());
    toGradient.scale(visible.width() / width, visible.height() / height);
    const float start = data.angleRadians / radiansPerTurnFloat - 0.25f;
    for (int y = 0; y < height; y++) {
        auto* pixels = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(bitmap->Bits()) + y * bitmap->BytesPerRow());
        for (int x = 0; x < width; x++) {
            const FloatPoint point = toGradient.mapPoint(FloatPoint(x + 0.5f, y + 0.5f));
            const float turn = std::atan2(point.y() - data.point0.y(), point.x() - data.point0.x()) / radiansPerTurnFloat - start;
            if (!std::isfinite(turn)) { // large numbers may still have become too large for a float
                pixels[x] = 0;
                continue;
            }
            pixels[x] = colors[std::min<size_t>((turn - std::floor(turn)) * colors.size(), colors.size() - 1)];
        }
    }
    drawBitmap(bitmap.ptr(), visible, FloatRect(0, 0, width, height), { compositeOperation(), compositeMode().blendMode });
}

void GraphicsContextHaiku::fillRect(const WebCore::FloatRect& r, const WebCore::Gradient& g, const WebCore::AffineTransform& gradientSpaceTransform, RequiresClipToRect)
{
    if (isNothingVisible())
        return;
    DrawingScope drawing(*this, r);
    HGTRACE(("fillRect(gradient): [%f:%f] [%f:%f]\n", r.x(), r.y(), r.width(), r.height()));
    SoftwareBlendScope blendScope(*this, compositeMode().blendMode, r);
    if (auto* conic = std::get_if<Gradient::ConicData>(&g.data())) {
        fillRectWithConicGradient(r, g, *conic, gradientSpaceTransform);
        return;
    }
    // No ClipToRect: FillRect already stays inside r, and an unbalanced ClipToRect here
    // clipped every later draw in this context to r.

    // TODO handle the transform
    const BGradient& gradient = g.getHaikuGradient(alpha(), premultipliesGlobalAlpha());
    auto draw = [&] {
        m_view->FillRect(r, gradient);
    };
    if (alpha() < 1 && compositeOperation() == CompositeOperator::Copy)
        eraseForCopy(draw);
    draw();
}

void GraphicsContextHaiku::fillRoundedRectImpl(const FloatRoundedRect& roundRect, const Color& color)
{
    if (isNothingVisible())
        return;
    FloatRect bounds = roundRect.rect();
    bounds.inflate(1); // its soft edge
#if ENABLE(MEDIA_SOURCE)
    // Its inside can be held, but not the corners, which are drawn as always, each in a box of whole pixels. All boxes have the same size:
    // the clipping region is cut into bands otherwise, and a curve that is drawn in two parts can come out one level different.
    BRegion inside, corners;
    if (auto pixels = pixelsToHold(roundRect.rect(), color, 1); pixels && pixels->IsValid()) {
        const AffineTransform transform = viewTransform();
        const auto& radii = roundRect.radii();
        const float width = std::ceil(std::max({ radii.topLeft().width(), radii.topRight().width(), radii.bottomLeft().width(), radii.bottomRight().width() }) * transform.a()) + 1;
        const float height = std::ceil(std::max({ radii.topLeft().height(), radii.topRight().height(), radii.bottomLeft().height(), radii.bottomRight().height() }) * transform.d()) + 1;
        FloatRect upright = transform.mapRect(roundRect.rect()), across = upright;
        corners.Set(BRect(upright));
        upright.inflateX(-width);
        across.inflateY(-height);
        if (!upright.isEmpty() && !across.isEmpty()) {
            corners.Exclude(BRect(upright));
            corners.Exclude(BRect(across));
            const BRegion visible(*pixels);
            corners.IntersectWith(&visible);
            inside = visible;
            inside.Exclude(&corners);
        }
    }
    SetForScope keepsHeldFills(m_keepsHeldFills, inside.CountRects());
#endif
    std::optional<DrawingScope> drawing;
    if (drawsOnPage())
        drawing.emplace(*this, bounds, DrawingScope::Kind::Path);
    else
        willDraw();
    HGTRACE(("fillRoundedRectImpl: [%f:%f] [%f:%f]\n", roundRect.rect().x(), roundRect.rect().y(), roundRect.rect().width(), roundRect.rect().height()));
    if (!color.isVisible())
        return;
    SoftwareBlendScope blendScope(*this, compositeMode().blendMode, roundRect.rect());

    const FloatRect& rect = roundRect.rect();
    const FloatSize& topLeft = roundRect.radii().topLeft();
    const FloatSize& topRight = roundRect.radii().topRight();
    const FloatSize& bottomLeft = roundRect.radii().bottomLeft();
    const FloatSize& bottomRight = roundRect.radii().bottomRight();

    if (hasDropShadow()) {
        HGTRACE(("hasDropShadow begin\n"));
        const auto shadow = dropShadow();
        ShadowBlur contextShadow(*shadow, shadowsIgnoreTransforms());
        contextShadow.drawRectShadow(*this, roundRect);
        HGTRACE(("hasDropShadow end\n"));
    }

    BPoint points[3];
    const float kRadiusBezierScale = 1.0f - 0.5522847498f; //  1 - (sqrt(2) - 1) * 4 / 3

    BShape shape;
    shape.MoveTo(BPoint(rect.maxX() - topRight.width(), rect.y()));
    points[0].x = rect.maxX() - kRadiusBezierScale * topRight.width();
    points[0].y = rect.y();
    points[1].x = rect.maxX();
    points[1].y = rect.y() + kRadiusBezierScale * topRight.height();
    points[2].x = rect.maxX();
    points[2].y = rect.y() + topRight.height();
    shape.BezierTo(points);
    shape.LineTo(BPoint(rect.maxX(), rect.maxY() - bottomRight.height()));
    points[0].x = rect.maxX();
    points[0].y = rect.maxY() - kRadiusBezierScale * bottomRight.height();
    points[1].x = rect.maxX() - kRadiusBezierScale * bottomRight.width();
    points[1].y = rect.maxY();
    points[2].x = rect.maxX() - bottomRight.width();
    points[2].y = rect.maxY();
    shape.BezierTo(points);
    shape.LineTo(BPoint(rect.x() + bottomLeft.width(), rect.maxY()));
    points[0].x = rect.x() + kRadiusBezierScale * bottomLeft.width();
    points[0].y = rect.maxY();
    points[1].x = rect.x();
    points[1].y = rect.maxY() - kRadiusBezierScale * bottomLeft.height();
    points[2].x = rect.x();
    points[2].y = rect.maxY() - bottomLeft.height();
    shape.BezierTo(points);
    shape.LineTo(BPoint(rect.x(), rect.y() + topLeft.height()));
    points[0].x = rect.x();
    points[0].y = rect.y() + kRadiusBezierScale * topLeft.height();
    points[1].x = rect.x() + kRadiusBezierScale * topLeft.width();
    points[1].y = rect.y();
    points[2].x = rect.x() + topLeft.width();
    points[2].y = rect.y();
    shape.BezierTo(points);
    shape.Close(); // Automatically completes the shape with the top border

    m_view->MovePenTo(B_ORIGIN);
    setHighColor(viewColor(color));
#if ENABLE(MEDIA_SOURCE)
    if (inside.CountRects()) {
        sendHeldFills(&corners);
        const BAffineTransform undo(viewTransform().inverse().value_or(AffineTransform())); // as a clip has to be in view pixels
        for (int32 i = 0; i < corners.CountRects(); i++) {
            m_view->PushState();
            m_view->SetTransform(undo);
            m_view->ClipToRect(corners.RectAt(i));
            m_view->SetTransform(BAffineTransform());
            m_view->FillShape(&shape);
            m_view->PopState();
        }
        holdFill(inside, color);
        return;
    }
#endif
    m_view->FillShape(&shape);
}

void GraphicsContextHaiku::fillRectWithRoundedHole(const FloatRect& rect, const FloatRoundedRect& roundedHoleRect, const Color& color)
{
    if (isNothingVisible())
        return;
    HGTRACE(("fillRectWithRoundedHole: [%f:%f] [%f:%f] hole: [%f:%f] [%f:%f]\n",
        rect.x(), rect.y(), rect.width(), rect.height(),
        roundedHoleRect.rect().x(), roundedHoleRect.rect().y(), roundedHoleRect.rect().width(), roundedHoleRect.rect().height()));
    Path path;
    path.addRect(rect);

    if (!roundedHoleRect.radii().isZero())
        path.addRoundedRect(roundedHoleRect);
    else
        path.addRect(roundedHoleRect.rect());

    WindRule oldFillRule = fillRule();
    Color oldFillColor = fillColor();

    setFillRule(WindRule::EvenOdd);
    setFillColor(color);

    if (hasDropShadow()) {
        HGTRACE(("hasDropShadow begin\n"));
        const auto shadow = dropShadow();
        ASSERT(shadow);
        
        ShadowBlur contextShadow(*shadow, shadowsIgnoreTransforms());
        contextShadow.drawInsetShadow(*this, rect, roundedHoleRect);
        HGTRACE(("hasDropShadow end\n"));
    }

    fillPath(path);

    setFillRule(oldFillRule);
    setFillColor(oldFillColor);
}

void GraphicsContextHaiku::fillPath(const Path& path)
{
    if (isNothingVisible())
        return;
    std::optional<DrawingScope> drawing;
    if (drawsOnPage())
        drawing.emplace(*this, boundsForDrawing(path), DrawingScope::Kind::Path);
    else
        willDraw();
#if 0
    TextStream ts;
    ts << "fillPath " << path;
    HGTRACE(("%s\n", ts.release().ascii().data()));
    FloatRect rect = path.fastBoundingRect();
    FloatSize layerSize = getCTM().mapSize(rect.size());
    FloatRect mappedRect = getCTM().mapRect(rect);
    HGTRACE(("fillPath: fastBoundingRect = [%f:%f] [%f:%f], mappedRect = [%f %f]\n",
        rect.x(), rect.y(), rect.width(), rect.height(), mappedRect.x(), mappedRect.y()));
    BRect pathBounds = BRect(0, 0, rect.width() + 1, rect.height() + 1);
    BBitmap *pathBitmap = new BBitmap(pathBounds, B_RGBA32, true, false);
    if(m_painter == nullptr) {
        m_painter = new BView(pathBounds, "painter", B_FOLLOW_ALL, B_WILL_DRAW);
    }
    if(!m_painter->Bounds().Contains(pathBounds)) {
        m_painter->ResizeTo(pathBounds.Size());
    }
    pathBitmap->AddChild(m_painter);
    pathBitmap->Lock();
    m_painter->PushState();
    m_painter->SetFillRule(fillRule() == WindRule::NonZero ? B_NONZERO : B_EVEN_ODD);
    m_painter->MovePenTo(B_ORIGIN);
    //m_painter->TranslateBy(-rect.x(), -rect.y());
    m_painter->SetDrawingMode(B_OP_ALPHA);
    m_painter->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
    
    // TODO: renderShadow

    if (m_state.fillBrush().pattern()) {
        HGTRACE(("fillPath(pattern)\n"));
        notImplemented();
    } else if (m_state.fillBrush().gradient()) {
        HGTRACE(("fillPath(gradient)\n"));
        const BGradient& gradient = m_state.fillBrush().gradient()->getHaikuGradient();
        m_painter->FillShape(path.platformPath(), gradient);
    } else {
        HGTRACE(("fillPath(else)\n"));
        m_painter->SetHighColor(m_state.fillBrush().color());
        m_painter->FillShape(path.platformPath(), B_SOLID_HIGH);
    }
    m_painter->PopState();
    pathBitmap->RemoveChild(m_painter);
    
    BlendModeGuard guard(m_view);
    m_view->SetDrawingMode(B_OP_ALPHA);
    m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
    getCTM();
    m_view->PushState();
    // FIXME: rect has negative coordinates so it writes all over memory
    m_view->ClipToRect(m_view->Frame());
    //m_view->DrawBitmap(pathBitmap, B_ORIGIN);
    m_view->PopState();
    pathBitmap->Unlock();
    delete pathBitmap;
#endif
    HGTRACE(("fillPath: (--todo print values)\n"));
    SoftwareBlendScope blendScope(*this, compositeMode().blendMode, path.fastBoundingRect());
    if (RefPtr gradient = fillGradient()) {
        if (auto* conic = std::get_if<Gradient::ConicData>(&gradient->data())) {
            GraphicsContextStateSaver stateSaver(*this);
            clipPath(path, fillRule());
            fillRectWithConicGradient(path.fastBoundingRect(), *gradient, *conic, fillGradientSpaceTransform());
            return;
        }
    }
    m_view->SetFillRule(fillRule() == WindRule::NonZero ? B_NONZERO : B_EVEN_ODD);
    m_view->MovePenTo(B_ORIGIN);

    // TODO: Render the shadow (cf shadowAndFillCurrentCairoPath)
    // Gradients and translucent colors need B_OP_ALPHA. Set it every time: BControlLook calls through
    // platformContext() may leave another mode, and setting it costs no round trip, unlike reading it.
    m_view->SetDrawingMode(B_OP_ALPHA);

    if (m_state.fillBrush().pattern())
        notImplemented();
    else if (m_state.fillBrush().gradient()) {
        const BGradient& gradient = m_state.fillBrush().gradient()->getHaikuGradient(alpha(), premultipliesGlobalAlpha());
        m_view->FillShape(path.platformPath(), gradient);
    } else
        m_view->FillShape(path.platformPath(), B_SOLID_LOW);
}

void GraphicsContextHaiku::clip(const FloatRect& rect)
{
    HGTRACE(("clip: [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    BRect r(rect);
    changeClip([r](BView& view) { view.ClipToRect(r); }, rect);
    if (!m_cached.clip)
        return; // read from app_server when needed, which then includes this clip
    // As app_server's DrawState::ClipToRect: only an axis-aligned rect narrows the clipping region
    // (anything else becomes an alpha mask, which GetClippingRegion does not report).
    BAffineTransform t = viewTransform();
    if (!r.IsValid())
        m_cached.clip = BRect();
    else if (t.IsDilation()) {
        BPoint points[2] = { r.LeftTop(), r.RightBottom() };
        t.Apply(points, 2);
        // BRegion(BRect) covers the pixels from floor(left) to ceil(right). A mirroring transform swaps
        // the points; the result must not look empty then, as clipToMask goes by it.
        BRect device(floorf(std::min(points[0].x, points[1].x)), floorf(std::min(points[0].y, points[1].y)),
            ceilf(std::max(points[0].x, points[1].x)), ceilf(std::max(points[0].y, points[1].y)));
        m_cached.clip = *m_cached.clip & device;
    }
}

void GraphicsContextHaiku::clipPath(const Path& path, WindRule windRule)
{
    HGTRACE(("clipPath: (--todo print values)\n"));
    const bool isMask = clipToMask([path, windRule, stateFillRule = fillRule()](BView& view) {
        view.SetFillRule(windRule == WindRule::EvenOdd ? B_EVEN_ODD : B_NONZERO);
        view.ClipToShape(path.platformPath());

        // The view's fill rule is the state's (didUpdateState, fillPath).
        view.SetFillRule(stateFillRule == WindRule::NonZero ? B_NONZERO : B_EVEN_ODD);
    }, *path.platformPath());
    if (isMask)
        didClipToMask();
}

/** A clip that app_server makes part of the alpha mask, and of which nothing more is known. */
void GraphicsContextHaiku::didClipToMask()
{
#if ENABLE(MEDIA_SOURCE)
    m_cached.roundedClips = std::nullopt;
#endif
}

void GraphicsContextHaiku::clipRoundedRect(const FloatRoundedRect& rect)
{
#if ENABLE(MEDIA_SOURCE)
    auto clips = m_cached.roundedClips;
#endif
    const auto maskClips = m_cached.maskClips;
    GraphicsContext::clipRoundedRect(rect); // clipPath()
    if (m_cached.maskClips == maskClips) {
        // Nothing visible, or too many: no mask was added, at most a region.
#if ENABLE(MEDIA_SOURCE)
        m_cached.roundedClips = WTF::move(clips);
#endif
        return;
    }

    // The shape is known then, unless Path::addRoundedRect() changed it (radii that do not fit) or left it out.
    const AffineTransform transform = viewTransform();
    if (rect.isEmpty() || !rect.isRenderable() || transform.b() || transform.c() || transform.a() <= 0 || transform.d() <= 0)
        return;
    auto scaled = [&](const FloatSize& radius) { return FloatSize(radius.width() * transform.a(), radius.height() * transform.d()); };
    const auto& radii = rect.radii();
    m_waitingCalls.last().roundedClip = RoundedClip { FloatRoundedRect(transform.mapRect(rect.rect()), scaled(radii.topLeft()), scaled(radii.topRight()), scaled(radii.bottomLeft()), scaled(radii.bottomRight())) };
#if ENABLE(MEDIA_SOURCE)
    if (!clips)
        return;
    const FloatRect& box = rect.rect();
    auto corner = [&](const FloatSize& radius) {
        return RoundedClipHaiku::Corner { radius.width() * transform.a(), radius.height() * transform.d() };
    };
    clips->append({ box.x() * transform.a() + transform.e(), box.y() * transform.d() + transform.f(), box.maxX() * transform.a() + transform.e(), box.maxY() * transform.d() + transform.f(),
        corner(radii.topLeft()), corner(radii.topRight()), corner(radii.bottomLeft()), corner(radii.bottomRight()) });
    m_cached.roundedClips = WTF::move(clips);
#endif
}

#if ENABLE(MEDIA_SOURCE)
bool GraphicsContextHaiku::drawOpaqueBitmapInRoundedClips(const BBitmap& bitmap, const FloatRect& rect)
{
    if (isNothingVisible())
        return true;
    // In a layer there is an opacity or a blend mode to come, and its view has not the clips from outside.
    if (!m_bitmap || !m_layers.isEmpty() || !m_cached.roundedClips
        || alpha() != 1 || compositeMode() != CompositeMode { CompositeOperator::SourceOver, BlendMode::Normal } || hasDropShadow())
        return false;
    SetForScope keepsHeldFills(m_keepsHeldFills, true); // If it is not drawn after all, they stay for what is drawn instead.
    // The painter makes small masks for the corners. Only if it cannot, the view has to have the ones that wait.
    const auto place = wholePixelsForBitmap(BAffineTransform(viewTransform()), rect);
    std::optional<DrawingScope> drawing;
    if (place && RoundedClipPainterHaiku::needsNoMask(*place, m_cached.roundedClips->span()))
        drawing.emplace(*this, rect, DrawingScope::Kind::Video);
    else
        willDraw();
    if (!m_roundedClipPainter)
        m_roundedClipPainter = makeUniqueWithoutFastMallocCheck<RoundedClipPainterHaiku>();
    return m_roundedClipPainter->draw(*m_view, unclippedView(), bitmap, rect, m_cached.roundedClips->span(), [&](const BRegion& covered) {
        for (auto& held : m_heldFills)
            held.pixels.Exclude(&covered);
        sendHeldFills();
    });
}
#endif


void GraphicsContextHaiku::clipToNativeImage(const NativeImage& nativeImage, const FloatRect& destRect)
{
    HGTRACE(("clipToNativeImage [%f:%f] [%f:%f]\n", destRect.x(), destRect.y(), destRect.width(), destRect.height()));
    if (!mayChangeVisible(viewTransform().mapRect(destRect), Keeps::Inside))
        return;
    if (!mayAddMaskClip()) {
        clipToBox(destRect); // the picture leaves nothing visible outside
        return;
    }
    sendWaitingCalls(); // the picture would record them
    BPicture picture;
    m_view->BeginPicture(&picture);
    BBitmap* bmp = nativeImage.platformImage().get();
    
	m_view->SetDrawingMode(B_OP_ALPHA);
	m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
    setHighColor(make_color(0, 0, 0, 0));
    m_view->FillRect(destRect);
    m_view->DrawBitmapAsync(bmp, destRect); // EndPicture waits for app_server to have recorded it
    m_view->EndPicture();
    // app_server sets these for the view itself, too, while it records.
    setHighColor(viewColor(m_state.strokeBrush().color()));
    m_view->SetBlendingMode(B_PIXEL_ALPHA, viewAlphaFunction());
    m_view->ClipToPicture(&picture);
    didClipToMask();
}

void GraphicsContextHaiku::resetClip()
{
    HGTRACE(("resetClip\n"));
    clip(FloatRect(m_view->Bounds()));
}


void GraphicsContextHaiku::drawPattern(const NativeImage& image, const FloatRect& destRect,
    const FloatRect& tileRect, const AffineTransform& transform,
    const FloatPoint& phase, const FloatSize& spacing, RasterDrawingOptions options)
{
    HGTRACE(("drawPattern: (--todo print values)\n"));
    drawBitmap(image.platformImage().get(), image.size(), destRect, tileRect, transform, phase, spacing, options);
}

void GraphicsContextHaiku::drawBitmap(BitmapRef* image, const WebCore::FloatSize&, const FloatRect& destRect,
    const FloatRect& tileRect, const AffineTransform&,
    const FloatPoint& phase, const FloatSize&, const RasterDrawingOptions& options)
{
    if (isNothingVisible())
        return;
    std::optional<DrawingScope> drawing;
    if (options.compositeOperator() == CompositeOperator::SourceOver && options.blendMode() == BlendMode::Normal)
        drawing.emplace(*this, destRect);
    else
        willDraw();
    HGTRACE(("drawBitmap: (--todo print values)\n"));
    if (!image->IsValid()) // If the image hasn't fully loaded.
        return;
    SoftwareBlendScope blendScope(*this, options.blendMode(), destRect, compositeOperation(), alpha());

    m_view->PushState();
    if (!blendScope.active())
        applyGlobalAlphaToBitmaps();

    m_view->ClipToRect(enclosingIntRect(destRect)); // not clip(): PopState undoes it, the cache must not see it
    float phaseOffsetX = destRect.x() - phase.x();
    float phaseOffsetY = destRect.y() - phase.y();
    // x mod w, y mod h
    phaseOffsetX -= std::trunc(phaseOffsetX / tileRect.width()) * tileRect.width();
    phaseOffsetY -= std::trunc(phaseOffsetY / tileRect.height()) * tileRect.height();
    if (readAsync(*image))
        m_view->DrawTiledBitmapAsync(image, destRect, BPoint(phaseOffsetX, phaseOffsetY));
    else
        m_view->DrawTiledBitmap(image, destRect, BPoint(phaseOffsetX, phaseOffsetY));
    m_view->PopState();
}


void GraphicsContextHaiku::clipOut(const Path& path)
{
    HGTRACE(("clipOut(path): (--todo print values)\n"));
    if (path.isEmpty())
        return;

    if (clipToMask([path](BView& view) { view.ClipToInverseShape(path.platformPath()); }, *path.platformPath(), Keeps::Outside))
        didClipToMask();
}

void GraphicsContextHaiku::clipOut(const FloatRect& rect)
{
    HGTRACE(("clipOut: [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    changeClip([r = BRect(rect)](BView& view) { view.ClipToInverseRect(r); }, rect, Keeps::Outside);
#if ENABLE(MEDIA_SOURCE)
    m_cached.clipIsBox = false;
#endif
}

void GraphicsContextHaiku::drawFocusRing(const Path& path, float width, const Color& color, float)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("drawFocusRing(path): (--todo print values)\n"));
    if (width <= 0 || !color.isVisible())
        return;

    // GTK forces this to 2, we use 1. A focus ring several pixels thick doesn't
    // look good.
    width = 1;

    setHighColor(color);
    setPenSize(width);
    m_view->StrokeShape(path.platformPath(), B_SOLID_HIGH);
}

void GraphicsContextHaiku::drawFocusRing(const Vector<FloatRect>& rects, float width, const Color& color, float)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("drawFocusRing(rects): (--todo print values)\n"));
    if (width <= 0 || !color.isVisible())
        return;

    unsigned rectCount = rects.size();
    if (rectCount <= 0)
        return;

    // GTK forces this to 2, we use 1. A focus ring several pixels thick doesn't
    // look good.
    // FIXME this still draws a focus ring that looks not so good on "details"
    // elements. Maybe we should disable that somewhere.
    width = 1;

    setHighColor(color);
    setPenSize(width);
    // FIXME: maybe we should implement this with BShape?
    for (unsigned i = 0; i < rectCount; ++i)
        m_view->StrokeRect(rects[i], B_SOLID_HIGH);
}

std::optional<GraphicsDropShadow> GraphicsContextHaiku::textShadow() const
{
    auto shadow = dropShadow();
    if (!shadow || !shadow->isVisible())
        return std::nullopt;

    float opacity = shadow->opacity * alpha();
    if (shadowsIgnoreTransforms()) {
        // A canvas: what is half transparent casts such a shadow, and the offset is in pixels, however the text is turned or scaled.
        opacity *= fillColor().alphaAsFloat();
        if (!shadow->isBlurred()) {
            AffineTransform transform = getCTM();
            transform.setE(0);
            transform.setF(0);
            auto inverse = transform.inverse();
            if (!inverse)
                return std::nullopt;
            shadow->offset = toFloatSize(inverse->mapPoint(FloatPoint(shadow->offset.width(), shadow->offset.height())));
        }
    }
    shadow->color = shadow->color.colorWithAlphaMultipliedBy(opacity);
    shadow->opacity = 1;
    return shadow;
}

void GraphicsContextHaiku::drawLinesForText(const FloatPoint& point,
    float thickness, const std::span<const FloatSegment> widths, bool printing,
    bool, WebCore::StrokeStyle style)
{
    if (isNothingVisible())
        return;
    HGTRACE(("drawLinesForText: (--todo print values)\n"));
    if (widths.empty() || style == WebCore::StrokeStyle::NoStroke)
        return;

    // As the text itself. A mask that is sent for the line under a link stays for all of the text behind it.
    std::optional<DrawingScope> drawing;
    if (drawsOnPage() && !hasDropShadow()) {
        FloatRect drawn(point, FloatSize(widths.back().end, thickness));
        drawn.inflate(std::max(thickness, 1.f) + 1);
        drawing.emplace(*this, drawn, DrawingScope::Kind::Text);
    } else
        willDraw();

    Color lineColor(strokeColor());
    FloatRect bounds = computeLineBoundsAndAntialiasingModeForText(
        FloatRect(point, FloatSize(widths.back().end, thickness)),
        printing, lineColor);
    auto shadow = textShadow();
    if (bounds.isEmpty() || (!strokeColor().isVisible() && !shadow))
        return;

    float oldSize = penSize();
    setPenSize(bounds.height());

    // TODO would be faster to use BeginLineArray/EndLineArray here
    auto draw = [&](const FloatSize& offset) {
        const float x = bounds.x() + offset.width(), y = bounds.center().y() + offset.height();
        for (const auto& width : widths)
            m_view->StrokeLine(BPoint(x + width.begin, y), BPoint(x + width.end, y));
    };
    if (shadow && shadow->isBlurred()) {
        GraphicsContextStateSaver stateSaver(*this);
        if (alpha() != 1)
            setAlpha(1); // is in the shadow's color
        ShadowBlur blur(*shadow, shadowsIgnoreTransforms());
        for (const auto& width : widths)
            blur.drawRectShadow(*this, FloatRoundedRect(FloatRect(bounds.x() + width.begin, bounds.y(), width.length(), bounds.height())));
    } else if (shadow) {
        rgb_color previous = highColor();
        setHighColor(shadow->color);
        draw(shadow->offset);
        setHighColor(previous);
    }
    if (strokeColor().isVisible()) // for a line through the text only the shadow is wanted at first
        draw({ });

    setPenSize(oldSize);
}

void GraphicsContextHaiku::drawDotsForDocumentMarker(WebCore::FloatRect const&,
	WebCore::DocumentMarkerLineStyle)
{
    HGTRACE(("drawDotsForDocumentMarker: Not Implemented\n"));
	notImplemented();
}

/* Used by canvas.clearRect. Must clear the given rectangle with transparent black. */
void GraphicsContextHaiku::clearRect(const FloatRect& rect)
{
    if (isNothingVisible())
        return;
    willDraw();
    HGTRACE(("clearRect: [%f:%f] [%f:%f]\n", rect.x(), rect.y(), rect.width(), rect.height()));
    // B_OP_COPY writes alpha 255 once a transform is set (app_server then takes the AGG path),
    // which left cleared areas opaque black, e.g. the source buffer of every CSS filter.
    // The CLEAR alpha function zeroes all four channels in both paths.
    m_view->PushState();
    m_view->SetHighColor(0, 0, 0, 255);
    m_view->SetDrawingMode(B_OP_ALPHA);
    m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE_CLEAR);
    m_view->FillRect(rect);
    m_view->PopState();
}

void GraphicsContextHaiku::setLineCap(LineCap lineCap)
{
    HGTRACE(("setLineCap: (--todo print values)\n"));
    cap_mode mode = B_BUTT_CAP;
    switch (lineCap) {
    case LineCap::Round:
        mode = B_ROUND_CAP;
        break;
    case LineCap::Square:
        mode = B_SQUARE_CAP;
        break;
    case LineCap::Butt:
    default:
        break;
    }

    CachedState::LineMode lineMode = this->lineMode();
    lineMode.cap = mode;
    setLineMode(lineMode);
}

void GraphicsContextHaiku::setLineDash(const DashArray& /*dashes*/, float /*dashOffset*/)
{
    HGTRACE(("setLineDash: Not Implemented\n"));
    // TODO this is used to draw dashed strokes in SVG, but we need app_server support
    notImplemented();
}

void GraphicsContextHaiku::setLineJoin(LineJoin lineJoin)
{
    HGTRACE(("setLineJoin: (--todo print values)\n"));
    join_mode mode = B_MITER_JOIN;
    switch (lineJoin) {
    case LineJoin::Round:
        mode = B_ROUND_JOIN;
        break;
    case LineJoin::Bevel:
        mode = B_BEVEL_JOIN;
        break;
    case LineJoin::Miter:
    default:
        break;
    }

    CachedState::LineMode lineMode = this->lineMode();
    lineMode.join = mode;
    setLineMode(lineMode);
}

void GraphicsContextHaiku::setMiterLimit(float limit)
{
    HGTRACE(("setMiterLimit: %f\n", limit));
    CachedState::LineMode lineMode = this->lineMode();
    lineMode.miterLimit = limit;
    setLineMode(lineMode);
}

AffineTransform GraphicsContextHaiku::getCTM(IncludeDeviceScale) const
{
    // Includes the states below the current one and, inside a layer, the layer's offset, so it
    // matches what WebCore set whatever state or layer it asks from.
    return AffineTransform::makeTranslation(FloatSize(m_deviceOrigin.x, m_deviceOrigin.y)) * viewTransform();
}

void GraphicsContextHaiku::setLocalTransform(const AffineTransform& transform)
{
    m_cached.local = transform;
    changeView([t = BAffineTransform(transform)](BView& view) { view.SetTransform(t); });
}

void GraphicsContextHaiku::translate(float x, float y)
{
    HGTRACE(("translate: %f, %f\n", x, y));
    if (x == 0.f && y == 0.f)
        return;

    setLocalTransform(AffineTransform(m_cached.local).translate(x, y));
}

void GraphicsContextHaiku::rotate(float radians)
{
    HGTRACE(("rotate: %f\n", radians));
    if (radians == 0.f)
        return;

    setLocalTransform(AffineTransform(m_cached.local).rotateRadians(radians));
}

void GraphicsContextHaiku::scale(const FloatSize& size)
{
    HGTRACE(("scale: %f %f\n", size.width(), size.height()));
    setLocalTransform(AffineTransform(m_cached.local).scale(size));
}

void GraphicsContextHaiku::concatCTM(const AffineTransform& transform)
{
    HGTRACE(("concatCTM: (--todo print values)\n"));
    setLocalTransform(m_cached.local * transform);
}

void GraphicsContextHaiku::setCTM(const AffineTransform& transform)
{
    HGTRACE(("setCTM: (--todo print values)\n"));
    // transform is the whole CTM (as getCTM returns it); the BView state holds only its own part.
    AffineTransform toView = AffineTransform::makeTranslation(FloatSize(-m_deviceOrigin.x, -m_deviceOrigin.y)) * transform;
    setLocalTransform(m_cached.base.inverse().value_or(AffineTransform()) * toView);
}

// Maps a WebCore composite operator and blend mode to the closest app_server alpha function.
static alpha_function alphaFunctionFor(CompositeOperator operation, BlendMode blendMode)
{
    alpha_function blending_mode = B_ALPHA_COMPOSITE;
    switch (operation) {
        case CompositeOperator::SourceOver:
            blending_mode = B_ALPHA_COMPOSITE_SOURCE_OVER;
            break;
        // PlusLighter/PlusDarker: approximations, app_server has no additive mode.
        case CompositeOperator::PlusLighter:
            blending_mode = B_ALPHA_COMPOSITE_LIGHTEN;
            break;
        case CompositeOperator::Difference:
            blending_mode = B_ALPHA_COMPOSITE_DIFFERENCE;
            break;
        case CompositeOperator::PlusDarker:
            blending_mode = B_ALPHA_COMPOSITE_DARKEN;
            break;
        case CompositeOperator::Clear:
            blending_mode = B_ALPHA_COMPOSITE_CLEAR;
            break;
        case CompositeOperator::DestinationOut:
            blending_mode = B_ALPHA_COMPOSITE_DESTINATION_OUT;
            break;
        case CompositeOperator::SourceAtop:
            blending_mode = B_ALPHA_COMPOSITE_SOURCE_ATOP;
            break;
        case CompositeOperator::SourceIn:
            blending_mode = B_ALPHA_COMPOSITE_SOURCE_IN;
            break;
        case CompositeOperator::SourceOut:
            blending_mode = B_ALPHA_COMPOSITE_SOURCE_OUT;
            break;
        case CompositeOperator::DestinationOver:
            blending_mode = B_ALPHA_COMPOSITE_DESTINATION_OVER;
            break;
        case CompositeOperator::DestinationAtop:
            blending_mode = B_ALPHA_COMPOSITE_DESTINATION_ATOP;
            break;
        case CompositeOperator::DestinationIn:
            blending_mode = B_ALPHA_COMPOSITE_DESTINATION_IN;
            break;
        case CompositeOperator::XOR:
            blending_mode = B_ALPHA_COMPOSITE_XOR;
            break;
        case CompositeOperator::Copy:
            // Approximation: app_server has no plain source-copy alpha function.
            blending_mode = B_ALPHA_COMPOSITE;
            break;
        default:
            fprintf(stderr, "GraphicsContext::setCompositeOperation: Unsupported composite operation %s\n",
                    makeUTF8CString(compositeOperatorName(operation, blendMode)).legacyCStringPointer());
    }
    // The blend modes app_server has natively override the operator; the others draw as source-over
    // here and are blended by popLayer (transparency layers, SoftwareBlendScope draws).
    switch (blendMode) {
    case BlendMode::Darken:
        blending_mode = B_ALPHA_COMPOSITE_DARKEN;
        break;
    case BlendMode::Lighten:
        blending_mode = B_ALPHA_COMPOSITE_LIGHTEN;
        break;
    case BlendMode::Difference:
        blending_mode = B_ALPHA_COMPOSITE_DIFFERENCE;
        break;
    default:
        break;
    }
    return blending_mode;
}

void GraphicsContextHaiku::didUpdateState(GraphicsContextState& state)
{
    if(state.changes().isEmpty()) {
        state.didApplyChanges();
        return;
    }
        
#ifdef TRACE_GRAPHICS_HAIKU
    TextStream ts;
    ts << "didUpdateState ";
    state.dump(ts);
    HGTRACE(("%s\n", ts.release().ascii().data()));
#endif
#if 0
        FillBrush                   = 1 << 0,
        FillRule                    = 1 << 1,

        StrokeBrush                 = 1 << 2,
        StrokeThickness             = 1 << 3,
        StrokeStyle                 = 1 << 4,
        
        Alpha                       = 1 << 8,
#endif
    if (state.changes().contains(GraphicsContextState::Change::StrokeThickness)) {
        setPenSize(state.strokeThickness());
    }
    // The view's colors include the global alpha (and with it depend on the operator, premultipliesGlobalAlpha).
    // Gradients and bitmaps get it when they are drawn (getHaikuGradient, applyGlobalAlphaToBitmaps).
    const bool alphaChanged = state.changes().contains(GraphicsContextState::Change::Alpha)
        || (alpha() < 1 && state.changes().contains(GraphicsContextState::Change::CompositeMode));
    if (alphaChanged || state.changes().contains(GraphicsContextState::Change::StrokeBrush))
        setHighColor(viewColor(state.strokeBrush().color()));
    if (state.changes().contains(GraphicsContextState::Change::StrokeStyle)) {
        switch (strokeStyle()) {
			case WebCore::StrokeStyle::DoubleStroke:
			case WebCore::StrokeStyle::WavyStroke:
                notImplemented();
                m_strokeStyle = B_SOLID_HIGH;
                break;
			case WebCore::StrokeStyle::SolidStroke:
                m_strokeStyle = B_SOLID_HIGH;
                break;
			case WebCore::StrokeStyle::DottedStroke:
                setLowColor(B_TRANSPARENT_COLOR);
                m_strokeStyle = B_MIXED_COLORS;
                break;
			case WebCore::StrokeStyle::DashedStroke:
                // FIXME: use a better dashed stroke!
                notImplemented();
                setLowColor(B_TRANSPARENT_COLOR);
                m_strokeStyle = B_MIXED_COLORS;
                break;
            case WebCore::StrokeStyle::NoStroke:
                m_strokeStyle = B_SOLID_LOW;
                break;
        }
    }
    if (alphaChanged || state.changes().contains(GraphicsContextState::Change::FillBrush))
        setLowColor(viewColor(state.fillBrush().color()));
    if (state.changes().contains(GraphicsContextState::Change::FillRule))
        changeView([rule = fillRule()](BView& view) { view.SetFillRule(rule == WindRule::NonZero ? B_NONZERO : B_EVEN_ODD); });
#if 0
        CompositeMode               = 1 << 5,
        DropShadow                  = 1 << 6,
        Style                       = 1 << 7,
#endif
    if (state.changes().contains(GraphicsContextState::Change::DropShadow)) {
        /*drawing_mode mode = B_OP_ALPHA;
        alpha_function blending_mode = B_ALPHA_COMPOSITE_SOURCE_IN;
        m_view->SetDrawingMode(mode);
        m_view->SetBlendingMode(B_PIXEL_ALPHA, blending_mode);*/
    }
    if (state.changes().contains(GraphicsContextState::Change::CompositeMode)) {
        changeView([function = viewAlphaFunction()](BView& view) {
            view.SetDrawingMode(B_OP_ALPHA);
            view.SetBlendingMode(B_PIXEL_ALPHA, function);
        });
    }
#if 0
        TextDrawingMode             = 1 << 9,
        ImageInterpolationQuality   = 1 << 10,
        
        ShouldAntialias             = 1 << 11,
        ShouldSmoothFonts           = 1 << 12,
        ShouldSubpixelQuantizeFonts = 1 << 13,
        ShadowsIgnoreTransforms     = 1 << 14,
        DrawLuminanceMask           = 1 << 15,
#endif

    state.didApplyChanges();
}

#if ENABLE(3D_RENDERING) && USE(TEXTURE_MAPPER)
TransformationMatrix GraphicsContextHaiku::get3DTransform() const
{
    // FIXME: Can we approximate the transformation better than this?
    return getCTM().toTransformationMatrix();
}

void GraphicsContextHaiku::concat3DTransform(const TransformationMatrix& transform)
{
    concatCTM(transform.toAffineTransform());
}

void GraphicsContextHaiku::set3DTransform(const TransformationMatrix& transform)
{
    setCTM(transform.toAffineTransform());
}
#endif

void GraphicsContextHaiku::beginTransparencyLayer(float opacity)
{
    HGTRACE(("beginTransparencyLayer: %f\n", opacity));
    GraphicsContext::beginTransparencyLayer(opacity);
    save(GraphicsContextState::Purpose::TransparencyLayer);
    pushLayer(opacity, compositeOperation(), compositeMode().blendMode, false);
    // As Skia does: the operator and blend mode apply to the layer as a whole when it ends, and the
    // caller's opacity replaces the global alpha (SVGImage passes that as the opacity).
    setCompositeMode({ CompositeOperator::SourceOver, BlendMode::Normal });
    if (alpha() != 1)
        setAlpha(1);
}

void GraphicsContextHaiku::beginTransparencyLayer(CompositeOperator operation, BlendMode blendMode)
{
    HGTRACE(("beginTransparencyLayer: op %d blend %d\n", (int)operation, (int)blendMode));
    GraphicsContext::beginTransparencyLayer(operation, blendMode);
    save(GraphicsContextState::Purpose::TransparencyLayer);
    pushLayer(alpha(), operation, blendMode, false);
    setCompositeMode({ CompositeOperator::SourceOver, BlendMode::Normal });
    if (alpha() != 1)
        setAlpha(1);
}

void GraphicsContextHaiku::endTransparencyLayer()
{
    HGTRACE(("endTransparencyLayer: no values\n"));
    GraphicsContext::endTransparencyLayer();
    popLayer();
    restore(GraphicsContextState::Purpose::TransparencyLayer);
}

// Not BView::BeginLayer: app_server records the layer as a BPicture and replays it at EndLayer, and
// its playback (CanvasCallbacks::PopState in ServerPicture.cpp) does not update the drawing region
// after a PopState, so a clip set and popped inside a layer kept clipping everything drawn after it
// in that layer. Any page with mix-blend-mode isolates its root in a layer, so content after the
// first clipped element vanished. Pictures also drop SetBlendingMode and cannot blend.
void GraphicsContextHaiku::pushLayer(float opacity, CompositeOperator op, BlendMode blendMode, bool drawScope, const BRect* deviceBoundsHint)
{
    // First, as the colors and the blending mode set for the layer's view depend on it (viewAlphaFunction).
    m_layers.append({ nullptr, m_view, m_targetBitmap, BRect(), opacity, op, blendMode, drawScope, m_cached, m_deviceOrigin });
    Layer& layer = m_layers.last();

    // The layer covers the clip bounds in device pixels.
    BRect rect = clipFrame();
    if (deviceBoundsHint) {
        // One pixel more on each side for antialiased edges.
        rect = rect & BRect(floorf(deviceBoundsHint->left) - 1, floorf(deviceBoundsHint->top) - 1,
            ceilf(deviceBoundsHint->right) + 1, ceilf(deviceBoundsHint->bottom) + 1);
    }

    if (rect.IsValid()) {
        int32 width = rect.IntegerWidth() + 1;
        int32 height = rect.IntegerHeight() + 1;
        if (auto bitmap = takeLayerBitmap(width, height)) {
            BView* view = bitmap->ChildAt(0);
            view->PushState(); // popLayer pops it, so a pooled view starts clean
            uint8* bits = static_cast<uint8*>(bitmap->Bits());
            for (int32 y = 0; y < height; ++y)
                memset(bits + y * bitmap->BytesPerRow(), 0, width * 4);
            // A pooled bitmap can be larger than the layer.
            view->ClipToRect(BRect(0, 0, width - 1, height - 1));

            // Carry the parent's drawing state over from WebCore's state rather than from the
            // parent BView: after the PushState in save() every BView getter is an app_server round trip.
            using Change = GraphicsContextState::Change;
            GraphicsContextState state({ Change::StrokeThickness, Change::StrokeBrush, Change::StrokeStyle, Change::FillBrush, Change::FillRule, Change::CompositeMode });
            state.mergeAllChanges(m_state);
            CachedState::LineMode lineMode = this->lineMode();
            layer.parentWaitingCalls = std::exchange(m_waitingCalls, { }); // popLayer draws into the parent
            m_view = view;
            m_cached = CachedState();
            setLineMode(lineMode);
            didUpdateState(state);
            // The whole transform of the parent's state stack becomes the layer view's transform,
            // shifted to the layer origin; getCTM adds the shift back.
            AffineTransform parentTransform = layer.parentCached.base * layer.parentCached.local;
            m_cached.base = AffineTransform();
            setLocalTransform(AffineTransform::makeTranslation(FloatSize(-rect.left, -rect.top)) * parentTransform);
            m_cached.clip = BRect(0, 0, width - 1, height - 1);
            m_deviceOrigin += rect.LeftTop();

            layer.deviceRect = rect;
            m_targetBitmap = bitmap.get();
            layer.bitmap = std::move(bitmap);
        }
    }
    // Without a bitmap (clipped out) drawing goes on into the parent, whose clip is empty.
}

void GraphicsContextHaiku::popLayer()
{
    Layer layer = m_layers.takeLast();
    if (!layer.bitmap) {
        willDraw();
        return;
    }

    m_waitingCalls.clear(); // nothing is drawn into the layer any more
    m_view->Sync(); // the layer's drawing must be done before its bits are used
    m_view->PopState();
    m_view = layer.parentView;
    m_waitingCalls = WTF::move(layer.parentWaitingCalls);
    willDraw();
    m_targetBitmap = layer.parentBitmap;
    m_cached = layer.parentCached;
    m_deviceOrigin = layer.parentDeviceOrigin;
    BBitmap* source = layer.bitmap.get();
    BRect sourceRect = layer.deviceRect.OffsetToCopy(B_ORIGIN);
    std::optional<SoftwareBlend::Mode> mode = softwareBlendMode(layer.blendMode);
    color_space space = m_targetBitmap ? m_targetBitmap->ColorSpace() : B_NO_COLOR_SPACE;

    if (mode && (space == B_RGBA32 || space == B_RGB32)) {
        // Blend in software straight into the destination bitmap, inside its clip region.
        // shortcut: clips made by ClipToShape/ClipToPicture (alpha masks: rounded and clip-path
        // clips, rotated rects) are not in GetClippingRegion and are ignored here; the layer
        // content itself is still clipped by them. Apply them as a mask if that shows up on pages.
        // No Sync(): app_server answers GetClippingRegion after drawing what was sent before it, so
        // the destination's pending drawing has landed when it returns.
        BRegion clip;
        m_view->GetClippingRegion(&clip);
        BRegion bounds(layer.deviceRect & m_targetBitmap->Bounds());
        clip.IntersectWith(&bounds);
        uint8* destination = static_cast<uint8*>(m_targetBitmap->Bits());
        int32 destinationBytesPerRow = m_targetBitmap->BytesPerRow();
        const uint8* sourceBits = static_cast<const uint8*>(source->Bits());
        int32 sourceBytesPerRow = source->BytesPerRow();
        int32 left = static_cast<int32>(layer.deviceRect.left);
        int32 top = static_cast<int32>(layer.deviceRect.top);
        for (int32 i = 0; i < clip.CountRects(); ++i) {
            clipping_rect r = clip.RectAtInt(i);
            for (int32 y = r.top; y <= r.bottom; ++y) {
                const uint8* s = sourceBits + (y - top) * sourceBytesPerRow + (r.left - left) * 4;
                uint8* d = destination + y * destinationBytesPerRow + r.left * 4;
                for (int32 x = r.left; x <= r.right; ++x, s += 4, d += 4)
                    SoftwareBlend::blendPixel(*mode, s, d, layer.opacity, space == B_RGBA32);
            }
        }
        returnLayerBitmap(WTF::move(layer.bitmap));
        return;
    }

    // Normal blend (or no readable destination: WebKitLegacy views have no bitmap; plus-lighter and
    // plus-darker): let app_server composite with the operator.
    if (layer.opacity < 1) {
        uint8 opacity = static_cast<uint8>(layer.opacity * 255);
        // Only for single draws: transparency layers (CSS opacity) stay as they are.
        const bool premultiply = layer.drawScope && needsPremultipliedSource(alphaFunctionFor(layer.op, layer.blendMode));
        for (int32 y = 0; y <= sourceRect.IntegerHeight(); ++y) {
            uint8* row = static_cast<uint8*>(source->Bits()) + y * source->BytesPerRow();
            for (int32 x = 0; x <= sourceRect.IntegerWidth(); ++x) {
                for (int32 channel = premultiply ? 0 : 3; channel < 4; ++channel)
                    row[x * 4 + channel] = row[x * 4 + channel] * opacity / 255;
            }
        }
    }
    m_view->PushState();
    // Draw in device pixels: undo the whole transform of the state stack (a pushed state's own
    // transform only adds to the ones below it).
    m_view->SetTransform(viewTransform().inverse().value_or(AffineTransform()));
    m_view->SetDrawingMode(B_OP_ALPHA);
    m_view->SetBlendingMode(B_PIXEL_ALPHA, alphaFunctionFor(layer.op, layer.blendMode));
    // The layer's drawing is done (Sync above). takeLayerBitmap and ~BitmapRef wait for this draw
    // before the bitmap is cleared or deleted.
    if (readAsync(*layer.bitmap))
        m_view->DrawBitmapAsync(source, sourceRect, layer.deviceRect);
    else
        m_view->DrawBitmap(source, sourceRect, layer.deviceRect);
    m_view->PopState();
    returnLayerBitmap(WTF::move(layer.bitmap));
}

IntRect GraphicsContextHaiku::clipBounds() const
{
    HGTRACE(("clipBounds: no values\n"));
    // This can be used by drawing code to do some early clipping (for example
    // the SVG code may skip complete parts of the image which are outside
    // the bounds).
    // So, we get the current clipping region, and convert it back to drawing
    // space by applying the reverse of the view transform.

    BRect rect = clipFrame();
    if (!rect.IsValid())
        return IntRect();

    BPoint points[4];
    points[0] = rect.LeftTop();
    points[1] = rect.RightBottom();
    points[2] = rect.LeftBottom();
    points[3] = rect.RightTop();

    BAffineTransform t = viewTransform();
    t.ApplyInverse(points, 4);

    rect.left   = std::min({points[0].x, points[1].x, points[2].x, points[3].x});
    rect.right  = std::max({points[0].x, points[1].x, points[2].x, points[3].x});
    rect.top    = std::min({points[0].y, points[1].y, points[2].y, points[3].y});
    rect.bottom = std::max({points[0].y, points[1].y, points[2].y, points[3].y});

    return IntRect(rect);
}

BRect GraphicsContextHaiku::clipFrame() const
{
    if (!m_cached.clip) {
        sendWaitingCalls();
        BRegion region;
        m_view->GetClippingRegion(&region);
        m_cached.clip = region.Frame();
    }
    return *m_cached.clip;
}

// shortcut: platformContext() users that set the high color outside a PushState/PopState pair
// (ScrollbarThemeHaiku, ThemeHaiku's DrawArrowShape) are not seen; a later fillRectWithColor puts
// back the color set here last. Low color, pen size and line mode: no such users.
void GraphicsContextHaiku::setHighColor(rgb_color color)
{
    m_cached.highColor = color;
    changeView([color](BView& view) { view.SetHighColor(color); });
}

rgb_color GraphicsContextHaiku::highColor() const
{
    if (m_cached.highColor)
        return *m_cached.highColor;
    sendWaitingCalls();
    return m_view->HighColor();
}

void GraphicsContextHaiku::setLowColor(rgb_color color)
{
    changeView([color](BView& view) { view.SetLowColor(color); });
}

void GraphicsContextHaiku::setPenSize(float size)
{
    m_cached.penSize = size;
    changeView([size](BView& view) { view.SetPenSize(size); });
}

float GraphicsContextHaiku::penSize() const
{
    if (m_cached.penSize)
        return *m_cached.penSize;
    sendWaitingCalls();
    return m_view->PenSize();
}

void GraphicsContextHaiku::setLineMode(const CachedState::LineMode& mode)
{
    m_cached.lineMode = mode;
    changeView([mode](BView& view) { view.SetLineMode(mode.cap, mode.join, mode.miterLimit); });
}

GraphicsContextHaiku::CachedState::LineMode GraphicsContextHaiku::lineMode() const
{
    if (m_cached.lineMode)
        return *m_cached.lineMode;
    sendWaitingCalls();
    return { m_view->LineCapMode(), m_view->LineJoinMode(), m_view->LineMiterLimit() }; // one round trip for the three
}


void GraphicsContextHaiku::save(GraphicsContextState::Purpose purpose)
{
    HGTRACE(("save: no values\n"));
    if (m_waitingCalls.isEmpty())
        m_view->PushState();
    else
        addWaitingCall({ [](BView& view) { view.PushState(); }, true });
    m_cachedStack.append(m_cached);
    // A pushed state starts with an identity transform on top of the current one, and the same clip.
    m_cached.base = viewTransform();
    m_cached.local = AffineTransform();
    GraphicsContext::save(purpose);
}

bool GraphicsContextHaiku::restore(GraphicsContextState::Purpose purpose)
{
    HGTRACE(("restore: no values\n"));
    if (!canRestore(purpose))
        return false;
    GraphicsContext::restore(purpose);
    // What still waits since the save() changed nothing but the state that goes away now.
    size_t pushed = m_waitingCalls.reverseFindIf([](auto& waiting) { return waiting.isPushState; });
    if (pushed != notFound)
        m_waitingCalls.shrink(pushed);
    else {
        m_waitingCalls.clear();
        m_view->PopState();
    }
    if (!m_cachedStack.isEmpty())
        m_cached = m_cachedStack.takeLast();
    return true;
}


} // namespace WebCore

