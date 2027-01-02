/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// What libavcodec does with what comes out of a wrong key. A page can make a wrong key for any file, so this is a way to feed it
// noise behind headers that are in order. Build it with an FFmpeg that is itself built with sanitizers: see run-wrong-key.sh.
//
// WrongKeyFuzz SECONDS SEED FILE...   Encrypted files of make-fixtures.sh. In each run: one file, a key that is random or wrong in
//     one bit, for all frames or some of them, some frames left out or repeated; into a decoder set up as in VideoDecoderHaiku and
//     AudioDecoderHaiku, with 1 or 4 threads, skipping and flushing now and then. Prints the run's number first, to repeat it
//     with SECONDS 0 and that SEED.

#include "config.h"
#include "ClearKeyDecryptorHaiku.h"
#include "MediaSourceDemuxerHaiku.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace WebCore;
using Demuxer = MediaSourceDemuxerHaiku;
using Bytes = std::vector<uint8_t>;

namespace {

struct Collector final : Demuxer::Client {
    std::vector<Demuxer::Sample> samples;
    void demuxerDidParseInitializationSegment(Demuxer::InitializationSegment&&) final { }
    void demuxerDidParseSample(Demuxer::Sample&& sample) final { samples.push_back(std::move(sample)); }
};

struct Statistics {
    size_t runs { 0 };
    size_t packets { 0 };
    size_t refused { 0 };
    size_t frames { 0 };
    uint32_t sum { 0 }; // Of bytes of the frames, so that they are really read.
};

void run(const std::vector<Demuxer::Sample>& samples, uint32_t seed, Statistics& statistics)
{
    std::mt19937 random(seed);
    // The fixtures' key and the packager's rotated ones; all of them wrong, or only now and then.
    std::vector<std::pair<Bytes, Bytes>> right, wrong;
    Bytes id { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
    Bytes key { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10 };
    for (int i = 0; i < 8; i++) {
        right.emplace_back(id, key);
        Bytes other = key;
        other[random() % 16] ^= 1 << random() % 8;
        wrong.emplace_back(id, other);
        std::rotate(id.begin(), id.begin() + 1, id.end());
        std::rotate(key.begin(), key.begin() + 1, key.end());
    }
    ClearKeyDecryptorHaiku rightKeys, wrongKeys;
    rightKeys.setKeys(right);
    wrongKeys.setKeys(wrong);
    const unsigned wrongPercent = random() % 2 ? 100 : 1 + random() % 100;

    auto& parameters = *samples[0].parameters;
    const AVCodec* codec = parameters.codec_id == AV_CODEC_ID_AV1 ? avcodec_find_decoder_by_name("libdav1d") : avcodec_find_decoder(parameters.codec_id);
    AVCodecContext* context = avcodec_alloc_context3(codec);
    if (!codec || avcodec_parameters_to_context(context, &parameters) < 0)
        exit(2);
    const bool isVideo = parameters.codec_type == AVMEDIA_TYPE_VIDEO;
    if (isVideo) {
        context->max_pixels = 4096 * 2304;
        context->thread_count = random() % 2 ? 1 : 4;
    } else {
        context->pkt_timebase = { 1, 1000000 };
        context->max_samples = 65536;
        context->thread_count = 1;
    }
    if (avcodec_open2(context, codec, nullptr) < 0)
        exit(2);
    AVFrame* frame = av_frame_alloc();
    uint32_t sum = 0;
    auto receive = [&] {
        while (avcodec_receive_frame(context, frame) >= 0) {
            statistics.frames++;
            // Look at every line of it, as a converter would.
            if (isVideo) {
                for (int y = 0; y < frame->height; y++)
                    sum += frame->data[0][y * ptrdiff_t(frame->linesize[0])] + frame->data[0][y * ptrdiff_t(frame->linesize[0]) + frame->width - 1];
            } else if (frame->nb_samples > 0)
                sum += frame->extended_data[0][0] + frame->extended_data[0][frame->nb_samples - 1];
            av_frame_unref(frame);
        }
    };
    for (size_t i = random() % 4 ? 0 : random() % samples.size(); i < samples.size(); i++) {
        if (!(random() % 40))
            continue;
        if (i && !(random() % 60))
            i -= random() % std::min<size_t>(i, 10);
        auto& sample = samples[i];
        SampleDecryptorHaiku::PacketPtr packet(av_packet_clone(sample.packet.get()));
        if (sample.encryption) {
            auto& decryptor = random() % 100 < wrongPercent ? wrongKeys : rightKeys;
            decryptor.decrypt(std::move(packet), sample.encryption, [&](auto, auto&& result) { packet = std::move(result); });
        }
        context->skip_frame = isVideo && !(random() % 20) ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
        packet->pts = static_cast<int64_t>(i);
        packet->dts = AV_NOPTS_VALUE;
        statistics.packets++;
        statistics.refused += avcodec_send_packet(context, packet.get()) < 0;
        receive();
        if (!(random() % 200))
            avcodec_flush_buffers(context);
    }
    avcodec_send_packet(context, nullptr);
    receive();
    av_frame_free(&frame);
    avcodec_free_context(&context);
    statistics.runs++;
    statistics.sum += sum;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 4)
        return 2;
    av_log_set_level(AV_LOG_QUIET);
    const double limit = atof(argv[1]);
    uint32_t seed = std::stoul(argv[2]);
    std::vector<std::pair<std::string, std::vector<Demuxer::Sample>>> files;
    for (int i = 3; i < argc; i++) {
        const std::string path = argv[i];
        std::ifstream file(path, std::ios::binary);
        const Bytes data { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        Demuxer demuxer(path.ends_with(".webm") ? Demuxer::Container::WebM : Demuxer::Container::Mp4);
        Collector collector;
        if (!demuxer.append(data, collector) || collector.samples.empty()) {
            fprintf(stderr, "cannot demux %s: %s\n", path.c_str(), demuxer.errorMessage().c_str());
            return 2;
        }
        files.emplace_back(path.substr(path.rfind('/') + 1), std::move(collector.samples));
    }
    std::map<std::string, Statistics> statistics;
    const auto start = std::chrono::steady_clock::now();
    do {
        auto& [name, samples] = files[seed % files.size()];
        // What a sanitizer reports next belongs to this run.
        if (FILE* last = fopen("wrong-key-last-run.txt", "w")) {
            fprintf(last, "%u %s\n", seed, name.c_str());
            fclose(last);
        }
        run(samples, seed++, statistics[name]);
    } while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < limit);
    for (auto& [name, total] : statistics)
        printf("  %s: %zu runs, %zu packets, %zu refused, %zu frames came out (%08x)\n", name.c_str(), total.runs, total.packets, total.refused, total.frames, total.sum);
    printf("PASSED\n");
}
