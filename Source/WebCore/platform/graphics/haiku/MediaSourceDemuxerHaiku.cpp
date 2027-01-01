/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "MediaSourceDemuxerHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include <algorithm>
#include <optional>
#include <utility>
#include <wtf/StdLibExtras.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
}

namespace WebCore {

namespace {

constexpr int avioBufferSize = 64 * 1024;

/** @brief Reads a list of byte ranges back to back, for a read-only, non-seekable AVIOContext. */
struct MemoryReader {
    std::span<const uint8_t> parts[2];
    size_t part { 0 };
    size_t offset { 0 };

    static int read(void* opaque, uint8_t* buffer, int size)
    {
        auto& reader = *static_cast<MemoryReader*>(opaque);
        while (reader.part < std::size(reader.parts) && reader.offset == reader.parts[reader.part].size()) {
            reader.part++;
            reader.offset = 0;
        }
        if (reader.part == std::size(reader.parts))
            return AVERROR_EOF;
        auto& current = reader.parts[reader.part];
        size_t count = std::min<size_t>(size, current.size() - reader.offset);
        memcpySpan(std::span { buffer, count }, current.subspan(reader.offset, count));
        reader.offset += count;
        return static_cast<int>(count);
    }
};

/** @brief One libavformat demuxing pass over in-memory data; owns the AVIOContext and the AVFormatContext. */
class DemuxSession {
public:
    DemuxSession(MediaSourceDemuxerHaiku::Container container, std::span<const uint8_t> first, std::span<const uint8_t> second)
        : m_container(container)
    {
        m_reader.parts[0] = first;
        m_reader.parts[1] = second;
    }

    ~DemuxSession()
    {
        if (m_format)
            avformat_close_input(&m_format);
        if (m_io) {
            av_freep(&m_io->buffer);
            avio_context_free(&m_io);
        }
    }

    /** @return 0 or a negative AVERROR. */
    int open()
    {
        auto* buffer = static_cast<uint8_t*>(av_malloc(avioBufferSize));
        if (!buffer)
            return AVERROR(ENOMEM);
        m_io = avio_alloc_context(buffer, avioBufferSize, 0, &m_reader, &MemoryReader::read, nullptr, nullptr);
        if (!m_io) {
            av_free(buffer);
            return AVERROR(ENOMEM);
        }
        m_io->seekable = 0;

        m_format = avformat_alloc_context();
        if (!m_format)
            return AVERROR(ENOMEM);
        m_format->pb = m_io;
        const AVInputFormat* inputFormat = av_find_input_format(m_container == MediaSourceDemuxerHaiku::Container::Mp4 ? "mp4" : "webm");
        // On failure avformat_open_input() frees the context (and leaves the custom AVIOContext to us).
        return avformat_open_input(&m_format, nullptr, inputFormat, nullptr);
    }

