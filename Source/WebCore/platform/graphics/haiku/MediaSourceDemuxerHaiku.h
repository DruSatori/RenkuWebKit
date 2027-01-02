/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "EncryptionReaderHaiku.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

struct AVCodecParameters;
struct AVPacket;

namespace WebCore {

/**
 * @brief MSE byte stream parser for ISO BMFF (fragmented MP4) and WebM, built on FFmpeg's libavformat.
 *
 * SourceBuffer.appendBuffer() data arrives in arbitrary chunks. This class frames the stream itself (top-level MP4
 * boxes; EBML elements for WebM) and keeps incomplete data until the next append. Each complete unit is then
 * demuxed by libavformat from memory (a read-only, non-seekable AVIOContext over [initialization segment, unit]):
 * - MP4: "ftyp"/"moov" form the initialization segment; every "moof" is demuxed with its "mdat". "styp", "sidx",
 *   "emsg", "prft", "free", "skip" and "uuid" boxes are skipped.
 * - WebM: the EBML header, the Segment header, Info and Tracks form the initialization segment (SeekHead, Cues,
 *   Tags, ... are skipped). Cluster contents are demuxed as soon as each child element (block) is complete, behind
 *   a synthetic unknown-size Cluster header and the Cluster's Timecode, so live streams with unknown-size Clusters
 *   work and blocks are not held back until the Cluster ends.
 *
 * Each unit is demuxed by a fresh AVFormatContext, so no libavformat state survives between appends; the
 * initialization segment is re-read each time (it is small). Timestamps are those of the container (MP4 "tfdt" +
 * "trun", WebM Cluster + Block timecodes) as libavformat reports them, including its handling of MP4 edit lists.
 * MP4 durations are read from the fragment's own boxes ("trun", else "tfhd", else "trex", in the track's media
 * timescale, which is also libavformat's time base): FFmpeg 6.1 reports none, or a guess from the frame rate. Each
 * libavformat packet must have the data position and size of the next sample of its track in the boxes, and every
 * sample must get a packet; anything else is a parse error. A duration of 0 is passed on as it is. The boxes are
 * checked before libavformat sees the fragment.
 * A WebM block without a duration is held back until the next block of its track arrives and gets the distance to
 * it; the last such block of a Cluster gets the largest duration seen on its track, else the track's frame rate
 * (as Chromium's WebM parser does). So the frames reported do not depend on how the stream was split into appends.
 *
 * Encryption: what the file says about it is read by EncryptionReaderHaiku and handed on with each frame, which stays encrypted;
 * libavformat does not get to see it. In WebM, the signal byte, IV and partitions are taken off the frame's data. Initialization
 * Data is reported behind the initialization segment or before the frames it came with.
 *
 * Memory: a unit (initialization segment, "moof" with its "mdat", WebM element) is buffered until it is complete, so
 * its declared size is limited (defaultMaximumUnitSize), together with what has been collected of an initialization
 * segment; a larger one is a parse error as soon as its header is seen, and so is an unknown size, except of a WebM
 * Segment or Cluster, whose children are read one by one. The same limit applies to the WebM blocks held back for a
 * duration. append() also checks the outcome (isWithinLimit()). Boxes and elements that are only skipped are not
 * buffered. An append to an incomplete unit costs its own size, not the unit's.
 *
 * The class only uses FFmpeg and the C++ standard library (no WTF), so that it can be built and tested on the build
 * host (Tools/haiku-tests/mse/demuxer-test). It is not thread-safe; SourceBufferPrivateHaiku
 * calls it on one serial queue.
 */
class MediaSourceDemuxerHaiku {
public:
    enum class Container : uint8_t { Mp4, WebM };

    struct PacketDeleter {
        void operator()(AVPacket*) const;
    };
    using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;

    struct Track {
        enum class Kind : uint8_t { Audio, Video, Other };

        uint64_t id { 0 }; /**< MP4 track_ID or WebM TrackNumber. */
        Kind kind { Kind::Other };
        int codecID { 0 }; /**< AVCodecID. */
        std::string codec; /**< Four-character code as in a codecs parameter: "avc1", "mp4a", "vp09", "opus", ... */
        uint32_t width { 0 };
        uint32_t height { 0 };
        uint32_t sampleRate { 0 };
        uint32_t channels { 0 };
        std::string language;
        std::shared_ptr<const AVCodecParameters> parameters; /**< What a decoder needs, with the extradata. */
    };

    struct InitializationSegment {
        std::vector<Track> tracks;
        int64_t durationMicroseconds { -1 }; /**< -1 when the container does not say. */
    };

    struct Sample {
        uint64_t trackID { 0 };
        struct {
            int numerator { 0 };
            int denominator { 1 };
        } timeBase; /**< The stream's AVRational time base. */
        int64_t presentationTime { 0 }; /**< In timeBase units. */
        int64_t decodeTime { 0 };
        int64_t duration { 0 };
        bool isSync { false };
        uint32_t width { 0 }; /**< Of its track in the current initialization segment; 0 unless it is video. */
        uint32_t height { 0 };
        std::shared_ptr<const AVCodecParameters> parameters; /**< Of its track in the current initialization segment. */
        PacketPtr packet; /**< The coded frame, ready for libavcodec unless it is encrypted. */
        std::shared_ptr<const SampleEncryptionHaiku> encryption; /**< Null for a clear frame. */
    };

    /** @brief Defaults for a track's samples in MP4 fragments, from its "trex" box. */
    struct TrackDefaults {
        uint32_t trackID { 0 };
        uint32_t sampleEntry { 0 }; /**< 1-based. */
        uint32_t duration { 0 };
        uint32_t size { 0 };
    };

