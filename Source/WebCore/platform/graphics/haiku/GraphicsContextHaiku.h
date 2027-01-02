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

#pragma once

#if USE(HAIKU)

#include "AffineTransform.h"
#include "Gradient.h"
#include "GraphicsContext.h"
#include "RoundedClipHaiku.h"

#include <Bitmap.h>
#include <Region.h>
#include <View.h>

#include <memory>
#include <optional>

#include <span>
#include <stack>
#include <vector>
#include <wtf/Function.h>

namespace WebCore {

struct AsyncBitmapReader;
class BitmapRef;
class RoundedClipPainterHaiku;

// The color to draw with for a color and the global alpha. premultiplied: also scale the color channels, see
// GraphicsContextHaiku::premultipliesGlobalAlpha.
Color colorWithGlobalAlpha(const Color&, float globalAlpha, bool premultiplied);

class GraphicsContextHaiku: public GraphicsContext {
public:
    // Creates a GraphicsContext from a BView.
    //
    // The bitmap parameter is optional. If specified, it will hold a
    // reference to it to keep it alive as long as GraphicsContextHaiku is
    // alive. This is useful if you want GraphicsContextHaiku to keep a BView's
    // parent BitmapRef alive.
    //
    // NOTE: It would be nice if holding the BView would be sufficient to keep
    // the parent bitmap alive. Then we wouldn't need to accept the bitmap
    // parameter. However, it seems like we would have to write a wrapper class
    // for BView along with making BitmapRef accept and use the wrapper class.
    //
    // freshView says the view's state is the one a new BView starts with, or a single PushState on
    // top of it: no transform and no clipping region but its bounds. That saves reading them from
    // app_server.
    GraphicsContextHaiku(BView* view, RefPtr<BitmapRef> bitmap = nullptr, bool freshView = false);
    ~GraphicsContextHaiku();

    bool hasPlatformContext() const { return m_view != nullptr; }
    // Callers may draw into the view directly.
    PlatformGraphicsContext* platformContext() const { willDraw(); return m_view; }

    // Whether drawing may have been sent to app_server since the last call, which then has to land
    // (BView::Sync) before the target bitmap's pixels are read or written.
    bool takePendingDrawing() { return std::exchange(m_hasPendingDrawing, false); }
    // Waits until app_server has drawn everything sent so far (BView::Sync). Unlike a Sync on
    // platformContext(), it lets this context know its asynchronous reads are done.
    void syncDrawing();

    // No drawing in this state can change a pixel. Then none is sent, nor any further clip.
    bool isNothingVisible() const { return m_cached.clip && !m_cached.clip->IsValid(); }

    void didUpdateState(GraphicsContextState&) override;
    void drawRect(const FloatRect&, float borderThickness = 1) override;
    void drawLine(const FloatPoint&, const FloatPoint&) override;
    void drawEllipse(const FloatRect&) override;
    void fillPath(const Path&) override;
    void strokePath(const Path&) override;
    void fillRect(const FloatRect&, RequiresClipToRect) override;
    void fillRect(const FloatRect&, const Color&) override;
    void fillRect(const WebCore::FloatRect&, const WebCore::Gradient&, const WebCore::AffineTransform&, RequiresClipToRect) override;
    void fillRoundedRectImpl(const FloatRoundedRect&, const Color&) override;
    void fillRectWithRoundedHole(const FloatRect&, const FloatRoundedRect& roundedHoleRect, const Color& color);
    void clearRect(const FloatRect&) override;
    void strokeRect(const FloatRect&, float lineWidth) override;
    void setLineCap(LineCap) override;
    void setLineDash(const DashArray&, float dashOffset) override;
    void setLineJoin(LineJoin) override;
    void setMiterLimit(float) override;
    void drawNativeImage(const NativeImage&, const FloatRect& destRect, const FloatRect& srcRect, RasterDrawingOptions) override;
    void drawPattern(const NativeImage&, const FloatRect& destRect, const FloatRect& tileRect, const AffineTransform& patternTransform, const FloatPoint& phase, const FloatSize& spacing, RasterDrawingOptions = { }) override;
    void clip(const FloatRect&) override;
    void clipOut(const FloatRect&) override;
    void clipOut(const Path&) override;
    void clipPath(const Path&, WindRule = WindRule::EvenOdd) override;
    void clipRoundedRect(const FloatRoundedRect&) override;
    void clipToNativeImage(const NativeImage&, const FloatRect&) override;
    void resetClip() override;
    void drawLinesForText(const FloatPoint&, float thickness, std::span<const FloatSegment> lineSegments, bool printing, bool doubleLines = false, StrokeStyle = WebCore::StrokeStyle::SolidStroke) override;
    void drawDotsForDocumentMarker(const FloatRect&, DocumentMarkerLineStyle) override;
    void drawFocusRing(const Vector<FloatRect>&, float width, const Color&, float zoomFactor) override;
    void drawFocusRing(const Path&, float width, const Color&, float zoomFactor) override;
    void scale(const FloatSize&) override;
    void rotate(float angleInRadians) override;
    void translate(float x, float y) override;
    void concatCTM(const AffineTransform&) override;
    void setCTM(const AffineTransform&) override;
    AffineTransform getCTM(IncludeDeviceScale = PossiblyIncludeDeviceScale) const override;

