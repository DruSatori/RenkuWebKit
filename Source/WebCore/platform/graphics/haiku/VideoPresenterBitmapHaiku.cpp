/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "VideoPresenterBitmapHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "FloatRect.h"
#include "GraphicsContextHaiku.h"
#include "MediaClockHaiku.h"
#include "VideoBitmapDrawingHaiku.h"
#include <Bitmap.h>
#include <wtf/MainThread.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

/** @brief The pixels as a BBitmap. */
class BitmapHaiku final : public VideoConverterHaiku::Bitmap {
public:
    static std::unique_ptr<VideoConverterHaiku::Bitmap> create(int width, int height)
    {
        std::unique_ptr<BitmapHaiku> bitmap(new BitmapHaiku(width, height));
        if (bitmap->m_bitmap.InitCheck() != B_OK || !bitmap->m_bitmap.Bits())
            return nullptr;
        return bitmap;
    }

    const BBitmap& bitmap() const { return m_bitmap; }

private:
    // swscale's SIMD loops may write past the end of a row, up to the stride.
    BitmapHaiku(int width, int height)
        : m_bitmap(BRect(0, 0, width - 1, height - 1), 0, B_RGB32, ((width * 4 + 63) & ~63) + 64)
    {
    }

    uint8_t* bits() final { return static_cast<uint8_t*>(m_bitmap.Bits()); }
    size_t bytesPerRow() const final { return m_bitmap.BytesPerRow(); }

    BBitmap m_bitmap;
};

VideoPresenterBitmapHaiku::VideoPresenterBitmapHaiku(ShownHandler&& shownHandler, Function<void()>&& repaint)
    : m_shownHandler(WTF::move(shownHandler))
    , m_repaint(WTF::move(repaint))
{
    m_converter = makeUniqueWithoutFastMallocCheck<VideoConverterHaiku>(BitmapHaiku::create, [weakThis = WeakPtr { *this }](uint64_t number, auto bitmap) {
        callOnMainThread([weakThis, number, bitmap = WTF::move(bitmap)] mutable {
            if (RefPtr protectedThis = weakThis)
                protectedThis->didConvert(number, WTF::move(bitmap));
        });
    });
}

void VideoPresenterBitmapHaiku::show(std::shared_ptr<const VideoFrameHaiku> frame)
{
    assertIsMainThread();
    if (!frame) {
        cancel();
        if (std::exchange(m_bitmap, nullptr))
            m_repaint();
        return;
    }
    if (!m_isVisible)
        return;
    prepare(WTF::move(frame));
    m_next.shouldShow = true;
    if (m_next.isConverted)
        showNext();
}

void VideoPresenterBitmapHaiku::prepare(std::shared_ptr<const VideoFrameHaiku> frame)
{
    assertIsMainThread();
    ASSERT(!m_next.shouldShow);
    if (!m_isVisible || frame == m_next.frame)
        return;
    m_next = { frame }; // Gives back the bitmap of a frame that was prepared but is not shown.
    m_next.number = m_converter->convert(WTF::move(frame));
}

void VideoPresenterBitmapHaiku::cancel()
{
    assertIsMainThread();
    m_converter->cancel();
    m_next = { };
    m_paintCounter.reset();
}

void VideoPresenterBitmapHaiku::setVisible(bool isVisible)
{
    m_isVisible = isVisible;
    if (!isVisible)
        cancel();
}

void VideoPresenterBitmapHaiku::didConvert(uint64_t number, std::shared_ptr<VideoConverterHaiku::Bitmap>&& bitmap)
{
    assertIsMainThread();
    if (number != m_next.number)
        return;
    m_next.isConverted = true;
    m_next.bitmap = WTF::move(bitmap);
    if (m_next.shouldShow)
        showNext();
}

void VideoPresenterBitmapHaiku::showNext()
{
    Ref protectedThis { *this };
    auto next = std::exchange(m_next, { });
    if (!next.bitmap) {
        m_shownHandler(nullptr);
        return;
    }
    m_bitmap = WTF::move(next.bitmap);
    m_shown++;
    m_paintCounter.frameShown();
    m_repaint();
    m_shownHandler(next.frame.get());
}

void VideoPresenterBitmapHaiku::paint(GraphicsContext& context, const FloatRect& rect, PaintTarget target)
{
    if (!m_bitmap)
        return;
    int64_t start = MediaClockHaiku::systemTime();
    if (target == PaintTarget::Page)
        m_paintCounter.pagePainted(start);
    auto& bitmap = static_cast<BitmapHaiku&>(*m_bitmap).bitmap();
    // Waits until app_server has drawn it, so the converter can have the bitmap again whenever the next frame is shown.
    // The page is painted into a GraphicsContextHaiku. The only other context with a view is a BifurcatedGraphicsContext, which
    // forwards to one, and the Haiku port makes none.
    if (target != PaintTarget::Page || !context.hasPlatformContext() || !static_cast<GraphicsContextHaiku&>(context).drawOpaqueBitmapInRoundedClips(bitmap, rect))
        drawVideoBitmap(*context.platformContext(), bitmap, rect); // GraphicsContextHaiku relies on the view staying in B_OP_ALPHA
    m_paintTime += MediaClockHaiku::systemTime() - start;
    m_paints++;
}

String VideoPresenterBitmapHaiku::statistics() const
{
    auto conversion = m_converter->statistics();
    auto mean = [](int64_t microseconds, uint32_t count) {
        return count ? microseconds / 1000.0 / count : 0;
    };
    return makeString("convert "_s, mean(conversion.time, conversion.converted), " ms ("_s, conversion.converted, " frames, "_s, m_shown, " shown), draw "_s,
        mean(m_paintTime, m_paints), " ms ("_s, m_paints, " paints, "_s, m_paintCounter.missed(), " missed), at most "_s, conversion.mostBitmaps, " bitmaps"_s);
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
