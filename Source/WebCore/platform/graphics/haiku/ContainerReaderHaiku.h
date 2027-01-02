/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "SampleEncryptionHaiku.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace WebCore {

/**
 * @brief Reading MP4 boxes and EBML elements from memory, for MediaSourceDemuxerHaiku.cpp and EncryptionReaderHaiku.cpp.
 */
namespace ContainerReaderHaiku {

inline uint32_t readBigEndian32(const uint8_t* data)
{
    return (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) | (uint32_t(data[2]) << 8) | data[3];
}

inline uint64_t readBigEndian64(const uint8_t* data)
{
    return (uint64_t(readBigEndian32(data)) << 32) | readBigEndian32(data + 4);
}

constexpr uint32_t fourCC(const char (&code)[5])
{
    return (uint32_t(uint8_t(code[0])) << 24) | (uint32_t(uint8_t(code[1])) << 16) | (uint32_t(uint8_t(code[2])) << 8) | uint8_t(code[3]);
}

/**
 * @brief Takes the first box off @a remaining, a box sequence that is complete in memory.
 * @return false if the box does not fit in it.
 */
inline bool takeBox(std::span<const uint8_t>& remaining, uint32_t& type, std::span<const uint8_t>& payload)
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
    /** Of each frame, null for a clear one; empty if all are clear. */
    std::vector<std::shared_ptr<const SampleEncryptionHaiku>> encryption;

    uint32_t duration(uint32_t index) const
    {
        return hasDurations ? readBigEndian32(entries.data() + index * entrySize) : defaultDuration;
    }

    uint32_t size(uint32_t index) const
    {
        return hasSizes ? readBigEndian32(entries.data() + index * entrySize + (hasDurations ? 4 : 0)) : defaultSize;
    }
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
inline ReadStatus readVariableInteger(std::span<const uint8_t> data, bool isID, uint64_t& value, size_t& length, bool& allOnes)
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

inline ReadStatus readEBMLElementHeader(std::span<const uint8_t> data, EBMLElementHeader& header)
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

} // namespace ContainerReaderHaiku
} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
