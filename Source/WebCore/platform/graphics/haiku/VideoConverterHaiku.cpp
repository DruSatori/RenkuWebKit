/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "VideoConverterHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "MediaClockHaiku.h"
#include "VideoThreadHaiku.h"
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>
#include <wtf/StdLibExtras.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace WebCore {

/** @brief The bitmaps, all of one size, for using them again. Lives as long as one of them. */
class VideoConverterHaiku::Pool : public std::enable_shared_from_this<Pool> {
public:
    explicit Pool(BitmapFactory&& factory)
        : m_factory(WTF::move(factory))
    {
    }

    /** @brief A bitmap of this size; null if there cannot be one or the pool was closed. Waits while all are in use. */
    std::shared_ptr<Bitmap> take(int width, int height)
    {
        std::unique_ptr<Bitmap> bitmap;
        std::vector<std::unique_ptr<Bitmap>> outdated; // Freed without the lock.
        {
            std::unique_lock locker { m_lock };
            if (width != m_width || height != m_height) {
                outdated.swap(m_free);
                m_alive -= outdated.size();
                m_width = width;
                m_height = height;
            }
            m_changed.wait(locker, [&] {
                return m_isClosed || !m_free.empty() || m_alive < maximumBitmaps;
            });
            if (m_isClosed)
                return nullptr;
            if (!m_free.empty()) {
                bitmap = WTF::move(m_free.back());
                m_free.pop_back();
            } else
                m_most = std::max(m_most, ++m_alive);
        }
        outdated.clear();
        if (!bitmap)
            bitmap = m_factory(width, height);
        if (!bitmap) {
            std::lock_guard locker { m_lock };
            m_alive--;
            return nullptr;
        }
        return { bitmap.release(), [pool = shared_from_this(), width, height](Bitmap* returned) {
            pool->giveBack(std::unique_ptr<Bitmap>(returned), width, height);
        } };
    }

    /** @brief Keeps nothing any more. */
    void close()
    {
        std::vector<std::unique_ptr<Bitmap>> free; // Freed without the lock.
        {
            std::lock_guard locker { m_lock };
            free.swap(m_free);
            m_alive -= free.size();
            m_isClosed = true;
        }
        m_changed.notify_all();
    }

    std::pair<size_t, size_t> counts() const
    {
        std::lock_guard locker { m_lock };
        return { m_alive, m_most };
    }

private:
    void giveBack(std::unique_ptr<Bitmap>&& bitmap, int width, int height)
    {
        {
            std::lock_guard locker { m_lock };
            if (!m_isClosed && width == m_width && height == m_height)
                m_free.push_back(WTF::move(bitmap));
            else
                m_alive--; // Freed by the caller, without the lock.
        }
        m_changed.notify_all();
    }

    const BitmapFactory m_factory;
    mutable std::mutex m_lock;
    std::condition_variable m_changed;
    std::vector<std::unique_ptr<Bitmap>> m_free;
    int m_width { 0 };
    int m_height { 0 };
    size_t m_alive { 0 };
    size_t m_most { 0 };
    bool m_isClosed { false };
};

/** @brief What the owner and the converter thread share. */
struct VideoConverterHaiku::State {
    State(BitmapFactory&& factory, ResultHandler&& handler)
        : handler(WTF::move(handler))
        , pool(std::make_shared<Pool>(WTF::move(factory)))
    {
    }

    const ResultHandler handler;
    const std::shared_ptr<Pool> pool;

    std::mutex lock; // For everything below.
    std::condition_variable changed;
    std::shared_ptr<const VideoFrameHaiku> frame; // To be converted next.
    uint64_t number { 0 }; // Of the last request; a cancellation counts as one.
    bool isEnding { false };
    bool hasThread { true };
    Statistics statistics;
};