    AVFormatContext* format() const { return m_format; }

private:
    MediaSourceDemuxerHaiku::Container m_container;
    MemoryReader m_reader;
    AVIOContext* m_io { nullptr };
    AVFormatContext* m_format { nullptr };
};

std::string errorString(int error)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = { };
    av_strerror(error, buffer, sizeof(buffer));
    return buffer;
}

uint32_t readBigEndian32(const uint8_t* data)
{
    return (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) | (uint32_t(data[2]) << 8) | data[3];
}

uint64_t readBigEndian64(const uint8_t* data)
{
    return (uint64_t(readBigEndian32(data)) << 32) | readBigEndian32(data + 4);
}

constexpr uint32_t fourCC(const char (&code)[5])
{
    return (uint32_t(uint8_t(code[0])) << 24) | (uint32_t(uint8_t(code[1])) << 16) | (uint32_t(uint8_t(code[2])) << 8) | uint8_t(code[3]);
}

// WebM (Matroska) element IDs, with their length marker bits, as written in the stream.
constexpr uint32_t ebmlHeaderID = 0x1A45DFA3;
constexpr uint32_t segmentID = 0x18538067;
constexpr uint32_t infoID = 0x1549A966;
constexpr uint32_t tracksID = 0x1654AE6B;
constexpr uint32_t clusterID = 0x1F43B675;
constexpr uint32_t clusterTimecodeID = 0xE7;
constexpr uint32_t simpleBlockID = 0xA3;
constexpr uint32_t blockGroupID = 0xA0;
constexpr uint32_t clusterSkippedChildIDs[] = {
    0xA7, // Position
    0xAB, // PrevSize
    0xAF, // EncryptedBlock
    0x5854, // SilentTracks
    0xEC, // Void
    0xBF, // CRC-32
};

/** @brief Header of one EBML element. */
struct EBMLElementHeader {
    uint32_t id { 0 };
    uint64_t size { 0 };
    bool sizeIsUnknown { false };
    size_t headerSize { 0 };
};

enum class ReadStatus : uint8_t { Ok, NeedMoreData, Invalid };

/**
 * @brief Reads an EBML variable-length integer: an element ID (marker bit kept, at most 4 bytes) or an element size
 * (marker bit removed, at most 8 bytes; all value bits set means "unknown").
 */
ReadStatus readVariableInteger(std::span<const uint8_t> data, bool isID, uint64_t& value, size_t& length, bool& allOnes)
{
    if (data.empty())
        return ReadStatus::NeedMoreData;
    uint8_t first = data[0];
    if (!first)
        return ReadStatus::Invalid;
    length = 1;
    while (!(first & (0x80 >> (length - 1))))
        length++;
    if (length > (isID ? 4 : 8))
        return ReadStatus::Invalid;
    if (data.size() < length)
        return ReadStatus::NeedMoreData;

    uint8_t firstValueBits = isID ? first : (first & (0xFF >> length));
    value = firstValueBits;
    allOnes = firstValueBits == (0xFF >> length);
    for (size_t i = 1; i < length; i++) {
        value = (value << 8) | data[i];
        allOnes = allOnes && data[i] == 0xFF;
    }
    if (isID)
        allOnes = false;
    return ReadStatus::Ok;
}

ReadStatus readEBMLElementHeader(std::span<const uint8_t> data, EBMLElementHeader& header)
{
    uint64_t id;
    size_t idLength;
    bool unused;
    if (auto status = readVariableInteger(data, true, id, idLength, unused); status != ReadStatus::Ok)
        return status;
    uint64_t size;
    size_t sizeLength;
    bool unknown;
    if (auto status = readVariableInteger(data.subspan(idLength), false, size, sizeLength, unknown); status != ReadStatus::Ok)
        return status;
    header.id = static_cast<uint32_t>(id);
    header.size = size;
    header.sizeIsUnknown = unknown;
    header.headerSize = idLength + sizeLength;
    return ReadStatus::Ok;
}

void appendBytes(std::vector<uint8_t>& destination, std::span<const uint8_t> data)
{
    destination.insert(destination.end(), data.begin(), data.end());
}

/**
 * @brief The TrackNumber of every TrackEntry in the body of a WebM Tracks element, in order (0 where missing).
 * libavformat creates its streams in this order but does not report the numbers.
 */
std::optional<std::vector<uint64_t>> readWebMTrackNumbers(std::span<const uint8_t> tracks)
{
    constexpr uint32_t trackEntryID = 0xAE;
    constexpr uint32_t trackNumberID = 0xD7;
    std::vector<uint64_t> numbers;
    while (!tracks.empty()) {
        EBMLElementHeader entry;
        if (readEBMLElementHeader(tracks, entry) != ReadStatus::Ok || entry.sizeIsUnknown || entry.size > tracks.size() - entry.headerSize)
            return std::nullopt;
        if (entry.id == trackEntryID) {
            uint64_t number = 0;
            auto body = tracks.subspan(entry.headerSize, entry.size);
            while (!body.empty()) {
                EBMLElementHeader child;
                if (readEBMLElementHeader(body, child) != ReadStatus::Ok || child.sizeIsUnknown || child.size > body.size() - child.headerSize)
                    return std::nullopt;
                if (child.id == trackNumberID && child.size <= 8) {
                    for (auto byte : body.subspan(child.headerSize, child.size))
                        number = (number << 8) | byte;
                }
                body = body.subspan(child.headerSize + child.size);
            }
            if (!number)
                return std::nullopt; // TrackNumber is mandatory and never 0.
            numbers.push_back(number);
        }
        tracks = tracks.subspan(entry.headerSize + entry.size);
    }
    return numbers;
}

/**
 * @brief Takes the first box off @a remaining, a box sequence that is complete in memory.
 * @return false if the box does not fit in it.
 */
bool takeBox(std::span<const uint8_t>& remaining, uint32_t& type, std::span<const uint8_t>& payload)
{
    if (remaining.size() < 8)
        return false;
    uint64_t size = readBigEndian32(remaining.data());
    type = readBigEndian32(remaining.data() + 4);
    size_t headerSize = 8;
    if (size == 1) {
        if (remaining.size() < 16)
            return false;
        size = readBigEndian64(remaining.data() + 8);
        headerSize = 16;
    }
    if (size < headerSize || size > remaining.size())
        return false;
    payload = remaining.subspan(headerSize, size - headerSize);
    remaining = remaining.subspan(size);
    return true;
}

/** @brief Reads the big-endian 32-bit fields of a box one after the other; ok() is false once one was missing. */
class FieldReader {
public:
    explicit FieldReader(std::span<const uint8_t> data)
        : m_data(data)
    {
    }

    uint32_t read()
    {
        if (m_data.size() < 4) {
            m_ok = false;
            return 0;
        }
        uint32_t value = readBigEndian32(m_data.data());
        m_data = m_data.subspan(4);
        return value;
    }

    bool ok() const { return m_ok; }
    std::span<const uint8_t> rest() const { return m_data; }

private:
    std::span<const uint8_t> m_data;
    bool m_ok { true };
};

/** @brief The samples of one "trun" box. Its entries stay in the box: nothing is allocated from sample_count. */
struct TrackRun {
    uint32_t trackID { 0 };
    uint32_t count { 0 };
    uint64_t position { 0 }; // Of the first sample's data, from the start of the "moof".
    std::span<const uint8_t> entries; // count * entrySize bytes.
    size_t entrySize { 0 };
    bool hasDurations { false };
    bool hasSizes { false };
    uint32_t defaultDuration { 0 };
    uint32_t defaultSize { 0 };