    using InitData = EncryptionReaderHaiku::InitData;

    class Client {
    public:
        virtual ~Client() = default;
        virtual void demuxerDidParseInitializationSegment(InitializationSegment&&) = 0;
        virtual void demuxerDidParseSample(Sample&&) = 0;
        /** @brief For an "encrypted" event. */
        virtual void demuxerDidParseInitData(InitData&&) { }
    };

    /**
     * @brief Largest unit accepted: 128 MiB, a 10 s segment at 107 Mbit/s, above the peak rate of UHD Blu-ray over
     * typical segment lengths and well below the 304 MB a whole SourceBuffer may hold.
     */
    static constexpr size_t defaultMaximumUnitSize = 128 * 1024 * 1024;

    explicit MediaSourceDemuxerHaiku(Container, size_t maximumUnitSize = defaultMaximumUnitSize);
    ~MediaSourceDemuxerHaiku();

    /**
     * @brief Appends bytes and reports every initialization segment and coded frame they complete to @a client,
     * in stream order.
     * @return false on a parse error (malformed or unsupported data, media segment before an initialization
     * segment). The parser is then unusable until resetParserState(); errorMessage() says why.
     */
    bool append(std::span<const uint8_t>, Client&);

    /** @brief Drops buffered partial data (SourceBuffer.abort(), "reset parser state"). Keeps the last
     * initialization segment, as the MSE spec requires. */
    void resetParserState();

    /** @brief resetParserState() for when the client ignored what the last append() reported: also goes back to the
     * initialization segment from before that append, so that both sides agree on the tracks. */
    void discardLastAppend();

    const std::string& errorMessage() const { return m_error; }

    /** @brief Bytes kept for an incomplete unit or initialization segment: at most the limit and two headers. */
    size_t bufferedSize() const { return m_buffer.size() + m_pendingInitializationSegment.size(); }

    /** @brief The four-character code used for @a codecID in Track::codec, or "" if it has none. */
    static std::string codecFourCC(int codecID);

private:
    enum class WebMState : uint8_t { Header, InSegment, InCluster };

    bool parseMP4(Client&);
    bool parseWebM(Client&);
    bool demuxInitializationSegment(Client&);
    /** @brief Reads the "trex" boxes of an MP4 initialization segment; false if a box is malformed. */
    static bool readTrackDefaults(std::span<const uint8_t> initializationSegment, std::vector<TrackDefaults>&);
    /** @brief Demuxes [initialization segment, @a unit] and delivers its frames; @a endsCluster: no WebM block
     * of the current Cluster follows (always true for MP4). Hides encryption boxes in @a unit. */
    bool demuxMediaUnit(std::span<uint8_t> unit, bool endsCluster, Client&);
    bool deliverSamples(bool endsCluster, Client&);
    bool fail(std::string&& message);

    using WebMKeyIDs = std::vector<std::pair<uint64_t, std::vector<uint8_t>>>; /**< By TrackNumber; encrypted tracks only. */

    struct InitializationState {
        std::vector<uint8_t> data; /**< The initialization segment; prefix of every demuxed unit. */
        std::vector<Track> tracks;
        std::vector<uint64_t> streamTrackIDs; /**< Track ID of each libavformat stream of data. */
        std::vector<TrackDefaults> trackDefaults; /**< MP4 only. */
        std::vector<EncryptionReaderHaiku::MP4TrackEncryption> encryptedTracks; /**< MP4 only. */
        WebMKeyIDs webmKeyIDs;
    };

    /** @brief Whether a unit of @a size bytes, headers included, may be buffered now. */
    bool canBuffer(uint64_t size) const;
    bool isWithinLimit() const;
    bool failUnitTooLarge();
    /** @brief Consumes a box or element of @a size bytes at @a offset of m_buffer that need not be complete. */
    void skip(size_t& offset, uint64_t size);

    const Container m_container;
    const size_t m_maximumUnitSize;
    std::vector<uint8_t> m_buffer; /**< Unconsumed input. */
    std::vector<uint8_t> m_pendingInitializationSegment; /**< Initialization segment being collected. */
    std::shared_ptr<const InitializationState> m_initialization; /**< Last complete one, or null. */
    std::shared_ptr<const InitializationState> m_initializationBeforeLastAppend;
    uint64_t m_skipRemaining { 0 }; /**< Bytes still to come of a box or element that is skipped. */
    std::vector<uint64_t> m_webmTrackNumbers; /**< TrackNumbers of the last WebM Tracks element, in stream order. */
    WebMKeyIDs m_webmKeyIDs; /**< Of the same element, until the initialization segment is complete. */
    /** Per track of m_initialization, in its time base: the longest duration seen, for WebM blocks without one. */
    std::vector<std::pair<uint64_t, int64_t>> m_maximumDurations;
    std::vector<std::pair<uint64_t, int64_t>> m_maximumDurationsBeforeLastAppend;

    struct HeldSample {
        Sample sample;
        int64_t defaultDuration { 0 };
    };
    std::vector<HeldSample> m_heldSamples; /**< WebM blocks waiting for the next block of their track to get a duration. */

    WebMState m_webmState { WebMState::Header };
    uint64_t m_clusterRemaining { 0 }; /**< Bytes left in a known-size Cluster. */
    bool m_clusterSizeUnknown { false };
    std::vector<uint8_t> m_clusterPrefix; /**< Synthetic Cluster header + the Cluster's Timecode element. */

    std::string m_error;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
