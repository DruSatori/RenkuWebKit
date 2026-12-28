/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Host test of WebCore::MediaSourceDemuxerHaiku's behaviour between appends. See run.sh.
//
// ParserStateTest limits|bounds|appends|discard|tracks|fuzz|threads FIXTURES BIG_UNIT_MP4
// - limits: a unit declared larger than the limit is an error once its header is there; one of exactly the limit is not;
//   boxes that are only skipped are not limited by how much of them was appended; collected init data is limited;
// - bounds: at every place where the parsers wait for more data, endless data does not make them buffer more than the
//   limit (the list in the code matches the "break"s without an error in MediaSourceDemuxerHaiku.cpp);
// - appends: a 48 MB fragment and a 16 MB WebM block arrive in 256-byte appends, in linear time;
// - discard: discardLastAppend() restores the previous initialization segment, resetParserState() keeps the last;
// - tracks: frame sizes and the durations given to WebM blocks without one follow the current initialization segment,
//   after a new one, after a discarded one, and when a track ID changes its kind;
// - fuzz: damaged files (fixed seed, FUZZ_SECONDS, default 5), with the buffered size checked after every append;
// - threads: an MP4 and a WebM parser on two threads (also built with ThreadSanitizer).

#include "config.h"
#include "MediaSourceDemuxerHaiku.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/packet.h>
#include <libavutil/log.h>
}

using Demuxer = WebCore::MediaSourceDemuxerHaiku;
using Bytes = std::vector<uint8_t>;