    uint32_t duration(uint32_t index) const
    {
        return hasDurations ? readBigEndian32(entries.data() + index * entrySize) : defaultDuration;
    }

    uint32_t size(uint32_t index) const
    {
        return hasSizes ? readBigEndian32(entries.data() + index * entrySize + (hasDurations ? 4 : 0)) : defaultSize;
    }
};

/**
 * @brief Reads the "trun" boxes of @a unit, a "moof" box and its "mdat", in box order.
 *
 * libavformat gets the unit only after this has checked it: every sample must have data, inside the "mdat", and all
 * of them together may not be larger than it, which bounds sample_count also where the box has no per-sample fields.
 * @return an error message, or "" on success.
 */
std::string readTrackRuns(std::span<const uint8_t> unit, const std::vector<MediaSourceDemuxerHaiku::TrackDefaults>& trackDefaults, std::vector<TrackRun>& runs)
{
    auto remaining = unit;
    uint32_t type;
    std::span<const uint8_t> moof;
    std::span<const uint8_t> mdat;
    if (!takeBox(remaining, type, moof) || !takeBox(remaining, type, mdat))
        return "malformed MP4 fragment";
    const uint64_t dataStart = unit.size() - mdat.size();
    uint64_t dataLeft = mdat.size();
    uint64_t dataEnd = 0; // Of the last run read; where the next one starts if it does not say.

    while (!moof.empty()) {
        std::span<const uint8_t> traf;
        if (!takeBox(moof, type, traf))
            return "malformed box in an MP4 \"moof\"";
        if (type != fourCC("traf"))
            continue;

        std::optional<TrackRun> defaults; // From the "tfhd".
        uint64_t base = 0;
        bool isFirstRun = true;
        while (!traf.empty()) {
            std::span<const uint8_t> payload;
            if (!takeBox(traf, type, payload))
                return "malformed box in an MP4 \"traf\"";
            FieldReader fields(payload);
            if (type == fourCC("tfhd")) {
                if (defaults)
                    return "MP4 \"traf\" with two \"tfhd\" boxes";
                uint32_t flags = fields.read();
                defaults.emplace();
                defaults->trackID = fields.read();
                if (flags & 0x1)
                    return "MP4 fragment with absolute data offsets"; // The MSE byte stream format forbids them.
                auto track = std::find_if(trackDefaults.begin(), trackDefaults.end(), [&](auto& entry) {
                    return entry.trackID == defaults->trackID;
                });
                if (track == trackDefaults.end())
                    return "MP4 fragment of a track without a \"trex\" box";
                if (flags & 0x2)
                    fields.read(); // sample_description_index
                defaults->defaultDuration = flags & 0x8 ? fields.read() : track->duration;
                defaults->defaultSize = flags & 0x10 ? fields.read() : track->size;
                if (flags & 0x20)
                    fields.read(); // default_sample_flags
                if (!fields.ok())
                    return "truncated MP4 \"tfhd\" box";
                base = flags & 0x20000 ? 0 : dataEnd; // default-base-is-moof
            } else if (type == fourCC("trun")) {
                if (!defaults)
                    return "MP4 \"trun\" box before its \"tfhd\"";
                TrackRun run = *defaults;
                uint32_t flags = fields.read();
                run.count = fields.read();
                int64_t position = static_cast<int64_t>(std::exchange(isFirstRun, false) ? base : dataEnd);
                if (flags & 0x1)
                    position = static_cast<int64_t>(base) + static_cast<int32_t>(fields.read());
                if (flags & 0x4)
                    fields.read(); // first_sample_flags
                if (!fields.ok())
                    return "truncated MP4 \"trun\" box";
                run.hasDurations = flags & 0x100;
                run.hasSizes = flags & 0x200;
                for (uint32_t field : { 0x100, 0x200, 0x400, 0x800 })
                    run.entrySize += flags & field ? 4 : 0;
                run.entries = fields.rest();
                if (run.entrySize && run.count > run.entries.size() / run.entrySize)
                    return "MP4 \"trun\" box with more samples than it has entries";
                if (!run.count)
                    continue;

                if (position < 0 || static_cast<uint64_t>(position) < dataStart)
                    return "MP4 sample outside of the fragment's \"mdat\"";
                run.position = static_cast<uint64_t>(position);
                uint64_t runSize = 0; // Below 2^64: at most 2^32 samples of less than 2^32 bytes.
                if (run.hasSizes) {
                    for (uint32_t i = 0; i < run.count; i++) {
                        if (!run.size(i))
                            return "MP4 sample without data";
                        runSize += run.size(i);
                    }
                } else if (run.defaultSize)
                    runSize = uint64_t(run.count) * run.defaultSize;
                else
                    return "MP4 sample without data";
                if (run.position > unit.size() || runSize > unit.size() - run.position)
                    return "MP4 sample outside of the fragment's \"mdat\"";
                if (runSize > dataLeft)
                    return "MP4 fragment with more sample data than its \"mdat\"";
                dataLeft -= runSize;
                dataEnd = run.position + runSize;
                runs.push_back(run);
            }
        }
    }
    return { };
}

/** @brief Walks over the samples of one track in the runs of a fragment, in decode order. */
class TrackRunCursor {
public:
    TrackRunCursor(uint64_t trackID, const std::vector<TrackRun>& runs)
        : m_trackID(trackID)
        , m_runs(runs)
    {
        skipOtherTracks();
    }

