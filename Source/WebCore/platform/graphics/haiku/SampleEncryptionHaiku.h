/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <array>
#include <cstdint>
#include <vector>

namespace WebCore {

/**
 * @brief How one coded frame is encrypted: everything a decryptor needs besides the key.
 *
 * Made by EncryptionReaderHaiku.cpp from the file, immutable and shared after that. A frame without one is clear.
 */
struct SampleEncryptionHaiku {
    enum class Scheme : uint8_t {
        Cenc, /**< AES-128 CTR. The encrypted parts of the frame form one stream. WebM's encryption is the same. */
        Cbcs, /**< AES-128 CBC over whole blocks. The IV and the pattern begin anew with each encrypted part. */
    };

    /** @brief Clear bytes, then encrypted ones. */
    struct Subsample {
        uint32_t clear { 0 };
        uint32_t encrypted { 0 };
    };

    Scheme scheme { Scheme::Cenc };
    uint8_t cryptBlocks { 0 }; /**< Cbcs: of each cryptBlocks + skipBlocks blocks only the first cryptBlocks are encrypted. Both 0: all are. */
    uint8_t skipBlocks { 0 };
    std::array<uint8_t, 16> iv { }; /**< An IV of 8 bytes in the file is the first half; the rest is 0. */
    std::vector<uint8_t> keyID;
    std::vector<Subsample> subsamples; /**< Empty: the whole frame is encrypted. */

    /** @brief Whether the parts add up to a frame of @a size bytes, no more and no less. */
    bool fits(uint64_t size) const
    {
        uint64_t sum = 0; // No overflow: less than 2^31 parts of less than 2^33 bytes.
        for (auto& subsample : subsamples)
            sum += uint64_t(subsample.clear) + subsample.encrypted;
        return subsamples.empty() || sum == size;
    }

    size_t sizeInBytes() const { return sizeof(*this) + keyID.capacity() + subsamples.capacity() * sizeof(Subsample); }
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
