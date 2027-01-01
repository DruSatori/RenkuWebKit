/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Host test of WebCore::MediaSourceDemuxerHaiku (Source/WebCore/platform/graphics/haiku), the FFmpeg-based MSE
// byte stream parser of the Haiku port. See run.sh.
//
// DemuxerTest mp4 --samples LIST [options] FILE...
// DemuxerTest webm [--unknown-sizes] [options] FILE...
// DemuxerTest mp4|webm --expect-error FILE...
// Options: [--expect ID:FRAMES:SYNC]... [--reordered ID]
//
// The FILEs, concatenated, are one MSE byte stream (e.g. a DASH init segment and its media segments). Checks:
// - reference: the same bytes demuxed the ordinary way (probed, seekable libavformat over the whole stream);
//   for every track the parser reports the same frames in the same order with identical PTS, DTS and sync flag;
// - MP4: every frame's duration and size, and the track's timescale, are those of LIST, the output of
//   "mp4boxes.py samples" on the same files. FFmpeg's own durations are not used: 6.1 does not report them;
// - WebM: the reference's duration wherever it has one, and every duration is > 0;
// - the result is the same whether the stream is appended in one piece, in 1000-byte pieces, byte by byte for
//   the first 5000 bytes then in 7777-byte pieces, or in 3-byte pieces;
// - WebM: frames of a track are contiguous (PTS + duration = next PTS, give or take the 1 ms timecode rounding);
// - no frame but those at the beginning of the stream has samples cut off for the encoder delay;
// - --expect: track ID has FRAMES frames of which SYNC are sync frames; --reordered: track ID has frames with
//   PTS != DTS (B-frames);
// - resetParserState() in the middle of a media segment, then appending again from that segment's start, gives
//   the reference result; a media segment without an initialization segment and garbage data are parse errors.
// --expect-error: only checks that parsing fails with a message, however the stream is split into appends.
// --unknown-sizes (WebM): the Segment and Cluster sizes are rewritten to "unknown" (same length) before parsing.

#include "config.h"
#include "MediaSourceDemuxerHaiku.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
}

using WebCore::MediaSourceDemuxerHaiku;

namespace {

struct Frame {
    int64_t pts;
    int64_t dts;
    int64_t duration;
    bool sync;
    int64_t size { 0 };
};

struct Result {
    bool ok { true };
    std::string error;
    std::vector<MediaSourceDemuxerHaiku::InitializationSegment> initializationSegments;
    std::map<uint64_t, std::vector<Frame>> frames;
    std::map<uint64_t, AVRational> timeBases;
};

int failures = 0;

void check(bool condition, const std::string& what)
{
    if (condition)
        return;
    failures++;
    fprintf(stderr, "FAIL: %s\n", what.c_str());
}

class Collector final : public MediaSourceDemuxerHaiku::Client {
public:
    explicit Collector(Result& result)
        : m_result(result)
    {
    }

    void demuxerDidParseInitializationSegment(MediaSourceDemuxerHaiku::InitializationSegment&& segment) final
    {
        m_result.initializationSegments.push_back(std::move(segment));
    }

    void demuxerDidParseSample(MediaSourceDemuxerHaiku::Sample&& sample) final
    {
        check(sample.packet && sample.packet->size > 0, "sample without data");
        size_t sideDataSize = 0;
        auto* skipped = av_packet_get_side_data(sample.packet.get(), AV_PKT_DATA_SKIP_SAMPLES, &sideDataSize);
        check(!skipped || sample.presentationTime <= 0 || !AV_RL32(skipped), "the frame at " + std::to_string(sample.presentationTime) + " loses samples at its start");
        m_result.timeBases[sample.trackID] = { sample.timeBase.numerator, sample.timeBase.denominator };
        m_result.frames[sample.trackID].push_back({ sample.presentationTime, sample.decodeTime, sample.duration, sample.isSync, sample.packet ? sample.packet->size : 0 });
    }

private:
    Result& m_result;
};

Result parse(MediaSourceDemuxerHaiku::Container container, const std::vector<uint8_t>& stream, size_t firstChunk, size_t firstChunkUntil, size_t chunk)
{
    Result result;
    Collector collector(result);
    MediaSourceDemuxerHaiku demuxer(container);
    size_t offset = 0;
    while (offset < stream.size() && result.ok) {
        size_t size = std::min(offset < firstChunkUntil ? firstChunk : chunk, stream.size() - offset);
        result.ok = demuxer.append({ stream.data() + offset, size }, collector);
        offset += size;
    }
    if (!result.ok)
        result.error = demuxer.errorMessage();
    return result;
}

struct ReferenceReader {
    const std::vector<uint8_t>* data;
    int64_t offset;