    uint64_t trackID() const { return m_trackID; }
    bool atEnd() const { return m_run == m_runs.size(); }
    uint64_t position() const { return m_runs[m_run].position + m_offset; }
    uint32_t size() const { return m_runs[m_run].size(m_index); }
    uint32_t duration() const { return m_runs[m_run].duration(m_index); }

    void advance()
    {
        m_offset += size();
        if (++m_index < m_runs[m_run].count)
            return;
        m_index = 0;
        m_offset = 0;
        m_run++;
        skipOtherTracks();
    }

private:
    void skipOtherTracks()
    {
        while (!atEnd() && m_runs[m_run].trackID != m_trackID)
            m_run++;
    }

    uint64_t m_trackID;
    const std::vector<TrackRun>& m_runs;
    size_t m_run { 0 };
    uint32_t m_index { 0 };
    uint64_t m_offset { 0 };
};

} // namespace

void MediaSourceDemuxerHaiku::PacketDeleter::operator()(AVPacket* packet) const
{
    av_packet_free(&packet);
}

MediaSourceDemuxerHaiku::MediaSourceDemuxerHaiku(Container container, size_t maximumUnitSize)
    : m_container(container)
    , m_maximumUnitSize(maximumUnitSize)
{
}

MediaSourceDemuxerHaiku::~MediaSourceDemuxerHaiku() = default;

std::string MediaSourceDemuxerHaiku::codecFourCC(int codecID)
{
    switch (static_cast<AVCodecID>(codecID)) {
    case AV_CODEC_ID_H264:
        return "avc1";
    case AV_CODEC_ID_HEVC:
        return "hvc1";
    case AV_CODEC_ID_AV1:
        return "av01";
    case AV_CODEC_ID_VP9:
        return "vp09";
    case AV_CODEC_ID_VP8:
        return "vp08";
    case AV_CODEC_ID_AAC:
        return "mp4a";
    case AV_CODEC_ID_MP3:
        return ".mp3";
    case AV_CODEC_ID_OPUS:
        return "opus";
    case AV_CODEC_ID_VORBIS:
        return "vorb";
    case AV_CODEC_ID_FLAC:
        return "fLaC";
    default:
        return { };
    }
}

bool MediaSourceDemuxerHaiku::fail(std::string&& message)
{
    m_error = WTF::move(message);
    return false;
}

bool MediaSourceDemuxerHaiku::append(std::span<const uint8_t> data, Client& client)
{
    if (!m_error.empty())
        return false;
    m_initializationBeforeLastAppend = m_initialization;
    m_maximumDurationsBeforeLastAppend = m_maximumDurations;
    if (m_skipRemaining) {
        size_t skipped = std::min<uint64_t>(m_skipRemaining, data.size());
        m_skipRemaining -= skipped;
        data = data.subspan(skipped);
    }
    appendBytes(m_buffer, data);
    bool ok = m_container == Container::Mp4 ? parseMP4(client) : parseWebM(client);
    // Do not keep the memory of a large unit once it is done.
    if (m_buffer.empty() && m_buffer.capacity() > 1024 * 1024)
        m_buffer = { };
    // Whatever the parsers wait for has been checked against the limit; this catches a place that forgets to.
    if (ok && !isWithinLimit())
        ok = failUnitTooLarge();
    return ok;
}

bool MediaSourceDemuxerHaiku::canBuffer(uint64_t size) const
{
    return m_pendingInitializationSegment.size() <= m_maximumUnitSize && size <= m_maximumUnitSize - m_pendingInitializationSegment.size();
}

bool MediaSourceDemuxerHaiku::isWithinLimit() const
{
    // Beyond units that canBuffer() accepted: a WebM Segment's header, and an incomplete header.
    constexpr size_t headers = 2 * 16;
    size_t heldSize = 0;
    for (auto& held : m_heldSamples)
        heldSize += held.sample.packet->size;
    return bufferedSize() <= m_maximumUnitSize + headers && heldSize <= m_maximumUnitSize;
}

bool MediaSourceDemuxerHaiku::failUnitTooLarge()
{
    return fail((m_container == Container::Mp4 ? "MP4 box or fragment" : "WebM element") + std::string(" larger than the limit of ")
        + std::to_string(m_maximumUnitSize) + " bytes");
}

void MediaSourceDemuxerHaiku::skip(size_t& offset, uint64_t size)
{
    size_t available = std::min<uint64_t>(size, m_buffer.size() - offset);
    offset += available;
    m_skipRemaining = size - available;
}

void MediaSourceDemuxerHaiku::resetParserState()
{
    m_buffer.clear();
    m_pendingInitializationSegment.clear();
    // The next append may start with a media segment of the current initialization segment.
    m_webmState = !m_initialization ? WebMState::Header : WebMState::InSegment;
    m_clusterRemaining = 0;
    m_clusterSizeUnknown = false;
    m_clusterPrefix.clear();
    m_heldSamples.clear();
    m_skipRemaining = 0;
    m_error.clear();
}