    void beginTransparencyLayer(float opacity) override;
    void beginTransparencyLayer(CompositeOperator, BlendMode = BlendMode::Normal) override;
    void endTransparencyLayer() override;
    IntRect clipBounds() const override;

    void save(GraphicsContextState::Purpose = GraphicsContextState::Purpose::SaveRestore) override;
    bool restore(GraphicsContextState::Purpose = GraphicsContextState::Purpose::SaveRestore) override;

#if ENABLE(MEDIA_SOURCE)
    /**
     * @brief Draws an opaque bitmap if no more than rounded clips and regions limit it, and nothing else needs the slow way: see RoundedClipPainterHaiku.
     * @return false if not, and then nothing is drawn. If true, app_server is done with the bitmap.
     */
    bool drawOpaqueBitmapInRoundedClips(const BBitmap&, const FloatRect&);
#endif

    void drawBitmap(BitmapRef*, const FloatRect& destRect, const FloatRect& srcRect, const RasterDrawingOptions& = { });
    void drawBitmap(BitmapRef*, const FloatSize& imageSize, const FloatRect& destRect, const FloatRect& tileRect, const AffineTransform& patternTransform, const FloatPoint& phase, const FloatSize& spacing, const RasterDrawingOptions& = { });
    RefPtr<BitmapRef> m_bitmap;
        // Holds a reference to our backing bitmap. This could be a nullptr
        // and is not meant to be used directly. Use m_view instead.
    BView* m_view;
    BView* m_painter;

