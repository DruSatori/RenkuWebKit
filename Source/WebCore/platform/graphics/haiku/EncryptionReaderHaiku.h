/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "ContainerReaderHaiku.h"
#include "SampleEncryptionHaiku.h"
#include <memory>
#include <optional>
#include <string>

namespace WebCore {

/**
 * @brief Reads what MP4 and WebM say about encryption, for MediaSourceDemuxerHaiku.
 *
 * libavformat reads some of it too, but not enough for playback: no sample groups ('seig', i.e. no key that changes within a
 * track), no 'saiz'/'saio' without seeking, and only the first sample entry. So this reads all of it, and MP4's boxes are then
 * hidden from libavformat, which sees a clear file with the same frames at the same places. There is one reader only, and
 * nothing that was not checked here has any effect.
 *
 * Hiding: the box becomes a 'free' box of the same size whose contents are zeroed (libavformat looks into 'free' boxes). What a
 * file nests in a 'free' box of its own is not read by anybody, here or there.
 *
 * All data is hostile. Functions return an error message, or "" on success. Nothing is allocated from a count that the data does
 * not back, and no function calls itself: how deep a file nests its boxes does not matter to the stack.
 *
 * A file without an encrypted track is never refused here.
 *
 * Formats: W3C "ISO Common Encryption EME Stream Format" ('cenc' and 'cbcs' of ISO/IEC 23001-7), and the WebM Project's "WebM
 * Encryption". No WTF, no FFmpeg.
 */
namespace EncryptionReaderHaiku {

/** @brief The Initialization Data of one "encrypted" event. */
struct InitData {
    const char* type { "" }; /**< As in the EME registry: "cenc" or "webm". */
    std::vector<uint8_t> data;
};

/** @brief From a 'tenc' box or a 'seig' sample group entry, which have the same fields. */
struct MP4Protection {
    bool isProtected { false };
    uint8_t cryptBlocks { 0 };
    uint8_t skipBlocks { 0 };
    uint8_t ivSize { 0 }; /**< Of each frame's own IV; 0: constantIV. */
    std::vector<uint8_t> keyID;
    std::optional<std::array<uint8_t, 16>> constantIV;
};

/** @brief A track that has at least one encrypted sample entry. */
struct MP4TrackEncryption {
    struct SampleEntry {
        bool isEncrypted { false }; /**< 'encv' or 'enca'. Else all its frames are clear. */
        SampleEncryptionHaiku::Scheme scheme { SampleEncryptionHaiku::Scheme::Cenc };
        MP4Protection defaults;
    };
    uint32_t trackID { 0 };
    std::vector<SampleEntry> entries;
    std::vector<MP4Protection> groups; /**< The 'seig' entries of the initialization segment. */
};

/** @brief Reads the encrypted tracks and 'pssh' boxes of an initialization segment ("ftyp", "moov") and hides them. */
std::string readMP4InitializationSegment(std::span<uint8_t>, std::vector<MP4TrackEncryption>&, std::vector<InitData>&);

/** @brief The encryption boxes of one 'traf' box. */
class MP4TrackFragment {
public:
    /** @brief Takes note of a box in the 'traf', whose @a payload must stay where it is. Ignores what has nothing to do with encryption. */
    void add(uint32_t type, std::span<const uint8_t> payload);
    /**
     * @brief Fills in TrackRun::encryption for the frames of this 'traf'.
     * @param sampleEntry 1-based.
     * @param unit the 'moof' and its 'mdat'; @a base is where the offsets of 'saio' count from in there.
     */
    std::string read(const MP4TrackEncryption&, uint32_t sampleEntry, std::span<const uint8_t> unit, uint64_t base, std::span<ContainerReaderHaiku::TrackRun>) const;

private:
    using Payload = std::optional<std::span<const uint8_t>>;
    Payload m_senc;
    Payload m_saiz;
    Payload m_saio;
    Payload m_sgpd;
    Payload m_sbgp;
    bool m_hasDuplicate { false };
    bool m_hasCompactGroups { false };
};

/** @brief Reads the 'pssh' boxes of a 'moof' and hides them and everything MP4TrackFragment reads. */
void hideMP4FragmentEncryption(std::span<uint8_t> unit, std::vector<InitData>&);

/** @brief Reads the ContentEncodings of a WebM TrackEntry, whose body is @a trackEntry. @a keyID is empty if it is clear. */
std::string readWebMTrackEntry(std::span<const uint8_t> trackEntry, std::vector<uint8_t>& keyID);

/**
 * @brief Reads what precedes a frame in each block of an encrypted WebM track.
 * @param headerSize how many bytes of @a block to leave out: the frame is the rest.
 * The encryption is null if this frame is clear.
 */
std::string readWebMFrameHeader(std::span<const uint8_t> block, const std::vector<uint8_t>& keyID, size_t& headerSize, std::shared_ptr<const SampleEncryptionHaiku>&);

} // namespace EncryptionReaderHaiku
} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