void MediaSourceDemuxerHaiku::discardLastAppend()
{
    m_initialization = m_initializationBeforeLastAppend;
    m_maximumDurations = m_maximumDurationsBeforeLastAppend;
    resetParserState();
}

bool MediaSourceDemuxerHaiku::parseMP4(Client& client)
{
    struct Box {
        uint32_t type { 0 };
        uint64_t size { 0 };
    };
    // Reads the box header at offset; false if more data is needed. Sets m_error on malformed data.
    auto readBox = [&](size_t offset, Box& box) {
        if (m_buffer.size() - offset < 8)
            return false;
        const uint8_t* data = m_buffer.data() + offset;
        box.size = readBigEndian32(data);
        box.type = readBigEndian32(data + 4);
        size_t headerSize = 8;
        if (box.size == 1) {
            if (m_buffer.size() - offset < 16)
                return false;
            box.size = readBigEndian64(data + 8);
            headerSize = 16;
        }
        if (!box.size)
            m_error = "MP4 box with size 0 (to the end of the stream) is not supported in a byte stream";
        else if (box.size < headerSize)
            m_error = "MP4 box smaller than its header";
        return m_error.empty();
    };

    size_t offset = 0;
    bool ok = true;
    while (ok) {
        Box box;
        if (!readBox(offset, box))
            break;
        bool isInitialization = box.type == fourCC("ftyp") || box.type == fourCC("moov");
        if (!canBuffer(box.size)) {
            ok = failUnitTooLarge();
            break;
        }
        if (!isInitialization && box.type != fourCC("moof")) {
            // "styp", "sidx", "emsg", "prft", "free", "skip", "uuid", a stray "mdat", ...: nothing to demux.
            skip(offset, box.size);
            continue;
        }
        if (box.type == fourCC("moof") && !m_initialization) {
            ok = fail("MP4 media segment before an initialization segment");
            break;
        }
        if (m_buffer.size() - offset < box.size)
            break;
        std::span<const uint8_t> boxData(m_buffer.data() + offset, box.size);

        if (box.type == fourCC("ftyp")) {
            m_pendingInitializationSegment.assign(boxData.begin(), boxData.end());
            offset += box.size;
        } else if (box.type == fourCC("moov")) {
            appendBytes(m_pendingInitializationSegment, boxData);
            offset += box.size;
            ok = demuxInitializationSegment(client);
        } else {
            Box mdat;
            size_t mdatOffset = offset + box.size;
            if (!readBox(mdatOffset, mdat))
                break;
            if (mdat.type != fourCC("mdat")) {
                ok = fail("MP4 \"moof\" box not followed by \"mdat\"");
                break;
            }
            if (mdat.size > m_maximumUnitSize || !canBuffer(box.size + mdat.size)) {
                ok = failUnitTooLarge();
                break;
            }
            if (m_buffer.size() - mdatOffset < mdat.size)
                break;
            ok = demuxMediaUnit({ m_buffer.data() + offset, box.size + mdat.size }, true, client);
            offset = mdatOffset + mdat.size;
        }
    }
    if (!m_error.empty())
        ok = false;
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + offset);
    return ok;
}