    // WebCore-side copy of BView state that otherwise costs an app_server round trip to read (after a
    // PushState/PopState every BView getter asks app_server). Kept in step by every call that changes it.
    struct CachedState {
        AffineTransform base; // composite transform of the BView states below the current one, in view pixels
        AffineTransform local; // the current BView state's own transform
        mutable std::optional<BRect> clip; // frame of the view's clipping region (GetClippingRegion), read once when unknown
        std::optional<rgb_color> highColor; // last set through setHighColor, unknown until then
        std::optional<float> penSize; // likewise through setPenSize
        struct LineMode {
            cap_mode cap;
            join_mode join;
            float miterLimit;
        };
        std::optional<LineMode> lineMode; // likewise through setLineMode, known for a fresh view
        std::optional<BRect> maskBox; // contains what the masks leave visible, in view pixels; none without masks that leave only a part
        unsigned maskClips { 0 }; // clips of this state and those below it that app_server keeps as masks, see mayAddMaskClip
#if ENABLE(MEDIA_SOURCE)
        // The clips that app_server has as an alpha mask, in view pixels, if all of them are rounded rectangles.
        std::optional<Vector<RoundedClipHaiku, 1>> roundedClips { Vector<RoundedClipHaiku, 1> { } };
        bool clipIsBox { true }; // the clipping region is the rectangle that clip has, if that is known
#endif
    };
    AffineTransform viewTransform() const { return m_cached.base * m_cached.local; }
    void setLocalTransform(const AffineTransform&);
    BRect clipFrame() const;
    void didClipToMask();
    void setHighColor(rgb_color);
    rgb_color highColor() const;
    void setLowColor(rgb_color);
    void setPenSize(float);
    float penSize() const;
    void setLineMode(const CachedState::LineMode&);
    CachedState::LineMode lineMode() const;
    void fillRectWithColor(const FloatRect&, const Color&);
    alpha_function viewAlphaFunction() const;
    bool premultipliesGlobalAlpha() const;
    Color withGlobalAlpha(const Color& color) const { return colorWithGlobalAlpha(color, alpha(), premultipliesGlobalAlpha()); }
    rgb_color viewColor(const Color& color) const { return alpha() == 1 ? color : withGlobalAlpha(color); }
    void applyGlobalAlphaToBitmaps();
    template<typename Draw> void eraseForCopy(const Draw&);
    // The shadow of a text or of the line under it, in its final color: the same once more, moved by the offset.
    // If it is blurred, the offset is as ShadowBlur takes it.
    std::optional<GraphicsDropShadow> textShadow() const;
    void fillRectWithConicGradient(const FloatRect&, const Gradient&, const Gradient::ConicData&, const AffineTransform& gradientSpaceTransform);
    BitmapRef& fillBitmap(uint32_t color);
    bool readAsync(BitmapRef&);
    void syncAsyncReads();
    void willDraw() const;

    // A rounded rectangle in view pixels, for a mask that changes nothing where it covers all of what is drawn.
    struct RoundedClip {
        FloatRoundedRect rect;
        bool covers(const FloatRect&) const;
    };
    // What waits for the next drawing: see changeView.
    struct WaitingCall {
        Function<void(BView&)> call;
        bool isPushState { false };
        bool isMask { false };
        std::optional<RoundedClip> roundedClip { }; // the shape of the mask, if it is known
    };
    template<typename Call> void changeView(Call&&);
    void addWaitingCall(WaitingCall&&);
    enum class Keeps : bool { Outside, Inside }; // what of the shape stays visible
    bool clipToMask(Function<void(BView&)>&&, BShape&, Keeps = Keeps::Inside);
    bool mayChangeVisible(const FloatRect& pixels, Keeps);
    void changeClip(Function<void(BView&)>&&, const FloatRect&, Keeps = Keeps::Inside);
    bool mayAddMaskClip();
    void clipToBox(const FloatRect&);
    void sendWaitingCalls() const;
    bool isWaiting() const { return !m_waitingCalls.isEmpty(); } // without that there is no need to know the bounds
    // And not on a layer, a canvas or the bitmap of a filter. Without a mask app_server uses subpixel antialiasing, whatever is below. Its
    // colors are only right on something opaque.
    bool drawsOnPage() const { return !m_isForImageBuffer && m_layers.isEmpty(); }
    bool isForImageBuffer() const { return m_isForImageBuffer; }
    void setIsForImageBuffer() { m_isForImageBuffer = true; }
    // For a drawing call that touches nothing outside of bounds: instead of willDraw(), as long as it lives. Leaves out the
    // waiting masks if each of them covers all of bounds.
    class DrawingScope {
        WTF_MAKE_NONCOPYABLE(DrawingScope);
    public:
        // Text, Path: have a limit of their own for repeated calls, as they look different under a mask: a box should not have both.
        // Text: bounds contain its shadow, if there is one.
        // Video: sees to rounded clips itself, wherever it is.
        enum class Kind : uint8_t { Shape, Path, Text, Video };
        DrawingScope(GraphicsContextHaiku&, const FloatRect& bounds, Kind = Kind::Shape);
        ~DrawingScope();
    private:
        GraphicsContextHaiku& m_context;
        unsigned m_pushedStates { 0 }; // none: the drawing goes to the view as it is
    };
    FloatRect boundsForDrawing(const Path&, float reach = 0) const;
    bool m_isForImageBuffer { false };
    std::optional<Vector<WaitingCall>> m_keptCalls; // what waits, while a DrawingScope leaves out some of it
    size_t m_replayedCalls { 0 }; // by DrawingScopes since something waits
    size_t m_replayedSoftCalls { 0 }; // likewise for text and paths
    mutable Vector<WaitingCall> m_waitingCalls; // for m_view

