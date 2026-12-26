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

} // namespace

void MediaSourceDemuxerHaiku::PacketDeleter::operator()(AVPacket* packet) const
{
    av_packet_free(&packet);
}

MediaSourceDemuxerHaiku::MediaSourceDemuxerHaiku(Container container)
    : m_container(container)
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
    appendBytes(m_buffer, data);
    return m_container == Container::Mp4 ? parseMP4(client) : parseWebM(client);
}

void MediaSourceDemuxerHaiku::resetParserState()
{
    m_buffer.clear();
    m_pendingInitializationSegment.clear();
    // The next append may start with a media segment of the current initialization segment.
    m_webmState = m_initializationSegment.empty() ? WebMState::Header : WebMState::InSegment;
    m_clusterRemaining = 0;
    m_clusterSizeUnknown = false;
    m_clusterPrefix.clear();
    m_heldSamples.clear();
    m_error.clear();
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
        } else if (box.type == fourCC("moof")) {
            if (m_initializationSegment.empty()) {
                ok = fail("MP4 media segment before an initialization segment");
                break;
            }
            Box mdat;
            size_t mdatOffset = offset + box.size;
            if (!readBox(mdatOffset, mdat))
                break;
            if (mdat.type != fourCC("mdat")) {
                ok = fail("MP4 \"moof\" box not followed by \"mdat\"");
                break;
            }
            if (m_buffer.size() - mdatOffset < mdat.size)
                break;
            ok = demuxMediaUnit({ m_buffer.data() + offset, box.size + mdat.size }, true, client);
            offset = mdatOffset + mdat.size;
        } else {
            // "styp", "sidx", "emsg", "prft", "free", "skip", "uuid", a stray "mdat", ...: nothing to demux.
            offset += box.size;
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
            if (!isComplete)
                break;
            if (element.id == clusterTimecodeID)
                appendBytes(m_clusterPrefix, wholeElement());
            else if (element.id == simpleBlockID || element.id == blockGroupID) {
                if (m_clusterPrefix.size() <= 12) {
                    ok = fail("WebM block before its Cluster's Timecode");
                    break;
                }
                appendBytes(blocks, wholeElement());
            }
            offset += element.headerSize + element.size;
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
            if (m_initializationSegment.empty() || !m_pendingInitializationSegment.empty()) {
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
        if (!isComplete)
            break;
        if (element.id == infoID || element.id == tracksID) {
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
        offset += element.headerSize + element.size;
    }
    if (ok)
        ok = flushBlocks(false);
    if (!m_error.empty())
        ok = false;
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + offset);
    return ok;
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
        if (auto* language = av_dict_get(stream->metadata, "language", nullptr, 0))
            track.language = language->value;
        segment.tracks.push_back(WTF::move(track));
    }
    if (segment.tracks.empty())
        return fail("initialization segment without audio or video tracks");
    if (format->duration != AV_NOPTS_VALUE && format->duration > 0)
        segment.durationMicroseconds = format->duration;

    m_initializationSegment = WTF::move(initializationSegment);
    m_tracks = segment.tracks;
    m_streamTrackIDs = WTF::move(streamTrackIDs);
    client.demuxerDidParseInitializationSegment(WTF::move(segment));
    return true;
}

bool MediaSourceDemuxerHaiku::demuxMediaUnit(std::span<const uint8_t> unit, bool endsCluster, Client& client)
{
    DemuxSession session(m_container, m_initializationSegment, unit);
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
        if (packet->stream_index < 0 || static_cast<size_t>(packet->stream_index) >= std::min<size_t>(format->nb_streams, m_streamTrackIDs.size()))
            continue;
        const AVStream* stream = format->streams[packet->stream_index];
        uint64_t trackID = m_streamTrackIDs[packet->stream_index];
        if (std::none_of(m_tracks.begin(), m_tracks.end(), [&](auto& track) { return track.id == trackID; }))
            continue;
        if (packet->pts == AV_NOPTS_VALUE && packet->dts == AV_NOPTS_VALUE)
            return fail("coded frame without a timestamp");

        HeldSample held;
        held.sample.trackID = trackID;
        held.sample.timeBase = { stream->time_base.num, stream->time_base.den };
        held.sample.presentationTime = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
        held.sample.decodeTime = packet->dts != AV_NOPTS_VALUE ? packet->dts : held.sample.presentationTime;
        held.sample.duration = std::max<int64_t>(packet->duration, 0);
        held.sample.isSync = packet->flags & AV_PKT_FLAG_KEY;
        // Fallback for the last frame of a track in a Cluster when no duration was seen yet: the frame rate
        // (from the WebM DefaultDuration) or the codec's frame size.
        if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0)
            held.defaultDuration = av_rescale_q(1, av_inv_q(stream->avg_frame_rate), stream->time_base);
        else if (stream->codecpar->frame_size > 0 && stream->codecpar->sample_rate > 0)
            held.defaultDuration = av_rescale_q(stream->codecpar->frame_size, { 1, stream->codecpar->sample_rate }, stream->time_base);
        held.sample.packet = WTF::move(packet);
        m_heldSamples.push_back(WTF::move(held));
    }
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
        if (!sample.duration) {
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