    static int read(void* opaque, uint8_t* buffer, int size)
    {
        auto& reader = *static_cast<ReferenceReader*>(opaque);
        int64_t left = static_cast<int64_t>(reader.data->size()) - reader.offset;
        if (left <= 0)
            return AVERROR_EOF;
        int count = static_cast<int>(std::min<int64_t>(size, left));
        memcpy(buffer, reader.data->data() + reader.offset, count);
        reader.offset += count;
        return count;
    }

    static int64_t seek(void* opaque, int64_t offset, int whence)
    {
        auto& reader = *static_cast<ReferenceReader*>(opaque);
        int64_t size = static_cast<int64_t>(reader.data->size());
        switch (whence & ~AVSEEK_FORCE) {
        case AVSEEK_SIZE:
            return size;
        case SEEK_SET:
            reader.offset = offset;
            break;
        case SEEK_CUR:
            reader.offset += offset;
            break;
        case SEEK_END:
            reader.offset = size + offset;
            break;
        default:
            return -1;
        }
        return reader.offset;
    }
};

/** @brief The stream demuxed the ordinary way: format probing, seekable input, the whole stream at once. Frames
 * are keyed by stream index. */
Result reference(const std::vector<uint8_t>& stream)
{
    Result result;
    ReferenceReader reader { &stream, 0 };
    auto* buffer = static_cast<uint8_t*>(av_malloc(65536));
    AVIOContext* io = avio_alloc_context(buffer, 65536, 0, &reader, &ReferenceReader::read, nullptr, &ReferenceReader::seek);
    AVFormatContext* format = avformat_alloc_context();
    format->pb = io;
    if (avformat_open_input(&format, nullptr, nullptr, nullptr) < 0) {
        result.ok = false;
        result.error = "reference: cannot open";
    } else {
        AVPacket* packet = av_packet_alloc();
        while (av_read_frame(format, packet) >= 0) {
            AVStream* stream = format->streams[packet->stream_index];
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO || stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                // Keyed by stream index: Matroska streams have no ID in libavformat.
                uint64_t id = static_cast<uint64_t>(packet->stream_index);
                result.timeBases[id] = stream->time_base;
                int64_t pts = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
                result.frames[id].push_back({ pts, packet->dts != AV_NOPTS_VALUE ? packet->dts : pts, packet->duration, !!(packet->flags & AV_PKT_FLAG_KEY) });
            }
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
        avformat_close_input(&format);
    }
    av_freep(&io->buffer);
    avio_context_free(&io);
    return result;
}

bool sameFrames(const Result& a, const Result& b)
{
    if (a.frames.size() != b.frames.size())
        return false;
    for (auto& [id, frames] : a.frames) {
        auto other = b.frames.find(id);
        if (other == b.frames.end() || other->second.size() != frames.size())
            return false;
        for (size_t i = 0; i < frames.size(); i++) {
            auto& x = frames[i];
            auto& y = other->second[i];
            if (x.pts != y.pts || x.dts != y.dts || x.duration != y.duration || x.sync != y.sync)
                return false;
        }
    }
    return true;
}

/** @brief Rewrites the size of every WebM Segment and Cluster to "unknown", keeping the size field's length. */
void makeSizesUnknown(std::vector<uint8_t>& stream)
{
    static constexpr uint8_t segment[] = { 0x18, 0x53, 0x80, 0x67 };
    static constexpr uint8_t cluster[] = { 0x1F, 0x43, 0xB6, 0x75 };
    int count = 0;
    for (size_t i = 0; i + 5 <= stream.size(); i++) {
        if (memcmp(&stream[i], segment, 4) && memcmp(&stream[i], cluster, 4))
            continue;
        size_t length = 1;
        while (length <= 8 && !(stream[i + 4] & (0x80 >> (length - 1))))
            length++;
        if (length > 8 || i + 4 + length > stream.size())
            continue;
        stream[i + 4] = static_cast<uint8_t>(0xFF >> (length - 1));
        for (size_t j = 1; j < length; j++)
            stream[i + 4 + j] = 0xFF;
        count++;
    }
    printf("  rewrote %d Segment/Cluster sizes to unknown\n", count);
}

/** @brief Offset of the first media segment (MP4 "moof"/"styp" box, WebM Cluster), or 0. */
size_t firstMediaSegmentOffset(MediaSourceDemuxerHaiku::Container container, const std::vector<uint8_t>& stream)
{
    if (container == MediaSourceDemuxerHaiku::Container::WebM) {
        static constexpr uint8_t cluster[] = { 0x1F, 0x43, 0xB6, 0x75 };
        auto it = std::search(stream.begin(), stream.end(), std::begin(cluster), std::end(cluster));
        return it == stream.end() ? 0 : static_cast<size_t>(it - stream.begin());
    }
    size_t offset = 0;
    while (offset + 8 <= stream.size()) {
        uint32_t size = (stream[offset] << 24) | (stream[offset + 1] << 16) | (stream[offset + 2] << 8) | stream[offset + 3];
        if (!memcmp(&stream[offset + 4], "moof", 4) || !memcmp(&stream[offset + 4], "styp", 4))
            return offset;
        if (size < 8)
            return 0;
        offset += size;
    }
    return 0;
}

const char* kindName(MediaSourceDemuxerHaiku::Track::Kind kind)
{
    switch (kind) {
    case MediaSourceDemuxerHaiku::Track::Kind::Audio:
        return "audio";
    case MediaSourceDemuxerHaiku::Track::Kind::Video:
        return "video";
    case MediaSourceDemuxerHaiku::Track::Kind::Other:
        break;
    }
    return "other";
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s mp4|webm [--samples LIST] [--expect-error] [--unknown-sizes] [--expect ID:FRAMES:SYNC]... [--reordered ID] FILE...\n", argv[0]);
        return 2;
    }
    auto container = !strcmp(argv[1], "webm") ? MediaSourceDemuxerHaiku::Container::WebM : MediaSourceDemuxerHaiku::Container::Mp4;
    bool unknownSizes = false;
    struct Expectation {
        uint64_t id;
        size_t frames;
        size_t sync;
    };
    std::vector<Expectation> expectations;
    std::vector<uint64_t> reordered;
    bool expectError = false;
    struct BoxSample {
        int64_t timescale;
        int64_t duration;
        int64_t size;
    };
    std::map<uint64_t, std::vector<BoxSample>> boxSamples;
    std::vector<uint8_t> stream;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--unknown-sizes"))
            unknownSizes = true;
        else if (!strcmp(argv[i], "--expect-error"))
            expectError = true;
        else if (!strcmp(argv[i], "--samples") && i + 1 < argc) {
            std::ifstream list(argv[++i]);
            uint64_t track;
            int64_t dts, pts;
            BoxSample sample;
            while (list >> track >> sample.timescale >> dts >> pts >> sample.duration >> sample.size)
                boxSamples[track].push_back(sample);
        }
        else if (!strcmp(argv[i], "--expect") && i + 1 < argc) {
            Expectation expectation { };
            if (sscanf(argv[++i], "%llu:%zu:%zu", reinterpret_cast<unsigned long long*>(&expectation.id), &expectation.frames, &expectation.sync) != 3)
                return 2;
            expectations.push_back(expectation);
        } else if (!strcmp(argv[i], "--reordered") && i + 1 < argc)
            reordered.push_back(strtoull(argv[++i], nullptr, 10));
        else {
            std::ifstream file(argv[i], std::ios::binary);
            if (!file) {
                fprintf(stderr, "cannot read %s\n", argv[i]);
                return 2;
            }
            stream.insert(stream.end(), std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
    }
    printf("%s: %zu bytes\n", argv[1], stream.size());

    if (expectError) {
        for (size_t chunk : { stream.size(), size_t(1000), size_t(7) }) {
            Result result = parse(container, stream, chunk, 0, chunk);
            check(!result.ok && !result.error.empty(), "parsing in " + std::to_string(chunk) + "-byte pieces fails");
            printf("  \"%s\"\n", result.error.c_str());
        }
        printf("%s\n", failures ? "FAILED" : "PASSED");
        return failures ? 1 : 0;
    }
    bool isMP4 = container == MediaSourceDemuxerHaiku::Container::Mp4;
    if (isMP4 && boxSamples.empty()) {
        fprintf(stderr, "mp4 needs --samples LIST with at least one sample\n");
        return 2;
    }

    Result expected = reference(stream);
    // Track ID -> reference stream index: the k-th track of the initialization segment is stream k (the fixtures
    // have only audio and video streams).
    std::map<uint64_t, uint64_t> referenceIndex;
    check(expected.ok, "reference demux: " + expected.error);
    if (unknownSizes)
        makeSizesUnknown(stream);

    Result whole = parse(container, stream, stream.size(), 0, stream.size());
    check(whole.ok, "parse in one piece: " + whole.error);
    check(whole.initializationSegments.size() == 1, "exactly one initialization segment, got " + std::to_string(whole.initializationSegments.size()));

    if (!whole.initializationSegments.empty()) {
        auto& segment = whole.initializationSegments.front();
        printf("  initialization segment: duration %lld us, %zu tracks\n", static_cast<long long>(segment.durationMicroseconds), segment.tracks.size());
        check(segment.tracks.size() == expected.frames.size(), "track count matches the reference");
        for (size_t k = 0; k < segment.tracks.size(); k++) {
            auto& track = segment.tracks[k];
            check(track.id && !referenceIndex.count(track.id), "track " + std::to_string(k) + " has a unique, nonzero ID");
            referenceIndex[track.id] = k;
            printf("    track %llu: %s %s (codec id %d) %ux%u %u Hz %u ch lang \"%s\"\n", static_cast<unsigned long long>(track.id), kindName(track.kind),
                track.codec.c_str(), track.codecID, track.width, track.height, track.sampleRate, track.channels, track.language.c_str());
            check(!track.codec.empty(), "track has a four-character code");
            if (track.kind == MediaSourceDemuxerHaiku::Track::Kind::Video)
                check(track.width == 320 && track.height == 240, "video is 320x240");
            if (track.kind == MediaSourceDemuxerHaiku::Track::Kind::Audio)
                check(track.sampleRate == 48000 && track.channels >= 1, "audio is 48 kHz");
        }
    }

    for (auto& [id, frames] : whole.frames) {
        auto& reference = expected.frames[referenceIndex[id]];
        auto timeBase = whole.timeBases[id];
        size_t sync = 0, reorderedFrames = 0;
        for (auto& frame : frames) {
            sync += frame.sync;
            reorderedFrames += frame.pts != frame.dts;
        }
        printf("  track %llu: %zu frames (%zu sync, %zu with PTS != DTS), time base %d/%d, PTS %lld..%lld, last duration %lld\n",
            static_cast<unsigned long long>(id), frames.size(), sync, reorderedFrames, timeBase.num, timeBase.den,
            frames.empty() ? 0LL : static_cast<long long>(frames.front().pts), frames.empty() ? 0LL : static_cast<long long>(frames.back().pts),
            frames.empty() ? 0LL : static_cast<long long>(frames.back().duration));
        check(frames.size() == reference.size(), "track " + std::to_string(id) + ": " + std::to_string(frames.size()) + " frames, reference " + std::to_string(reference.size()));
        auto referenceTimeBase = expected.timeBases[referenceIndex[id]];
        check(!av_cmp_q(timeBase, referenceTimeBase), "track " + std::to_string(id) + ": same time base as the reference");
        for (size_t i = 0; i < std::min(frames.size(), reference.size()); i++) {
            auto& frame = frames[i];
            auto& other = reference[i];
            std::string where = "track " + std::to_string(id) + " frame " + std::to_string(i);
            check(frame.pts == other.pts, where + ": PTS " + std::to_string(frame.pts) + " vs " + std::to_string(other.pts));
            check(frame.dts == other.dts, where + ": DTS " + std::to_string(frame.dts) + " vs " + std::to_string(other.dts));
            check(frame.sync == other.sync, where + ": sync flag");
            if (isMP4)
                continue;
            check(frame.duration > 0, where + ": duration > 0");
            if (other.duration > 0)
                check(frame.duration == other.duration, where + ": duration " + std::to_string(frame.duration) + " vs " + std::to_string(other.duration));
            // WebM timecodes are rounded to the timecode scale (1 ms here): allow one unit.
            if (container == MediaSourceDemuxerHaiku::Container::WebM && i + 1 < frames.size())
                check(std::llabs(frame.pts + frame.duration - frames[i + 1].pts) <= 1, where + ": contiguous with the next frame");
        }
    }
    if (isMP4) {
        check(boxSamples.size() == whole.frames.size(), "the boxes and the parser have the same tracks");
        for (auto& [id, samples] : boxSamples) {
            auto& frames = whole.frames[id];
            check(frames.size() == samples.size(), "track " + std::to_string(id) + ": " + std::to_string(frames.size()) + " frames, " + std::to_string(samples.size()) + " in the boxes");
            check(whole.timeBases[id].num == 1 && whole.timeBases[id].den == samples.front().timescale, "track " + std::to_string(id) + ": time base is the media timescale");
            for (size_t i = 0; i < std::min(frames.size(), samples.size()); i++) {
                std::string where = "track " + std::to_string(id) + " frame " + std::to_string(i);
                check(frames[i].duration == samples[i].duration, where + ": duration " + std::to_string(frames[i].duration) + ", in the boxes " + std::to_string(samples[i].duration));
                check(frames[i].size == samples[i].size, where + ": size " + std::to_string(frames[i].size) + ", in the boxes " + std::to_string(samples[i].size));
            }
        }
    }
    for (auto& expectation : expectations) {
        auto& frames = whole.frames[expectation.id];
        size_t sync = 0;
        for (auto& frame : frames)
            sync += frame.sync;
        check(frames.size() == expectation.frames && sync == expectation.sync, "track " + std::to_string(expectation.id) + ": expected "
            + std::to_string(expectation.frames) + " frames / " + std::to_string(expectation.sync) + " sync, got " + std::to_string(frames.size()) + " / " + std::to_string(sync));
    }
    for (auto id : reordered) {
        auto& frames = whole.frames[id];
        check(std::any_of(frames.begin(), frames.end(), [](auto& frame) { return frame.pts != frame.dts; }), "track " + std::to_string(id) + " has frames with PTS != DTS");
    }

    struct Pattern {
        const char* name;
        size_t firstChunk, firstChunkUntil, chunk;
    } patterns[] = {
        { "1000-byte pieces", 1000, 0, 1000 },
        { "1-byte pieces then 7777-byte pieces", 1, 5000, 7777 },
        { "3-byte pieces", 3, 0, 3 },
    };
    for (auto& pattern : patterns) {
        Result chunked = parse(container, stream, pattern.firstChunk, pattern.firstChunkUntil, pattern.chunk);
        check(chunked.ok, std::string(pattern.name) + ": " + chunked.error);
        check(chunked.initializationSegments.size() == 1, std::string(pattern.name) + ": one initialization segment");
        check(sameFrames(whole, chunked), std::string(pattern.name) + ": same frames as in one piece");
    }

    // abort(): reset in the middle of the first media segment, then append again from that segment's start.
    size_t mediaStart = firstMediaSegmentOffset(container, stream);
    check(mediaStart > 0, "found the first media segment");
    if (mediaStart > 0) {
        Result reset;
        Collector collector(reset);
        MediaSourceDemuxerHaiku demuxer(container);
        bool ok = demuxer.append({ stream.data(), mediaStart + 100 }, collector);
        demuxer.resetParserState();
        reset.frames.clear();
        ok = ok && demuxer.append({ stream.data() + mediaStart, stream.size() - mediaStart }, collector);
        check(ok, "append after resetParserState(): " + demuxer.errorMessage());
        check(sameFrames(whole, reset), "resetParserState() mid-segment, then the media segments again: same frames");

        Result orphan;
        Collector orphanCollector(orphan);
        MediaSourceDemuxerHaiku orphanDemuxer(container);
        bool orphanOk = orphanDemuxer.append({ stream.data() + mediaStart, stream.size() - mediaStart }, orphanCollector);
        check(!orphanOk && !orphanDemuxer.errorMessage().empty(), "media segment without initialization segment is an error");
        printf("  media segment first: \"%s\"\n", orphanDemuxer.errorMessage().c_str());
    }
    {
        Result garbage;
        Collector collector(garbage);
        MediaSourceDemuxerHaiku demuxer(container);
        std::vector<uint8_t> bytes(64, 0);
        bool ok = demuxer.append(bytes, collector);
        check(!ok, "garbage is an error");
        printf("  garbage: \"%s\"\n", demuxer.errorMessage().c_str());
    }

    printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