bool MediaSourceDemuxerHaiku::parseWebM(Client& client)
{
    size_t offset = 0;
    std::vector<uint8_t> blocks; // Complete Cluster children not demuxed yet.
    auto flushBlocks = [&](bool endsCluster) {
        if (blocks.empty())
            return endsCluster ? deliverSamples(true, client) : true;
        std::vector<uint8_t> unit = m_clusterPrefix;
        appendBytes(unit, blocks);
        blocks.clear();
        return demuxMediaUnit(unit, endsCluster, client);
    };

    bool ok = true;
    while (ok) {
        std::span<const uint8_t> remaining(m_buffer.data() + offset, m_buffer.size() - offset);
        EBMLElementHeader element;
        auto status = readEBMLElementHeader(remaining, element);
        if (status == ReadStatus::NeedMoreData)
            break;
        if (status == ReadStatus::Invalid) {
            ok = fail("invalid EBML element header");
            break;
        }
        bool isComplete = !element.sizeIsUnknown && remaining.size() - element.headerSize >= element.size;
        auto wholeElement = [&] {
            return remaining.first(element.headerSize + element.size);
        };

        if (m_webmState == WebMState::InCluster) {
            bool isClusterChild = element.id == clusterTimecodeID || element.id == simpleBlockID || element.id == blockGroupID
                || std::find(std::begin(clusterSkippedChildIDs), std::end(clusterSkippedChildIDs), element.id) != std::end(clusterSkippedChildIDs);
            if (!isClusterChild) {
                if (!m_clusterSizeUnknown) {
                    ok = fail("unexpected element inside a WebM Cluster");
                    break;
                }
                // An unknown-size Cluster ends at the first element that cannot be its child.
                ok = flushBlocks(true);
                m_webmState = WebMState::InSegment;
                continue;
            }
            if (element.sizeIsUnknown) {
                ok = fail("WebM Cluster child of unknown size");
                break;
            }
            if (!m_clusterSizeUnknown && element.headerSize + element.size > m_clusterRemaining) {
                ok = fail("WebM Cluster child larger than its Cluster");
                break;
            }
            bool isBlock = element.id == simpleBlockID || element.id == blockGroupID;
            if (!canBuffer(element.headerSize + element.size)) {
                ok = failUnitTooLarge();
                break;
            }
            if (!isComplete && (isBlock || element.id == clusterTimecodeID))
                break;
            bool hasTimecode = m_clusterPrefix.size() > 12;
            if (element.id == clusterTimecodeID) {
                if (hasTimecode || element.size > 8) {
                    ok = fail("malformed WebM Cluster Timecode");
                    break;
                }
                appendBytes(m_clusterPrefix, wholeElement());
            } else if (isBlock) {
                if (!hasTimecode) {
                    ok = fail("WebM block before its Cluster's Timecode");
                    break;
                }
                appendBytes(blocks, wholeElement());
            }
            skip(offset, element.headerSize + element.size);
            if (!m_clusterSizeUnknown) {
                m_clusterRemaining -= element.headerSize + element.size;
                if (!m_clusterRemaining) {
                    ok = flushBlocks(true);
                    m_webmState = WebMState::InSegment;
                }
            }
            continue;
        }

        if (element.id == ebmlHeaderID) {
            // A new initialization segment (also in the middle of a Segment of unknown size).
            if (element.sizeIsUnknown) {
                ok = fail("WebM EBML header of unknown size");
                break;
            }
            if (!canBuffer(element.headerSize + element.size)) {
                ok = failUnitTooLarge();
                break;
            }
            if (!isComplete)
                break;
            m_pendingInitializationSegment.assign(wholeElement().begin(), wholeElement().end());
            m_webmState = WebMState::Header;
            offset += element.headerSize + element.size;
            continue;
        }

        if (m_webmState == WebMState::Header) {
            if (element.id != segmentID || m_pendingInitializationSegment.empty()) {
                ok = fail("WebM stream does not start with an EBML header and a Segment");
                break;
            }
            // Enter the Segment: keep its header but not its body. The kept header says "unknown size" (same
            // length), as the reassembled streams are not the original Segment's bytes.
            appendBytes(m_pendingInitializationSegment, remaining.first(element.headerSize));
            size_t sizeLength = element.headerSize - 4;
            auto sizeField = m_pendingInitializationSegment.end() - sizeLength;
            sizeField[0] = 0xFF >> (sizeLength - 1);
            std::fill(sizeField + 1, m_pendingInitializationSegment.end(), 0xFF);
            m_webmState = WebMState::InSegment;
            offset += element.headerSize;
            continue;
        }

        // In a Segment: a level-1 element.
        if (element.id == clusterID) {
            if (!m_initialization || !m_pendingInitializationSegment.empty()) {
                ok = fail("WebM Cluster before a complete initialization segment");
                break;
            }
            m_webmState = WebMState::InCluster;
            m_clusterSizeUnknown = element.sizeIsUnknown;
            m_clusterRemaining = element.sizeIsUnknown ? 0 : element.size;
            static constexpr uint8_t unknownSizeClusterHeader[] = { 0x1F, 0x43, 0xB6, 0x75, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
            m_clusterPrefix.assign(std::begin(unknownSizeClusterHeader), std::end(unknownSizeClusterHeader));
            offset += element.headerSize;
            if (!m_clusterSizeUnknown && !m_clusterRemaining)
                m_webmState = WebMState::InSegment;
            continue;
        }
        if (element.sizeIsUnknown) {
            ok = fail("WebM level-1 element of unknown size");
            break;
        }
        bool isInitialization = element.id == infoID || element.id == tracksID;
        if (!canBuffer(element.headerSize + element.size)) {
            ok = failUnitTooLarge();
            break;
        }
        if (isInitialization) {
            if (!isComplete)
                break;
            if (m_pendingInitializationSegment.empty()) {
                ok = fail("WebM Info or Tracks outside an initialization segment");
                break;
            }
            appendBytes(m_pendingInitializationSegment, wholeElement());
            offset += element.headerSize + element.size;
            if (element.id == tracksID) {
                auto numbers = readWebMTrackNumbers(remaining.subspan(element.headerSize, element.size));
                if (!numbers) {
                    ok = fail("malformed WebM Tracks element");
                    break;
                }
                m_webmTrackNumbers = WTF::move(*numbers);
                ok = demuxInitializationSegment(client);
            }
            continue;
        }
        // SeekHead, Cues, Tags, Chapters, Attachments, Void, CRC-32, ...: not needed (and their offsets would not
        // match the reassembled stream anyway).
        skip(offset, element.headerSize + element.size);
    }
    if (ok)
        ok = flushBlocks(false);
    if (!m_error.empty())
        ok = false;
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + offset);
    return ok;
}