    CachedState m_cached;
    Vector<CachedState> m_cachedStack; // one per save()
    BPoint m_deviceOrigin; // where the current view's pixel (0, 0) is in the context's device space (layers)

    // Transparency layers are drawn by WebKit, not app_server: app_server's BeginLayer records a
    // BPicture, which cannot apply blend modes, drops SetBlendingMode, and leaks popped clips (see
    // pushLayer). Each layer is an offscreen BBitmap whose BView temporarily replaces m_view.
    struct Layer {
        RefPtr<BitmapRef> bitmap; // pooled, can be larger than deviceRect; null when clipped out
        BView* parentView;
        BBitmap* parentBitmap;
        BRect deviceRect; // the layer's area in the parent view's pixels; bitmap pixel (0, 0) is its top left
        float opacity;
        CompositeOperator op;
        BlendMode blendMode;
        bool drawScope; // a single draw call with a software blend mode, see SoftwareBlendScope
        CachedState parentCached;
        BPoint parentDeviceOrigin;
        Vector<WaitingCall> parentWaitingCalls { };
    };
    void pushLayer(float opacity, CompositeOperator, BlendMode, bool drawScope, const BRect* deviceBoundsHint = nullptr);
    void popLayer();
    Vector<Layer> m_layers;

#if ENABLE(MEDIA_SOURCE)
    mutable BView* m_unclippedView { nullptr }; // on m_bitmap, without any state: for drawOpaqueBitmapInRoundedClips and held fills
    BView& unclippedView() const;

    // A video is painted again for each of its pictures, and with it all that is below: the ground of the page, that of the player. So
    // large opaque fills wait until something else is drawn, and what an opaque video covers of them is left out. By geometry alone:
    // these are pixels that are filled for sure, and no pixel is in two of them, so that their order does not matter.
    struct HeldFill {
        BRegion pixels;
        rgb_color color;
    };
    std::optional<BRect> pixelsToHold(const FloatRect&, const Color&, float edge = 0) const;
    void holdFill(const BRegion&, const Color&);
    void sendHeldFills(const BRegion* only = nullptr) const;
    mutable std::vector<HeldFill> m_heldFills;
    bool m_keepsHeldFills { false }; // while something is drawn that sees to them itself
    std::unique_ptr<RoundedClipPainterHaiku> m_roundedClipPainter;
#endif

    mutable bool m_hasPendingDrawing { true };
    RefPtr<AsyncBitmapReader> m_asyncReader; // what the bitmaps this context draws asynchronously point to
    bool m_hasAsyncReads { false }; // a bitmap was drawn with DrawBitmapAsync since the last syncAsyncReads
    BBitmap* m_targetBitmap; // the bitmap m_view draws into, when known (needed to read pixels back)
    // 6x6 bitmaps fillRectWithColor tiles, one per color so that drawing them asynchronously needs no
    // wait for app_server; the least recently used color is replaced.
    struct FillBitmap {
        RefPtr<BitmapRef> bitmap;
        uint32_t color;
        uint64_t lastUse;
    };
    Vector<FillBitmap> m_fillBitmaps;
    uint64_t m_fillBitmapClock { 0 };
    Vector<RefPtr<BitmapRef>> m_retiredFillBitmaps; // replaced while app_server may still draw them
    pattern m_strokeStyle;
};

};

#endif
