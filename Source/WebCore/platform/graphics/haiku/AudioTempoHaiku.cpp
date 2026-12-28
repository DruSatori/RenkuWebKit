/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "AudioTempoHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include <algorithm>
#include <cmath>
#include <string>
#include <wtf/StdLibExtras.h>

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

namespace WebCore {

static constexpr int channels = 2;
static constexpr int framesAtOnce = 4096;

namespace {

struct FrameDeleter {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

} // namespace

std::unique_ptr<AudioTempoHaiku> AudioTempoHaiku::create(int rate, double speed, bool preservesPitch)
{
    if (rate <= 0 || !(speed >= minimumSpeed && speed <= maximumSpeed))
        return nullptr;
    std::unique_ptr<AudioTempoHaiku> tempo(new AudioTempoHaiku);
    tempo->m_rate = rate;
    tempo->m_speed = speed;
    if (!(preservesPitch ? tempo->openFilter(rate) : tempo->openResampler(rate)))
        return nullptr;
    return tempo;
}

AudioTempoHaiku::~AudioTempoHaiku()
{
    avfilter_graph_free(&m_graph);
    swr_free(&m_resampler);
}

bool AudioTempoHaiku::openFilter(int rate)
{
    m_graph = avfilter_graph_alloc();
    if (!m_graph)
        return false;
    m_graph->nb_threads = 1;
    const std::string format = "sample_rate=" + std::to_string(rate) + ":sample_fmt=flt:channel_layout=stereo:time_base=1/" + std::to_string(rate);
    if (avfilter_graph_create_filter(&m_source, avfilter_get_by_name("abuffer"), "in", format.c_str(), nullptr, m_graph) < 0
        || avfilter_graph_create_filter(&m_sink, avfilter_get_by_name("abuffersink"), "out", nullptr, nullptr, m_graph) < 0)
        return false;
    // Above 2, one atempo would leave out parts of the sound without blending them.
    const int count = m_speed > 2 ? 2 : 1;
    AVFilterContext* last = m_source;
    // In millionths, and written as whole numbers: the decimal point would depend on the locale.
    const auto tempo = std::llround(std::pow(m_speed, 1. / count) * 1000000);
    const std::string option = std::to_string(tempo) + "/1000000";
    m_speed = std::pow(tempo / 1000000., count);
    for (int i = 0; i < count; i++) {
        AVFilterContext* filter = nullptr;
        if (avfilter_graph_create_filter(&filter, avfilter_get_by_name("atempo"), i ? "tempo2" : "tempo1", option.c_str(), nullptr, m_graph) < 0 || avfilter_link(last, 0, filter, 0) < 0)
            return false;
        last = filter;
    }
    return avfilter_link(last, 0, m_sink, 0) >= 0 && avfilter_graph_config(m_graph, nullptr) >= 0;
}

bool AudioTempoHaiku::openResampler(int rate)
{
    const int inputRate = static_cast<int>(std::lround(rate * m_speed));
    m_speed = static_cast<double>(inputRate) / rate;
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    return swr_alloc_set_opts2(&m_resampler, &stereo, AV_SAMPLE_FMT_FLT, rate, &stereo, AV_SAMPLE_FMT_FLT, inputRate, 0, nullptr) >= 0 && swr_init(m_resampler) >= 0;
}

bool AudioTempoHaiku::process(const float* samples, int64_t frames, std::vector<float>& out)
{
    while (frames > 0) {
        const int part = static_cast<int>(std::min<int64_t>(frames, framesAtOnce));
        // Its own copy: the filter keeps it for a while.
        FramePtr frame(av_frame_alloc());
        if (!frame)
            return false;
        frame->nb_samples = part;
        frame->format = AV_SAMPLE_FMT_FLT;
        frame->sample_rate = m_rate;
        frame->pts = m_framesIn;
        av_channel_layout_default(&frame->ch_layout, channels);
        if (av_frame_get_buffer(frame.get(), 0) < 0)
            return false;
        auto* data = reinterpret_cast<float*>(frame->data[0]);
        if (samples) {
            std::copy_n(samples, part * channels, data);
            samples += part * channels;
        } else
            std::fill_n(data, part * channels, 0.f);
        m_framesIn += part;
        frames -= part;
        if (m_graph) {
            if (av_buffersrc_add_frame(m_source, frame.get()) < 0 || !receive(out))
                return false;
            continue;
        }
        const int room = swr_get_out_samples(m_resampler, part);
        const size_t before = out.size();
        out.resize(before + std::max(room, 0) * channels);
        auto* to = reinterpret_cast<uint8_t*>(out.data() + before);
        const int converted = swr_convert(m_resampler, &to, room, const_cast<const uint8_t**>(frame->extended_data), part);
        out.resize(before + std::max(converted, 0) * channels);
        if (converted < 0)
            return false;
        m_framesOut += converted;
    }
    return true;
}

bool AudioTempoHaiku::receive(std::vector<float>& out)
{
    FramePtr frame(av_frame_alloc());
    while (frame) {
        const int error = av_buffersink_get_frame(m_sink, frame.get());
        if (error == AVERROR(EAGAIN) || error == AVERROR_EOF)
            return true;
        if (error < 0)
            return false;
        auto* data = reinterpret_cast<const float*>(frame->data[0]);
        out.insert(out.end(), data, data + frame->nb_samples * channels);
        m_framesOut += frame->nb_samples;
        av_frame_unref(frame.get());
    }
    return false;
}

bool AudioTempoHaiku::finish(std::vector<float>& out)
{
    bool isGood = true;
    if (m_graph)
        isGood = av_buffersrc_add_frame(m_source, nullptr) >= 0 && receive(out);
    else {
        const int room = swr_get_out_samples(m_resampler, 0);
        const size_t before = out.size();
        out.resize(before + std::max(room, 0) * channels);
        auto* to = reinterpret_cast<uint8_t*>(out.data() + before);
        const int converted = swr_convert(m_resampler, &to, room, nullptr, 0);
        out.resize(before + std::max(converted, 0) * channels);
        m_framesOut += std::max(converted, 0);
    }
    // Both end some frames early or late. What is too much can only be cut as far as it was not given out before.
    const int64_t missing = std::llround(m_framesIn / m_speed) - m_framesOut;
    out.resize(std::max<int64_t>(static_cast<int64_t>(out.size()) + missing * channels, 0));
    m_framesOut += missing;
    return isGood;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