/** @brief Converts @a frame at its own size. The one place that knows the library. */
static bool convertPixels(const VideoFrameHaiku& frame, VideoConverterHaiku::Bitmap& bitmap, SwsContext*& scaler)
{
    auto& data = *frame.data;
    auto format = static_cast<AVPixelFormat>(data.format);
    // The deprecated full-range formats: swscale wants the range apart.
    for (auto [full, normal] : { std::pair { AV_PIX_FMT_YUVJ420P, AV_PIX_FMT_YUV420P }, { AV_PIX_FMT_YUVJ422P, AV_PIX_FMT_YUV422P }, { AV_PIX_FMT_YUVJ444P, AV_PIX_FMT_YUV444P } }) {
        if (format == full)
            format = normal;
    }
    const AVPixFmtDescriptor* description = av_pix_fmt_desc_get(format);
    if (!description || (description->flags & AV_PIX_FMT_FLAG_HWACCEL) || !sws_isSupportedInput(format))
        return false;
    // BGRA rather than BGR0: app_server copies the fourth byte too, and a canvas would see it as transparency.
    // 8-bit 4:2:0 and 4:2:2 have direct converters, whatever the flag. For the others SWS_FAST_BILINEAR is off by up to
    // 10 levels; swscale is slow with them (FFmpeg 6.1: 18 ms for 10-bit, 27 ms for 4:4:4 at 1080p on an M1).
    scaler = sws_getCachedContext(scaler, data.width, data.height, format, data.width, data.height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!scaler)
        return false;
    const int* coefficients = sws_getCoefficients(frame.colorMatrix);
    sws_setColorspaceDetails(scaler, coefficients, frame.isFullRange, coefficients, 1, 0, 1 << 16, 1 << 16);
    uint8_t* planes[4] = { bitmap.bits() };
    int strides[4] = { static_cast<int>(bitmap.bytesPerRow()) };
    return sws_scale(scaler, data.data, data.linesize, 0, data.height, planes, strides) == data.height;
}

VideoConverterHaiku::VideoConverterHaiku(BitmapFactory&& factory, ResultHandler&& handler)
    : m_state(std::make_shared<State>(WTF::move(factory), WTF::move(handler)))
{
    auto* argument = new std::shared_ptr<State>(m_state);
    if (!startVideoThread(threadMain, argument)) {
        delete argument;
        m_state->hasThread = false; // convert() reports failure.
        return;
    }
}

VideoConverterHaiku::~VideoConverterHaiku()
{
    std::shared_ptr<const VideoFrameHaiku> frame; // Freed without the lock.
    {
        std::lock_guard locker { m_state->lock };
        m_state->isEnding = true;
        frame.swap(m_state->frame);
    }
    m_state->changed.notify_all();
    m_state->pool->close();
}

void* VideoConverterHaiku::threadMain(void* argument)
{
    std::shared_ptr<State> state;
    {
        std::unique_ptr<std::shared_ptr<State>> owned(static_cast<std::shared_ptr<State>*>(argument));
        state = WTF::move(*owned);
    }
    SwsContext* scaler = nullptr;
    std::unique_lock locker { state->lock };
    while (true) {
        state->changed.wait(locker, [&] {
            return state->isEnding || state->frame;
        });
        if (state->isEnding)
            break;
        auto frame = std::exchange(state->frame, nullptr);
        const uint64_t number = state->number;
        auto isWanted = [&] {
            return !state->isEnding && number == state->number;
        };
        locker.unlock();

        auto bitmap = state->pool->take(frame->data->width, frame->data->height);
        locker.lock();
        bool goOn = isWanted(); // It may have had to wait for the bitmap.
        locker.unlock();
        if (goOn) {
            int64_t start = MediaClockHaiku::systemTime();
            if (bitmap && !convertPixels(*frame, *bitmap, scaler))
                bitmap = nullptr;
            int64_t time = MediaClockHaiku::systemTime() - start;
            locker.lock();
            state->statistics.converted += !!bitmap;
            state->statistics.time += time;
            goOn = isWanted();
            locker.unlock();
        }
        frame = nullptr;
        if (goOn)
            state->handler(number, WTF::move(bitmap));
        bitmap = nullptr;
        locker.lock();
    }
    locker.unlock();
    sws_freeContext(scaler);
    return nullptr;
}

uint64_t VideoConverterHaiku::convert(std::shared_ptr<const VideoFrameHaiku> frame)
{
    uint64_t number;
    bool hasThread;
    {
        std::lock_guard locker { m_state->lock };
        number = ++m_state->number;
        hasThread = m_state->hasThread;
        if (hasThread)
            frame.swap(m_state->frame); // The one it replaces is freed without the lock.
    }
    if (hasThread)
        m_state->changed.notify_all();
    else
        m_state->handler(number, nullptr);
    return number;
}

void VideoConverterHaiku::cancel()
{
    std::shared_ptr<const VideoFrameHaiku> frame; // Freed without the lock.
    std::lock_guard locker { m_state->lock };
    frame.swap(m_state->frame);
    m_state->number++;
}

VideoConverterHaiku::Statistics VideoConverterHaiku::statistics() const
{
    std::lock_guard locker { m_state->lock };
    Statistics statistics = m_state->statistics;
    std::tie(statistics.bitmaps, statistics.mostBitmaps) = m_state->pool->counts();
    return statistics;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
