/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "VideoConverterHaiku.h"
#include "VideoPaintCounterHaiku.h"
#include "VideoPresenterHaiku.h"
#include <wtf/WeakPtr.h>

namespace WebCore {

/**
 * @brief Shows video as part of the page: each frame becomes a BBitmap, drawn whenever the page is painted.
 *
 * The conversion runs on VideoConverterHaiku's thread, for one frame at a time: the next one while the current one is on
 * the screen, or the one to show if it was not prepared. app_server scales the bitmap to the video's box.
 */
class VideoPresenterBitmapHaiku final : public VideoPresenterHaiku, public CanMakeWeakPtr<VideoPresenterBitmapHaiku> {
public:
    /** @param repaint has the video's box painted again. */
    static Ref<VideoPresenterBitmapHaiku> create(ShownHandler&& shownHandler, Function<void()>&& repaint)
    {
        return adoptRef(*new VideoPresenterBitmapHaiku(WTF::move(shownHandler), WTF::move(repaint)));
    }

private:
    VideoPresenterBitmapHaiku(ShownHandler&&, Function<void()>&&);

    void show(std::shared_ptr<const VideoFrameHaiku>) final;
    void prepare(std::shared_ptr<const VideoFrameHaiku>) final;
    void cancel() final;
    void setVisible(bool) final;
    void paint(GraphicsContext&, const FloatRect&, PaintTarget) final;
    uint32_t missedFrames() const final { return m_paintCounter.missed(); }
    std::vector<int64_t> takeGaps() final { return m_paintCounter.takeGaps(); }
    Statistics statistics() const final;

    void didConvert(uint64_t number, std::shared_ptr<VideoConverterHaiku::Bitmap>&&);
    void showNext();

    const ShownHandler m_shownHandler;
    const Function<void()> m_repaint;
    std::unique_ptr<VideoConverterHaiku> m_converter;
    std::shared_ptr<VideoConverterHaiku::Bitmap> m_bitmap; /**< On the screen. */

    /** @brief The frame being got ready. */
    struct Next {
        std::shared_ptr<const VideoFrameHaiku> frame;
        uint64_t number { 0 }; /**< Of the conversion. */
        bool isConverted { false };
        std::shared_ptr<VideoConverterHaiku::Bitmap> bitmap; /**< Null once converted: it failed. */
        bool shouldShow { false }; /**< show() was called for it. */
    } m_next;
    bool m_isVisible { true };
    VideoPaintCounterHaiku m_paintCounter;

    uint32_t m_shown { 0 };
    uint32_t m_paints { 0 };
    int64_t m_paintTime { 0 }; /**< Microseconds. */
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