bool MediaSourceDemuxerHaiku::readTrackDefaults(std::span<const uint8_t> initializationSegment, std::vector<TrackDefaults>& trackDefaults)
{
    uint32_t type;
    while (!initializationSegment.empty()) {
        std::span<const uint8_t> moov;
        if (!takeBox(initializationSegment, type, moov))
            return false;
        if (type != fourCC("moov"))
            continue;
        while (!moov.empty()) {
            std::span<const uint8_t> mvex;
            if (!takeBox(moov, type, mvex))
                return false;
            if (type != fourCC("mvex"))
                continue;
            while (!mvex.empty()) {
                std::span<const uint8_t> trex;
                if (!takeBox(mvex, type, trex))
                    return false;
                if (type != fourCC("trex"))
                    continue;
                FieldReader fields(trex);
                fields.read(); // version, flags
                TrackDefaults defaults;
                defaults.trackID = fields.read();
                fields.read(); // default_sample_description_index
                defaults.duration = fields.read();
                defaults.size = fields.read();
                if (!fields.ok())
                    return false;
                trackDefaults.push_back(defaults);
            }
        }
    }
    return true;
}

bool MediaSourceDemuxerHaiku::demuxInitializationSegment(Client& client)
{
    std::vector<uint8_t> initializationSegment = std::exchange(m_pendingInitializationSegment, { });
    // libavformat's Matroska reader only finishes the header at the first Cluster: give it an empty one.
    static constexpr uint8_t emptyCluster[] = { 0x1F, 0x43, 0xB6, 0x75, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE7, 0x81, 0x00 };
    std::span<const uint8_t> after;
    if (m_container == Container::WebM)
        after = emptyCluster;
    DemuxSession session(m_container, initializationSegment, after);
    if (int error = session.open(); error < 0)
        return fail("cannot read the initialization segment: " + errorString(error));

    std::vector<TrackDefaults> trackDefaults;
    if (m_container == Container::Mp4 && !readTrackDefaults(initializationSegment, trackDefaults))
        return fail("malformed MP4 \"moov\" box");

    AVFormatContext* format = session.format();
    if (m_container == Container::WebM && m_webmTrackNumbers.size() != format->nb_streams)
        return fail("cannot match the WebM tracks with the streams libavformat found");
    InitializationSegment segment;
    std::vector<uint64_t> streamTrackIDs;
    for (unsigned i = 0; i < format->nb_streams; i++) {
        const AVStream* stream = format->streams[i];
        const AVCodecParameters* parameters = stream->codecpar;
        streamTrackIDs.push_back(m_container == Container::WebM ? m_webmTrackNumbers[i] : static_cast<uint64_t>(stream->id));
        if (!streamTrackIDs.back())
            return fail("track without an ID");
        Track track;
        track.id = streamTrackIDs.back();
        track.codecID = parameters->codec_id;
        track.codec = codecFourCC(parameters->codec_id);
        if (parameters->codec_type == AVMEDIA_TYPE_VIDEO) {
            track.kind = Track::Kind::Video;
            track.width = std::max(parameters->width, 0);
            track.height = std::max(parameters->height, 0);
        } else if (parameters->codec_type == AVMEDIA_TYPE_AUDIO) {
            track.kind = Track::Kind::Audio;
            track.sampleRate = std::max(parameters->sample_rate, 0);
            track.channels = std::max(parameters->ch_layout.nb_channels, 0);
        } else
            continue; // Text and data tracks are not supported yet; their frames are dropped.
        AVCodecParameters* copy = avcodec_parameters_alloc();
        if (!copy || avcodec_parameters_copy(copy, parameters) < 0) {
            avcodec_parameters_free(&copy);
            return fail("out of memory");
        }
        track.parameters = { copy, [](const AVCodecParameters* shared) {
            auto* parameters = const_cast<AVCodecParameters*>(shared);
            avcodec_parameters_free(&parameters);
        } };
        if (auto* language = av_dict_get(stream->metadata, "language", nullptr, 0))
            track.language = language->value;
        segment.tracks.push_back(WTF::move(track));
    }
    if (segment.tracks.empty())
        return fail("initialization segment without audio or video tracks");
    if (format->duration != AV_NOPTS_VALUE && format->duration > 0)
        segment.durationMicroseconds = format->duration;

    m_initialization = std::make_shared<const InitializationState>(InitializationState {
        WTF::move(initializationSegment), segment.tracks, WTF::move(streamTrackIDs), WTF::move(trackDefaults) });
    m_maximumDurations.clear();
    client.demuxerDidParseInitializationSegment(WTF::move(segment));
    return true;
}

