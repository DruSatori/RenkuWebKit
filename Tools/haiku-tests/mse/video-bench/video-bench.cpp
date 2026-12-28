/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Times what showing a video costs, per frame: decoding (libavcodec), conversion to B_RGB32 (libswscale) and, on Haiku,
// app_server drawing the frame into an offscreen bitmap, as the WebProcess does when it paints (bilinear, scaled and
// not). Nothing is paced: this is the time needed, not playback.
//
// video-bench [--threads N] [--paint-size WxH] FILE...      one line per file:
// video-bench --cpu SECONDS NAME...      (Haiku) every SECONDS, until killed: CPU time of all teams with that name, in %
// of one CPU
//
// name, frames, frame period; for each step the median and the 95th percentile in ms, and the sum as part of the period

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#if defined(__HAIKU__)
#include <Application.h>
#include <AffineTransform.h>
#include <Bitmap.h>
#include <View.h>
#endif

static double now()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Times {
    std::vector<double> values;
    double at(double part)
    {
        if (values.empty())
            return 0;
        std::sort(values.begin(), values.end());
        return values[std::min(values.size() - 1, size_t(part * values.size()))];
    }
    double mean() const
    {
        double sum = 0;
        for (double value : values)
            sum += value;
        return values.empty() ? 0 : sum / values.size();
    }
};

#if defined(__HAIKU__)
struct PageTimes {
    Times same, scaled, background, undone, undoneScaled;
};

/** @brief Draws as a WebKit page does: under a transform that moves by whole pixels. Then with that transform undone. */
static void paintAsPage(BView& view, BBitmap& bitmap, int width, int height, PageTimes& times)
{
    const BRect scaled(0, 0, width - 1, height - 1);
    auto time = [&](Times& result, auto draw) {
        view.Sync();
        const double start = now();
        draw();
        view.Sync();
        result.values.push_back(now() - start);
    };
    auto draw = [&](BRect rect) {
        view.SetDrawingMode(B_OP_COPY);
        view.DrawBitmap(&bitmap, bitmap.Bounds(), rect, B_FILTER_BITMAP_BILINEAR);
    };
    BAffineTransform moved;
    moved.TranslateBy(13, 13);
    view.PushState();
    view.SetTransform(moved);
    time(times.same, [&] { draw(bitmap.Bounds()); });
    time(times.scaled, [&] { draw(scaled); });
    time(times.background, [&] {
        // GraphicsContextHaiku::clearRect() and fillRectWithColor()
        view.SetDrawingMode(B_OP_ALPHA);
        view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE_CLEAR);
        view.SetHighColor(0, 0, 0, 255);
        view.FillRect(bitmap.Bounds());
        view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
        view.SetHighColor(255, 255, 255, 255);
        view.FillRect(bitmap.Bounds());
    });
    view.PushState();
    BAffineTransform back;
    back.TranslateBy(-13, -13);
    view.SetTransform(back);
    time(times.undone, [&] { draw(bitmap.Bounds().OffsetToCopy(13, 13)); });
    time(times.undoneScaled, [&] { draw(scaled.OffsetToCopy(13, 13)); });
    view.PopState();
    view.PopState();
}

/** @brief Prints the CPU use of teams by the name of their executable, which may be a prefix of it. */
[[noreturn]] static void watchCPU(int seconds, char** names, int count)
{
    std::map<team_id, bigtime_t> last;
    bigtime_t lastTime = system_time();
    while (true) {
        std::map<team_id, bigtime_t> now;
        std::string line;
        bigtime_t time = system_time();
        for (int i = 0; i < count; i++) {
            bigtime_t used = 0;
            team_info info;
            for (int32 cookie = 0; get_next_team_info(&cookie, &info) == B_OK;) {
                // The arguments: the path of the executable first.
                std::string path(info.args, strcspn(info.args, " "));
                if (path.substr(path.rfind('/') + 1).rfind(names[i], 0))
                    continue;
                team_usage_info usage;
                if (get_team_usage_info(info.team, B_TEAM_USAGE_SELF, &usage) != B_OK)
                    continue;
                now[info.team] = usage.user_time + usage.kernel_time;
                if (auto previous = last.find(info.team); previous != last.end())
                    used += now[info.team] - previous->second;
            }
            char text[64];
            snprintf(text, sizeof(text), " %.15s=%.0f%%", names[i], 100.0 * used / std::max<bigtime_t>(time - lastTime, 1));
            line += text;
        }
        if (!last.empty()) {
            printf("%ld%s\n", (long)real_time_clock(), line.c_str());
            fflush(stdout);
        }
        last = std::move(now);
        lastTime = time;
        snooze(seconds * 1000000ll);
    }
}
#endif

int main(int argc, char** argv)
{
#if defined(__HAIKU__)
    if (argc > 3 && !strcmp(argv[1], "--cpu"))
        watchCPU(std::max(atoi(argv[2]), 1), argv + 3, argc - 3);
#endif
    int threads = 4;
    int paintWidth = 1280, paintHeight = 720;
    std::vector<const char*> files;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--threads") && i + 1 < argc)
            threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--paint-size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &paintWidth, &paintHeight) != 2)
                return 2;
        } else
            files.push_back(argv[i]);
    }
