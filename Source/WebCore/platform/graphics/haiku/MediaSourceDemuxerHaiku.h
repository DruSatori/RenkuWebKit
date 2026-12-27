/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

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
 * The class only uses FFmpeg and the C++ standard library (no WTF), so that it can be built and tested on the build
 * host (Tools/haiku-tests/mse/demuxer-test). It is not thread-safe; SourceBufferPrivateHaiku calls it on its
 * dispatcher only.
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
        PacketPtr packet; /**< The coded frame, ready for libavcodec (milestone 2). */
    };

    /** @brief Defaults for a track's samples in MP4 fragments, from its "trex" box. */
    struct TrackDefaults {
        uint32_t trackID { 0 };
        uint32_t duration { 0 };
        uint32_t size { 0 };
    };

    class Client {
    public:
        virtual ~Client() = default;
        virtual void demuxerDidParseInitializationSegment(InitializationSegment&&) = 0;
        virtual void demuxerDidParseSample(Sample&&) = 0;
    };

    explicit MediaSourceDemuxerHaiku(Container);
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

    const std::string& errorMessage() const { return m_error; }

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
     * of the current Cluster follows (always true for MP4). */
    bool demuxMediaUnit(std::span<const uint8_t> unit, bool endsCluster, Client&);
    bool deliverSamples(bool endsCluster, Client&);
    bool fail(std::string&& message);

    const Container m_container;
    std::vector<uint8_t> m_buffer; /**< Unconsumed input. */
    std::vector<uint8_t> m_pendingInitializationSegment; /**< Initialization segment being collected. */
    std::vector<uint8_t> m_initializationSegment; /**< Last complete one; prefix of every demuxed unit. */
    std::vector<Track> m_tracks; /**< Tracks of m_initializationSegment. */
    std::vector<uint64_t> m_streamTrackIDs; /**< Track ID of each libavformat stream of m_initializationSegment. */
    std::vector<TrackDefaults> m_trackDefaults; /**< MP4 only. */
    std::vector<uint64_t> m_webmTrackNumbers; /**< TrackNumbers of the last WebM Tracks element, in stream order. */
    std::vector<std::pair<uint64_t, int64_t>> m_maximumDurations; /**< Per track, for WebM blocks without one. */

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