bool MediaSourceDemuxerHaiku::demuxMediaUnit(std::span<const uint8_t> unit, bool endsCluster, Client& client)
{
    std::vector<TrackRun> runs;
    std::vector<TrackRunCursor> cursors;
    if (m_container == Container::Mp4) {
        if (auto message = readTrackRuns(unit, m_initialization->trackDefaults, runs); !message.empty())
            return fail(WTF::move(message));
        for (auto& track : m_initialization->tracks)
            cursors.emplace_back(track.id, runs);
    }

    DemuxSession session(m_container, m_initialization->data, unit);
    if (int error = session.open(); error < 0)
        return fail("cannot read the initialization segment for a media segment: " + errorString(error));
    AVFormatContext* format = session.format();

    while (true) {
        PacketPtr packet(av_packet_alloc());
        if (!packet)
            return fail("out of memory");
        int error = av_read_frame(format, packet.get());
        if (error == AVERROR_EOF)
            break;
        if (error < 0)
            return fail("cannot demux a media segment: " + errorString(error));
        if (packet->stream_index < 0 || static_cast<size_t>(packet->stream_index) >= std::min<size_t>(format->nb_streams, m_initialization->streamTrackIDs.size()))
            continue;
        const AVStream* stream = format->streams[packet->stream_index];
        uint64_t trackID = m_initialization->streamTrackIDs[packet->stream_index];
        auto track = std::find_if(m_initialization->tracks.begin(), m_initialization->tracks.end(), [&](auto& entry) {
            return entry.id == trackID;
        });
        if (track == m_initialization->tracks.end())
            continue;
        if (packet->pts == AV_NOPTS_VALUE && packet->dts == AV_NOPTS_VALUE)
            return fail("coded frame without a timestamp");

        HeldSample held;
        held.sample.trackID = trackID;
        held.sample.width = track->width;
        held.sample.height = track->height;
        held.sample.parameters = track->parameters;
        held.sample.timeBase = { stream->time_base.num, stream->time_base.den };
        held.sample.presentationTime = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
        held.sample.decodeTime = packet->dts != AV_NOPTS_VALUE ? packet->dts : held.sample.presentationTime;
        held.sample.duration = std::max<int64_t>(packet->duration, 0);
        held.sample.isSync = packet->flags & AV_PKT_FLAG_KEY;
        if (m_container == Container::Mp4) {
            // libavformat reads a track's samples in box order too, so this packet must be the cursor's sample.
            auto cursor = std::find_if(cursors.begin(), cursors.end(), [&](auto& entry) {
                return entry.trackID() == trackID;
            });
            if (cursor->atEnd() || packet->size < 0 || static_cast<uint32_t>(packet->size) != cursor->size()
                || packet->pos < 0 || static_cast<uint64_t>(packet->pos) != m_initialization->data.size() + cursor->position())
                return fail("MP4 coded frame that does not match the fragment's sample table");
            held.sample.duration = cursor->duration();
            packet->duration = held.sample.duration;
            cursor->advance();
        }
        // libavformat has the encoder delay cut off the first frames it reads. As it begins anew with each unit, that would take a
        // piece out of the sound at the beginning of every segment. Only the stream's own beginning has the delay.
        size_t sideDataSize = 0;
        auto* skippedSamples = av_packet_get_side_data(packet.get(), AV_PKT_DATA_SKIP_SAMPLES, &sideDataSize);
        if (skippedSamples && sideDataSize >= 4 && held.sample.presentationTime > 0)
            std::fill_n(skippedSamples, 4, 0); // How many at the start; what follows is about the end.
        // Fallback for the last frame of a track in a Cluster when no duration was seen yet: the frame rate
        // (from the WebM DefaultDuration) or the codec's frame size.
        if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0)
            held.defaultDuration = av_rescale_q(1, av_inv_q(stream->avg_frame_rate), stream->time_base);
        else if (stream->codecpar->frame_size > 0 && stream->codecpar->sample_rate > 0)
            held.defaultDuration = av_rescale_q(stream->codecpar->frame_size, { 1, stream->codecpar->sample_rate }, stream->time_base);
        held.sample.packet = WTF::move(packet);
        m_heldSamples.push_back(WTF::move(held));
    }
    if (std::any_of(cursors.begin(), cursors.end(), [](auto& cursor) { return !cursor.atEnd(); }))
        return fail("MP4 fragment with fewer coded frames than its sample table");
    return deliverSamples(endsCluster, client);
}

bool MediaSourceDemuxerHaiku::deliverSamples(bool endsCluster, Client& client)
{
    std::vector<HeldSample> held = std::exchange(m_heldSamples, { });
    std::vector<Sample> ready;
    for (size_t i = 0; i < held.size(); i++) {
        auto& sample = held[i].sample;
        auto maximum = std::find_if(m_maximumDurations.begin(), m_maximumDurations.end(), [&](auto& entry) {
            return entry.first == sample.trackID;
        });
        // An MP4 sample's duration is what the file says, also when it is 0.
        if (!sample.duration && m_container == Container::WebM) {
            auto next = std::find_if(held.begin() + i + 1, held.end(), [&](auto& other) {
                return other.sample.trackID == sample.trackID;
            });
            if (next != held.end() && next->sample.decodeTime > sample.decodeTime)
                sample.duration = next->sample.decodeTime - sample.decodeTime;
            else if (next == held.end() && !endsCluster) {
                // The next block of this track (in this Cluster) will tell.
                m_heldSamples.push_back(WTF::move(held[i]));
                continue;
            } else if (maximum != m_maximumDurations.end() && maximum->second > 0)
                sample.duration = maximum->second;
            else
                sample.duration = held[i].defaultDuration;
        }
        if (maximum == m_maximumDurations.end())
            m_maximumDurations.emplace_back(sample.trackID, sample.duration);
        else
            maximum->second = std::max(maximum->second, sample.duration);
        ready.push_back(WTF::move(sample));
    }

    for (auto& sample : ready)
        client.demuxerDidParseSample(WTF::move(sample));
    return true;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