#if defined(__HAIKU__)
    BApplication application("application/x-vnd.RenkuOS-video-bench");
    BBitmap target(BRect(0, 0, 1919, 1079), B_RGB32, true);
    BView view(target.Bounds(), "", B_FOLLOW_NONE, B_WILL_DRAW);
    target.AddChild(&view);
#endif
    printf("%-18s %6s %7s | %15s | %15s | %15s | %15s | %s\n", "clip", "frames", "period", "decode", "convert", "paint 1:1", "paint scaled", "decode+convert+paint 1:1");
    for (const char* file : files) {
        AVFormatContext* format = nullptr;
        if (avformat_open_input(&format, file, nullptr, nullptr) < 0 || avformat_find_stream_info(format, nullptr) < 0)
            return 1;
        int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (index < 0)
            return 1;
        AVStream* stream = format->streams[index];
        const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
        AVCodecContext* context = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(context, stream->codecpar);
        context->thread_count = threads;
        if (avcodec_open2(context, codec, nullptr) < 0)
            return 1;
        const int width = context->width, height = context->height;
        SwsContext* scaler = sws_getContext(width, height, context->pix_fmt, width, height, AV_PIX_FMT_BGR0, SWS_BILINEAR, nullptr, nullptr, nullptr);
        const int stride = (width * 4 + 63) & ~63;
        std::vector<uint8_t> pixels(size_t(stride) * height);
#if defined(__HAIKU__)
        BBitmap bitmap(BRect(0, 0, width - 1, height - 1), 0, B_RGB32, width * 4);
#endif
        Times decode, convert, paint, paintScaled;
#if defined(__HAIKU__)
        PageTimes page;
#endif
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        double decoding = 0;
        auto drain = [&] {
            while (true) {
                double start = now();
                int status = avcodec_receive_frame(context, frame);
                decoding += now() - start;
                if (status < 0)
                    return;
                decode.values.push_back(decoding);
                decoding = 0;
                start = now();
#if defined(__HAIKU__)
                uint8_t* data[4] = { static_cast<uint8_t*>(bitmap.Bits()) };
                int strides[4] = { bitmap.BytesPerRow() };
#else
                uint8_t* data[4] = { pixels.data() };
                int strides[4] = { stride };
#endif
                sws_scale(scaler, frame->data, frame->linesize, 0, height, data, strides);
                convert.values.push_back(now() - start);
#if defined(__HAIKU__)
                target.Lock();
                start = now();
                view.DrawBitmap(&bitmap, bitmap.Bounds(), bitmap.Bounds(), B_FILTER_BITMAP_BILINEAR);
                view.Sync();
                paint.values.push_back(now() - start);
                start = now();
                view.DrawBitmap(&bitmap, bitmap.Bounds(), BRect(0, 0, paintWidth - 1, paintHeight - 1), B_FILTER_BITMAP_BILINEAR);
                view.Sync();
                paintScaled.values.push_back(now() - start);
                paintAsPage(view, bitmap, paintWidth, paintHeight, page);
                target.Unlock();
#endif
                av_frame_unref(frame);
            }
        };
        const double begin = now();
        while (av_read_frame(format, packet) >= 0) {
            if (packet->stream_index == index) {
                double start = now();
                avcodec_send_packet(context, packet);
                decoding += now() - start;
                drain();
            }
            av_packet_unref(packet);
        }
        avcodec_send_packet(context, nullptr);
        drain();
        const double total = now() - begin;
        const double period = 1000 / av_q2d(stream->avg_frame_rate);
        const double needed = decode.mean() + convert.mean() + paint.mean();
        const char* name = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
        printf("%-18s %6zu %7.2f | %6.2f / %6.2f | %6.2f / %6.2f | %6.2f / %6.2f | %6.2f / %6.2f | mean %6.2f ms = %3.0f%% of the period; all %.0f ms\n", name, decode.values.size(), period,
            decode.at(.5), decode.at(.95), convert.at(.5), convert.at(.95), paint.at(.5), paint.at(.95), paintScaled.at(.5), paintScaled.at(.95), needed, needed / period * 100, total);
#if defined(__HAIKU__)
        printf("    under a moving transform: 1:1 %.2f, scaled %.2f, clear and white background %.2f; transform undone: 1:1 %.2f, scaled %.2f ms\n", page.same.at(.5), page.scaled.at(.5),
            page.background.at(.5), page.undone.at(.5), page.undoneScaled.at(.5));
#endif
        fflush(stdout);
        av_frame_free(&frame);
        av_packet_free(&packet);
        sws_freeContext(scaler);
        avcodec_free_context(&context);
        avformat_close_input(&format);
    }
#if defined(__HAIKU__)
    // The view is destroyed before the bitmap, and must not belong to it then.
    target.Lock();
    target.RemoveChild(&view);
    target.Unlock();
#endif
    return 0;
}
