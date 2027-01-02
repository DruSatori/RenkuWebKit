/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "SampleDecryptorHaiku.h"
#include <array>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace WebCore {

/**
 * @brief The decryptor of Clear Key: the keys of a MediaKeys object's sessions, and OpenSSL.
 *
 * decrypt() answers before it returns. setKeys() and decrypt() can run at the same time on different threads; a frame is
 * decrypted with the keys there were when it began. Keys are wiped from memory when they are dropped.
 *
 * All AES is OpenSSL's. What is done here is to tell it which bytes belong together ('cenc' and 'cbcs' of ISO/IEC 23001-7, as far
 * as SampleEncryptionHaiku describes them).
 *
 * Only uses OpenSSL, FFmpeg's AVPacket and the C++ standard library, for Tools/haiku-tests/mse/encryption-test.
 */
class ClearKeyDecryptorHaiku final : public SampleDecryptorHaiku {
public:
    static constexpr size_t keySize = 16;

    ClearKeyDecryptorHaiku() = default;
    ~ClearKeyDecryptorHaiku();
    ClearKeyDecryptorHaiku(const ClearKeyDecryptorHaiku&) = delete;
    ClearKeyDecryptorHaiku& operator=(const ClearKeyDecryptorHaiku&) = delete;

    /** @brief Forgets all keys and takes these, pairs of key ID and key. One that is not keySize bytes long is left out. */
    void setKeys(std::span<const std::pair<std::vector<uint8_t>, std::vector<uint8_t>>>);

    void decrypt(PacketPtr&&, std::shared_ptr<const SampleEncryptionHaiku>, Callback&&) final;
    void addObserver(std::weak_ptr<Observer>) final;

private:
    /** @brief Wipes itself. */
    struct Key {
        Key() = default;
        Key(const Key&) = default;
        Key& operator=(const Key&) = default;
        ~Key();
        std::array<uint8_t, keySize> bytes { };
    };
    std::optional<Key> key(const std::vector<uint8_t>& keyID) const;

    mutable std::mutex m_lock; // For what follows. Never held while decrypting or calling out.
    std::map<std::vector<uint8_t>, Key> m_keys;
    std::vector<std::weak_ptr<Observer>> m_observers;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