namespace {

int failures = 0;

void check(bool condition, const std::string& what)
{
    printf("  %s: %s\n", condition ? "ok" : "FAIL", what.c_str());
    failures += !condition;
}

struct Counter final : Demuxer::Client {
    size_t segments { 0 };
    size_t samples { 0 };
    size_t bytes { 0 };
    uint32_t width { 0 }; // of the last sample
    uint32_t height { 0 };
    int64_t duration { 0 };
    int timescale { 0 }; // of the last sample; tells the fixtures' video (12800) and audio (48000) apart
    void demuxerDidParseInitializationSegment(Demuxer::InitializationSegment&&) final { segments++; }
    void demuxerDidParseSample(Demuxer::Sample&& sample) final
    {
        samples++;
        bytes += sample.packet->size;
        timescale = sample.timeBase.denominator;
        width = sample.width;
        height = sample.height;
        duration = sample.duration;
    }
};

Bytes read(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    Bytes data { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    if (data.empty()) {
        fprintf(stderr, "cannot read %s\n", path.c_str());
        exit(2);
    }
    return data;
}

Bytes operator+(Bytes a, const Bytes& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

/** @brief A box header declaring @a size, in the 64-bit form if it needs one. */
Bytes boxHeader(const char* type, uint64_t size)
{
    bool large = size > 0xFFFFFFFF;
    Bytes header;
    for (int shift = 24; shift >= 0; shift -= 8)
        header.push_back((large ? 1 : size) >> shift);
    header.insert(header.end(), type, type + 4);
    for (int shift = 56; large && shift >= 0; shift -= 8)
        header.push_back(size >> shift);
    return header;
}

/** @brief An element header with an 8-byte size field. */
Bytes elementHeader(const Bytes& id, uint64_t size)
{
    Bytes header = id;
    header.push_back(1);
    for (int shift = 48; shift >= 0; shift -= 8)
        header.push_back(size >> shift);
    return header;
}

/** @brief The EBML header and the header of the Segment (which has an 8-byte size field) of a WebM file. */
Bytes segmentStart(const Bytes& webm)
{
    const Bytes id { 0x18, 0x53, 0x80, 0x67 };
    return { webm.begin(), std::search(webm.begin(), webm.end(), id.begin(), id.end()) + 12 };
}

/** @brief @a data with the only occurrence of @a from replaced by @a to, of the same length. */
Bytes replaced(Bytes data, const Bytes& from, const Bytes& to)
{
    auto at = std::search(data.begin(), data.end(), from.begin(), from.end());
    if (at == data.end() || from.size() != to.size()) {
        fprintf(stderr, "the fixture does not have the expected bytes\n");
        exit(2);
    }
    std::copy(to.begin(), to.end(), at);
    return data;
}

const Bytes cluster { 0x1F, 0x43, 0xB6, 0x75, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
const Bytes timecode { 0xE7, 0x81, 0x00 };

bool tooLarge(Demuxer& demuxer, const Bytes& data)
{
    Counter counter;
    return !demuxer.append(data, counter) && demuxer.errorMessage().find("larger than the limit") != std::string::npos;
}

void testLimits(const std::string& fixtures)
{
    const Bytes mp4 = read(fixtures + "/dash-mp4/init-0.m4s");
    const Bytes webm = read(fixtures + "/dash-webm/init-1.webm");
    const uint64_t limit = Demuxer::defaultMaximumUnitSize;
    const Bytes moof = boxHeader("moof", 8);
    Counter counter;

    auto mp4Case = [&](const char* what, const Bytes& data, bool expected) {
        Demuxer demuxer(Demuxer::Container::Mp4);
        demuxer.append(mp4, counter);
        check(tooLarge(demuxer, data) == expected, what);
        if (!expected)
            check(demuxer.errorMessage().empty(), std::string(what) + ": no error");
    };
    mp4Case("moof + mdat of exactly the limit waits for data", moof + boxHeader("mdat", limit - 8), false);
    mp4Case("moof + mdat one byte over the limit", moof + boxHeader("mdat", limit - 7), true);
    mp4Case("mdat of 2^64 - 1 bytes", moof + boxHeader("mdat", ~0ull), true);
    mp4Case("moof over the limit", boxHeader("moof", limit + 1), true);
    mp4Case("moov over the limit", boxHeader("moov", limit + 1), true);
    mp4Case("ftyp over the limit", boxHeader("ftyp", limit + 1), true);
    mp4Case("skipped box over the limit", boxHeader("free", limit + 1), true);
    {
        const Bytes media = read(fixtures + "/dash-mp4/seg-0-001.m4s");
        Demuxer small(Demuxer::Container::Mp4, media.size() / 2);
        small.append(mp4, counter);
        check(tooLarge(small, media), "a real fragment over a small limit");
        small.resetParserState();
        check(small.errorMessage().empty(), "resetParserState() clears the error");
    }
    {
        // The skipped box is larger than anything the parser could have buffered with this limit.
        const Bytes media = read(fixtures + "/dash-mp4/seg-0-001.m4s");
        Demuxer demuxer(Demuxer::Container::Mp4);
        Counter after;
        bool ok = demuxer.append(mp4 + boxHeader("free", 100 << 20), after);
        Bytes piece(1 << 20);
        for (int i = 0; i < 100; i++)
            ok = ok && demuxer.append({ piece.data(), i == 99 ? piece.size() - 8 : piece.size() }, after);
        ok = ok && demuxer.append(media, after);
        check(ok && after.samples == 24, "a 100 MB skipped box in pieces, then a fragment: " + std::to_string(after.samples) + " frames");
    }

    auto webmCase = [&](const char* what, const Bytes& data) {
        Demuxer demuxer(Demuxer::Container::WebM);
        demuxer.append(webm, counter);
        check(tooLarge(demuxer, data), what);
    };
    webmCase("SimpleBlock over the limit", cluster + timecode + elementHeader({ 0xA3 }, limit + 1));
    webmCase("skipped Cluster child over the limit", cluster + timecode + elementHeader({ 0xEC }, limit + 1));
    webmCase("Cues over the limit", elementHeader({ 0x1C, 0x53, 0xBB, 0x6B }, limit + 1));
    webmCase("EBML header over the limit", elementHeader({ 0x1A, 0x45, 0xDF, 0xA3 }, limit + 1));
    {
        // Info elements before the Tracks are collected: many small ones count together.
        Demuxer demuxer(Demuxer::Container::WebM, 100000);
        const Bytes infoID { 0x15, 0x49, 0xA9, 0x66 };
        bool ok = demuxer.append(segmentStart(webm), counter);
        const Bytes info = elementHeader(infoID, 30000) + Bytes(30000);
        for (int i = 0; ok && i < 3; i++)
            ok = demuxer.append(info, counter);
        check(ok && tooLarge(demuxer, info), "many Info elements over the limit together");
    }
    {
        Demuxer demuxer(Demuxer::Container::WebM);
        demuxer.append(webm + cluster + timecode, counter);
        check(!demuxer.append(timecode, counter), "a second Timecode in a Cluster is an error");
    }
}

constexpr size_t headerAllowance = 32; // two headers, as in MediaSourceDemuxerHaiku::isWithinLimit()

/**
 * @brief Appends @a start and then @a filler over and over, four times the limit in all. The parser must fail or, if
 * the data is only skipped, go on, but never hold more than the limit.
 */
void checkBounded(const char* what, Demuxer::Container container, const Bytes& init, const Bytes& start, const Bytes& filler, bool mustFail = true)
{
    constexpr size_t limit = 100000;
    Demuxer demuxer(container, limit);
    Counter counter;
    bool ok = demuxer.append(init, counter) && demuxer.append(start, counter);
    size_t largest = demuxer.bufferedSize();
    for (size_t sent = 0; ok && sent < 4 * limit; sent += filler.size()) {
        ok = demuxer.append(filler, counter);
        if (ok)
            largest = std::max(largest, demuxer.bufferedSize());
    }
    check(largest <= limit + headerAllowance && (!ok || !mustFail), std::string(what) + ": at most " + std::to_string(largest) + " bytes buffered, "
        + (ok ? "no error" : demuxer.errorMessage()));
}

void testBounds(const std::string& fixtures)
{
    const Bytes mp4 = read(fixtures + "/dash-mp4/init-0.m4s");
    const Bytes webm = read(fixtures + "/dash-webm/init-0.webm");
    const Bytes zeros(1000);
    auto mp4Case = [&](const char* what, const Bytes& start, bool mustFail = true) {
        checkBounded(what, Demuxer::Container::Mp4, mp4, start, zeros, mustFail);
    };
    auto webmCase = [&](const char* what, const Bytes& start, bool mustFail = true) {
        checkBounded(what, Demuxer::Container::WebM, webm, start, zeros, mustFail);
    };
    const uint64_t fits = 99000; // Below the limit: waits, completes, and the zeros that follow are an error.

    // Every size form of an element of unknown size.
    const Bytes ebmlID { 0x1A, 0x45, 0xDF, 0xA3 };
    for (size_t length = 1; length <= 8; length++) {
        Bytes unknown(length, 0xFF);
        unknown[0] = 0xFF >> (length - 1);
        webmCase(("EBML header of unknown size, " + std::to_string(length) + "-byte size field").c_str(), ebmlID + unknown);
        checkBounded(("the same as the first thing in the stream, " + std::to_string(length)).c_str(), Demuxer::Container::WebM, ebmlID + unknown, { }, zeros);
    }
    webmCase("Tracks of unknown size", Bytes { 0x16, 0x54, 0xAE, 0x6B, 0xFF });
    webmCase("SimpleBlock of unknown size", cluster + timecode + Bytes { 0xA3, 0xFF });
    webmCase("Timecode of unknown size", cluster + Bytes { 0xE7, 0xFF });

    // WebM: waiting for an element header, a Cluster's child, an EBML header, Info or Tracks; skipping.
    webmCase("EBML header", elementHeader(ebmlID, fits));
    webmCase("Info in a new initialization segment", segmentStart(webm) + elementHeader({ 0x15, 0x49, 0xA9, 0x66 }, fits));
    webmCase("SimpleBlock", cluster + timecode + elementHeader({ 0xA3 }, fits));
    webmCase("BlockGroup", cluster + timecode + elementHeader({ 0xA0 }, fits));
    webmCase("skipped Cluster child", cluster + timecode + elementHeader({ 0xEC }, fits));
    webmCase("skipped Tags", elementHeader({ 0x12, 0x54, 0xC3, 0x67 }, fits));
    // MP4: waiting for a box header, "ftyp", "moov", "moof", the header of its "mdat", the "mdat"; skipping.
    mp4Case("ftyp", boxHeader("ftyp", fits));
    mp4Case("moov", boxHeader("moov", fits));
    mp4Case("moof", boxHeader("moof", fits));
    mp4Case("moof and mdat", boxHeader("moof", 8) + boxHeader("mdat", fits));
    mp4Case("skipped box", boxHeader("free", fits));
    // What has been collected counts together with what is waited for.
    mp4Case("large ftyp, then a large moov", boxHeader("ftyp", 60000) + Bytes(60000 - 8) + boxHeader("moov", 60000));
    mp4Case("large ftyp, then a large fragment", boxHeader("ftyp", 60000) + Bytes(60000 - 8) + boxHeader("moof", 8) + boxHeader("mdat", 60000));
    mp4Case("large ftyp, then another", boxHeader("ftyp", 60000) + Bytes(60000 - 8) + boxHeader("ftyp", 60000));
    webmCase("large EBML header, then another", elementHeader(ebmlID, 60000) + Bytes(60000) + elementHeader(ebmlID, 60000));

    // Frames held back until the next block of their track gives them a duration: one per track, in an endless Cluster.
    {
        // Written out, as the fixture has one track: number, UID, type video, codec V_VP8, 16x16 pixels.
        Bytes entries;
        for (uint8_t number = 1; number <= 5; number++) {
            entries = entries + Bytes { 0xAE, 0x99, 0xD7, 0x81, number, 0x73, 0xC5, 0x81, number, 0x83, 0x81, 0x01,
                0x86, 0x85, 'V', '_', 'V', 'P', '8', 0xE0, 0x86, 0xB0, 0x81, 0x10, 0xBA, 0x81, 0x10 };
        }
        const Bytes init = segmentStart(webm) + elementHeader({ 0x16, 0x54, 0xAE, 0x6B }, entries.size()) + entries;
        Demuxer demuxer(Demuxer::Container::WebM, 100000);
        Counter counter;
        bool ok = demuxer.append(init + cluster + timecode, counter);
        check(ok && counter.segments == 1, "initialization segment with five tracks " + demuxer.errorMessage());
        size_t blocks = 0;
        for (uint8_t number = 1; ok && number <= 5; number++) {
            const Bytes block = Bytes { uint8_t(0x80 | number), 0x00, 0x00, 0x80 } + Bytes(40000, 0x55);
            ok = demuxer.append(elementHeader({ 0xA3 }, block.size()) + block, counter);
            blocks += ok;
        }
        check(!ok && blocks == 2, "40 kB frames held for five tracks: " + std::to_string(blocks) + " held, " + (ok ? "no error" : demuxer.errorMessage()));
    }
}

void appendInPieces(const char* what, Demuxer::Container container, const Bytes& stream, size_t piece, size_t frameSize)
{
    Demuxer demuxer(container);
    Counter counter;
    auto start = std::chrono::steady_clock::now();
    bool ok = true;
    size_t appends = 0;
    for (size_t offset = 0; ok && offset < stream.size(); offset += piece, appends++)
        ok = demuxer.append({ stream.data() + offset, std::min(piece, stream.size() - offset) }, counter);
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    // Copying the unit on every append would move terabytes: hours, not seconds.
    check(ok && counter.samples == 1 && counter.bytes == frameSize && seconds < 30,
        std::string(what) + ": " + std::to_string(appends) + " appends in " + std::to_string(seconds) + " s, " + std::to_string(counter.bytes) + " bytes " + demuxer.errorMessage());
}

void testAppends(const std::string& fixtures, const std::string& bigUnit)
{
    appendInPieces("48 MB fragment", Demuxer::Container::Mp4, read(bigUnit), 256, 48 << 20);
    const size_t size = 16 << 20;
    const Bytes block = Bytes { 0x81, 0x00, 0x00, 0x80 } + Bytes(size, 0x55); // track 1 (VP9), keyframe
    // The next Cluster ends the first one, which delivers the block (it has no duration to wait for).
    appendInPieces("16 MB WebM block", Demuxer::Container::WebM,
        read(fixtures + "/dash-webm/init-0.webm") + cluster + timecode + elementHeader({ 0xA3 }, block.size()) + block + cluster, 256, size);
}

void testDiscard(const std::string& fixtures)
{
    const Bytes videoInit = read(fixtures + "/dash-mp4/init-0.m4s");
    const Bytes video = read(fixtures + "/dash-mp4/seg-0-001.m4s");
    const Bytes audio = read(fixtures + "/aac.mp4"); // initialization segment and media; track 1 like the video
    // The timescale of the frames, 0 if there are none, -1 on an error.
    auto parse = [](Demuxer& demuxer, const Bytes& data) {
        Counter counter;
        return demuxer.append(data, counter) ? counter.timescale : -1;
    };

    Demuxer demuxer(Demuxer::Container::Mp4);
    check(!parse(demuxer, videoInit) && parse(demuxer, audio) == 48000, "video init, then an append with an audio init");
    demuxer.discardLastAppend();
    check(parse(demuxer, video) == 12800, "after discardLastAppend() the video init is back");
    check(!parse(demuxer, { video.begin(), video.begin() + 1000 }), "part of a fragment");
    demuxer.discardLastAppend();
    check(parse(demuxer, video) == 12800, "after discarding part of a fragment a whole one parses");
    check(parse(demuxer, audio) == 48000, "audio init again");
    demuxer.resetParserState();
    check(parse(demuxer, video) == 48000, "resetParserState() keeps the audio init");

    Demuxer first(Demuxer::Container::Mp4);
    parse(first, videoInit);
    first.discardLastAppend();
    check(parse(first, video) == -1, "discarding the first init: media is an error again");
}

void testTracks(const std::string& fixtures)
{
    const Bytes init = read(fixtures + "/dash-mp4/init-0.m4s"); // 320x240, track 1
    const Bytes video = read(fixtures + "/dash-mp4/seg-0-001.m4s");
    const Bytes audio = read(fixtures + "/aac.mp4"); // track 1 too
    Bytes largeInit = init;
    const Bytes avc1 { 'a', 'v', 'c', '1' };
    const auto sampleEntry = std::find_end(largeInit.begin(), largeInit.end(), avc1.begin(), avc1.end());
    const Bytes size { 0x02, 0x80, 0x01, 0xE0 }; // 640x480
    std::copy(size.begin(), size.end(), sampleEntry + 28);
    auto frameSize = [](Demuxer& demuxer, const Bytes& data) {
        Counter counter;
        bool ok = demuxer.append(data, counter) && counter.samples;
        return ok ? std::to_string(counter.width) + "x" + std::to_string(counter.height) : "error: " + demuxer.errorMessage();
    };
    auto expect = [](const std::string& actual, const std::string& expected, const char* what) {
        check(actual == expected, std::string(what) + ": " + actual + ", expected " + expected);
    };

    Demuxer demuxer(Demuxer::Container::Mp4);
    expect(frameSize(demuxer, init + video), "320x240", "first initialization segment");
    expect(frameSize(demuxer, largeInit + video), "640x480", "a new one with another size");
    demuxer.discardLastAppend();
    expect(frameSize(demuxer, video), "320x240", "after discarding it");
    expect(frameSize(demuxer, audio), "0x0", "track 1 is audio now");
    demuxer.resetParserState();
    expect(frameSize(demuxer, video), "0x0", "after resetParserState(), still audio");
    expect(frameSize(demuxer, init + video), "320x240", "track 1 is video again");
    expect(frameSize(demuxer, audio), "0x0", "and audio");
    demuxer.discardLastAppend();
    expect(frameSize(demuxer, video), "320x240", "after discarding the audio");

    // The last block of a Cluster gets the longest duration seen on its track, in units of the current TimecodeScale.
    // Without the DefaultDuration of 40 ms (replaced by a Void element), so that nothing else tells the duration.
    const Bytes webm = replaced(read(fixtures + "/dash-webm/init-0.webm"), { 0x23, 0xE3, 0x83, 0x84, 0x02, 0x62, 0x5A, 0x00 },
        { 0xEC, 0x86, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 });
    const Bytes fineInit = replaced(webm, { 0x2A, 0xD7, 0xB1, 0x83, 0x0F, 0x42, 0x40 }, { 0x2A, 0xD7, 0xB1, 0x83, 0x01, 0x86, 0xA0 }); // 1 ms -> 0.1 ms
    auto block = [](uint8_t time) {
        return Bytes { 0xA3, 0x85, 0x81, 0x00, time, 0x80, 0x55 };
    };
    auto lastDuration = [](Demuxer& demuxer, const Bytes& data) {
        Counter counter;
        return demuxer.append(data, counter) ? std::to_string(counter.duration) : "error: " + demuxer.errorMessage();
    };
    Demuxer blocks(Demuxer::Container::WebM);
    const Bytes one = cluster + timecode + block(0) + cluster;
    const Bytes two = cluster + timecode + block(0) + block(90) + cluster;
    expect(lastDuration(blocks, webm + two), "90", "last block of a Cluster");
    expect(lastDuration(blocks, timecode + block(0) + cluster), "90", "the only block of the next Cluster");
    // 90 units would be 9 ms now. Nothing is known about the new stream yet.
    expect(lastDuration(blocks, fineInit + one), "0", "the only block after a new initialization segment with a finer scale");
    blocks.discardLastAppend();
    expect(lastDuration(blocks, one), "90", "after discarding it");
}

void testFuzz(const std::string& fixtures)
{
    const char* seconds = getenv("FUZZ_SECONDS");
    const double limitSeconds = seconds ? atof(seconds) : 5;
    const std::vector<std::pair<Demuxer::Container, Bytes>> files {
        { Demuxer::Container::Mp4, read(fixtures + "/avc-aac.mp4") },
        { Demuxer::Container::Mp4, read(fixtures + "/dash-mp4/init-1.m4s") + read(fixtures + "/dash-mp4/seg-1-001.m4s") },
        { Demuxer::Container::WebM, read(fixtures + "/vp9-opus.webm") },
        { Demuxer::Container::WebM, read(fixtures + "/vp8-vorbis.webm") },
        { Demuxer::Container::WebM, read(fixtures + "/dash-webm/init-1.webm") + read(fixtures + "/dash-webm/seg-1-001.webm") },
    };
    const std::vector<Bytes> mp4Marks { { 'f', 't', 'y', 'p' }, { 'm', 'o', 'o', 'v' }, { 't', 'r', 'e', 'x' }, { 'm', 'o', 'o', 'f' },
        { 't', 'r', 'a', 'f' }, { 't', 'f', 'h', 'd' }, { 't', 'f', 'd', 't' }, { 't', 'r', 'u', 'n' }, { 'm', 'd', 'a', 't' } };
    const std::vector<Bytes> webmMarks { { 0x1A, 0x45, 0xDF, 0xA3 }, { 0x18, 0x53, 0x80, 0x67 }, { 0x15, 0x49, 0xA9, 0x66 },
        { 0x16, 0x54, 0xAE, 0x6B }, { 0x1F, 0x43, 0xB6, 0x75 }, { 0xE7, 0x81 }, { 0xD7, 0x81 }, { 0xA3 } };
    const uint8_t nasty[] = { 0x00, 0x01, 0x07, 0x08, 0x10, 0x7F, 0x80, 0xFE, 0xFF };
    std::mt19937 random(42);
    size_t runs = 0, rejected = 0, frames = 0, largest = 0;
    bool bounded = true;
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < limitSeconds) {
        auto& [container, file] = files[random() % files.size()];
        auto& marks = container == Demuxer::Container::Mp4 ? mp4Marks : webmMarks;
        Bytes data = file;
        for (int count = 1 + random() % 3; count; count--) {
            auto& mark = marks[random() % marks.size()];
            auto from = data.begin() + random() % data.size();
            auto at = std::search(from, data.end(), mark.begin(), mark.end());
            if (at == data.end())
                at = std::search(data.begin(), data.end(), mark.begin(), mark.end());
            if (at == data.end())
                continue;
            // The box size in front of an MP4 type, or the fields behind; the size behind a WebM ID.
            ptrdiff_t position = at - data.begin() + (container == Demuxer::Container::Mp4 ? int(random() % 32) - 4 : int(mark.size() + random() % 9));
            for (int length = 1 + random() % 4; length && position >= 0 && position < ptrdiff_t(data.size()); length--)
                data[position++] = nasty[random() % sizeof(nasty)];
        }
        const size_t limit = random() % 2 ? 20000 : Demuxer::defaultMaximumUnitSize;
        Demuxer demuxer(container, limit);
        Counter counter;
        const size_t piece = 1 + random() % 5000;
        bool ok = true;
        for (size_t offset = 0; ok && offset < data.size(); offset += piece) {
            ok = demuxer.append({ data.data() + offset, std::min(piece, data.size() - offset) }, counter);
            if (ok && demuxer.bufferedSize() > limit + headerAllowance)
                bounded = false;
            if (ok)
                largest = std::max(largest, demuxer.bufferedSize());
            if (!(random() % 50))
                demuxer.discardLastAppend();
        }
        runs++;
        rejected += !ok;
        frames += counter.samples;
    }
    check(bounded && runs, std::to_string(runs) + " damaged files, " + std::to_string(rejected) + " rejected, " + std::to_string(frames) + " frames, at most " + std::to_string(largest) + " bytes buffered");
}

void testThreads(const std::string& fixtures)
{
    const Bytes mp4 = read(fixtures + "/avc-aac.mp4");
    const Bytes webm = read(fixtures + "/vp9-opus.webm");
    size_t samples[2] = { 0, 0 };
    auto parse = [](Demuxer::Container container, const Bytes& data, size_t& samples) {
        for (int i = 0; i < 100; i++) {
            Demuxer demuxer(container);
            Counter counter;
            for (size_t offset = 0; offset < data.size(); offset += 10000)
                demuxer.append({ data.data() + offset, std::min<size_t>(10000, data.size() - offset) }, counter);
            samples += counter.samples;
        }
    };
    std::thread a([&] { parse(Demuxer::Container::Mp4, mp4, samples[0]); });
    std::thread b([&] { parse(Demuxer::Container::WebM, webm, samples[1]); });
    a.join();
    b.join();
    check(samples[0] == 14500 && samples[1] == 15100, "two parsers on two threads: " + std::to_string(samples[0]) + " and " + std::to_string(samples[1]) + " frames");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 4)
        return 2;
    av_log_set_level(AV_LOG_QUIET);
    std::string test = argv[1];
    if (test == "limits")
        testLimits(argv[2]);
    else if (test == "bounds")
        testBounds(argv[2]);
    else if (test == "tracks")
        testTracks(argv[2]);
    else if (test == "fuzz")
        testFuzz(argv[2]);
    else if (test == "appends")
        testAppends(argv[2], argv[3]);
    else if (test == "discard")
        testDiscard(argv[2]);
    else if (test == "threads")
        testThreads(argv[2]);
    else
        return 2;
    printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
