/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "ClearKeyDecryptorHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include <algorithm>
#include <limits>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <utility>
#include <wtf/StdLibExtras.h>

extern "C" {
#include <libavcodec/packet.h>
}

namespace WebCore {

namespace {

constexpr size_t blockSize = 16;

/** @brief Decrypts consecutive bytes with OpenSSL. */
class Cipher {
public:
    Cipher(const EVP_CIPHER* cipher, std::span<const uint8_t, blockSize> key)
        : m_context(EVP_CIPHER_CTX_new())
    {
        m_ok = m_context && EVP_DecryptInit_ex(m_context, cipher, nullptr, key.data(), nullptr) == 1 && EVP_CIPHER_CTX_set_padding(m_context, 0) == 1;
    }
    ~Cipher() { EVP_CIPHER_CTX_free(m_context); } // Wipes the key.
    Cipher(const Cipher&) = delete;
    Cipher& operator=(const Cipher&) = delete;

    void setIV(const std::array<uint8_t, blockSize>& iv)
    {
        m_ok = m_ok && EVP_DecryptInit_ex(m_context, nullptr, nullptr, nullptr, iv.data()) == 1;
    }

    /** @brief In CBC only whole blocks. Both have the same size, below 2^31: a packet's. */
    void decrypt(std::span<const uint8_t> source, std::span<uint8_t> destination)
    {
        int written = 0;
        m_ok = m_ok && (source.empty() || (EVP_DecryptUpdate(m_context, destination.data(), &written, source.data(), static_cast<int>(source.size())) == 1
            && static_cast<size_t>(written) == source.size()));
    }

    bool ok() const { return m_ok; }

private:
    EVP_CIPHER_CTX* const m_context;
    bool m_ok { false };
};

/** @brief Calls @a function(offset, size) for each encrypted part. The parts fit the frame. */
template<typename Function> void forEachEncryptedPart(const SampleEncryptionHaiku& encryption, size_t size, Function&& function)
{
    if (encryption.subsamples.empty())
        return function(0, size);
    size_t offset = 0;
    for (auto& subsample : encryption.subsamples) {
        offset += subsample.clear;
        if (subsample.encrypted)
            function(offset, subsample.encrypted);
        offset += subsample.encrypted;
    }
}

/**
 * @brief AES-CTR: one key stream for all parts.
 *
 * The second half of the counter block counts by itself: it wraps without a carry into the first half. OpenSSL counts in all 128
 * bits, so there it has to be told to go on.
 */
bool decryptCenc(const SampleEncryptionHaiku& encryption, std::span<const uint8_t, blockSize> key, std::span<const uint8_t> source, std::span<uint8_t> destination)
{
    Cipher cipher(EVP_aes_128_ctr(), key);
    cipher.setIV(encryption.iv);
    uint64_t counter = 0;
    for (size_t i = 8; i < blockSize; i++)
        counter = counter << 8 | encryption.iv[i];
    const uint64_t blocksLeft = -counter; // Before it wraps; 0 stands for 2^64.
    uint64_t bytesLeft = blocksLeft && blocksLeft < (1ull << 32) ? blocksLeft * blockSize : std::numeric_limits<uint64_t>::max();

    forEachEncryptedPart(encryption, source.size(), [&](size_t offset, size_t size) {
        while (size) {
            const size_t part = std::min<uint64_t>(size, bytesLeft);
            cipher.decrypt(source.subspan(offset, part), destination.subspan(offset, part));
            offset += part;
            size -= part;
            bytesLeft -= part;
            if (!bytesLeft) {
                auto iv = encryption.iv;
                std::fill(iv.begin() + 8, iv.end(), 0);
                cipher.setIV(iv);
                bytesLeft = std::numeric_limits<uint64_t>::max();
            }
        }
    });
    return cipher.ok();
}

/** @brief AES-CBC, from the IV again for each part. Blocks that the pattern skips and a rest of less than a block are clear. */
bool decryptCbcs(const SampleEncryptionHaiku& encryption, std::span<const uint8_t, blockSize> key, std::span<const uint8_t> source, std::span<uint8_t> destination)
{
    Cipher cipher(EVP_aes_128_cbc(), key);
    const bool hasPattern = encryption.cryptBlocks && encryption.skipBlocks;
    forEachEncryptedPart(encryption, source.size(), [&](size_t offset, size_t size) {
        cipher.setIV(encryption.iv);
        size_t blocks = size / blockSize;
        while (blocks) {
            const size_t crypt = hasPattern ? std::min<size_t>(blocks, encryption.cryptBlocks) : blocks;
            cipher.decrypt(source.subspan(offset, crypt * blockSize), destination.subspan(offset, crypt * blockSize));
            const size_t skip = std::min<size_t>(blocks - crypt, encryption.skipBlocks);
            offset += (crypt + skip) * blockSize;
            blocks -= crypt + skip;
        }
    });
    return cipher.ok();
}

} // namespace

void SampleDecryptorHaiku::PacketDeleter::operator()(AVPacket* packet) const
{
    av_packet_free(&packet);
}

ClearKeyDecryptorHaiku::Key::~Key()
{
    OPENSSL_cleanse(bytes.data(), bytes.size());
}

ClearKeyDecryptorHaiku::~ClearKeyDecryptorHaiku() = default;

void ClearKeyDecryptorHaiku::setKeys(std::span<const std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> keys)
{
    std::map<std::vector<uint8_t>, Key> newKeys;
    for (auto& [id, value] : keys) {
        if (value.size() == keySize)
            std::copy(value.begin(), value.end(), newKeys[id].bytes.begin());
    }
    std::vector<std::shared_ptr<Observer>> observers;
    {
        std::lock_guard locker { m_lock };
        m_keys.swap(newKeys);
        std::erase_if(m_observers, [](auto& observer) { return observer.expired(); });
        for (auto& weakObserver : m_observers) {
            if (auto observer = weakObserver.lock())
                observers.push_back(WTF::move(observer));
        }
    }
    for (auto& observer : observers)
        observer->keysChanged();
}

void ClearKeyDecryptorHaiku::addObserver(std::weak_ptr<Observer> observer)
{
    std::lock_guard locker { m_lock };
    std::erase_if(m_observers, [](auto& other) { return other.expired(); });
    m_observers.push_back(WTF::move(observer));
}

std::optional<ClearKeyDecryptorHaiku::Key> ClearKeyDecryptorHaiku::key(const std::vector<uint8_t>& keyID) const
{
    std::lock_guard locker { m_lock };
    auto key = m_keys.find(keyID);
    return key == m_keys.end() ? std::nullopt : std::make_optional(key->second);
}

void ClearKeyDecryptorHaiku::decrypt(PacketPtr&& packet, std::shared_ptr<const SampleEncryptionHaiku> encryption, Callback&& callback)
{
    // The reader checked the sizes, but this is where memory would be hit.
    if (packet->size <= 0 || !encryption->fits(packet->size))
        return callback(Result::Failed, WTF::move(packet));
    auto key = this->key(encryption->keyID);
    if (!key)
        return callback(Result::NoKey, WTF::move(packet));

    PacketPtr clear(av_packet_alloc());
    if (!clear || av_new_packet(clear.get(), packet->size) < 0 || av_packet_copy_props(clear.get(), packet.get()) < 0)
        return callback(Result::Failed, WTF::move(packet));
    const std::span<const uint8_t> source(packet->data, packet->size);
    const std::span<uint8_t> destination(clear->data, clear->size);
    memcpySpan(destination, source); // What is clear; the rest is written over.
    const bool isDecrypted = encryption->scheme == SampleEncryptionHaiku::Scheme::Cenc ? decryptCenc(*encryption, key->bytes, source, destination)
        : decryptCbcs(*encryption, key->bytes, source, destination);
    if (!isDecrypted)
        return callback(Result::Failed, WTF::move(packet));
    callback(Result::Decrypted, WTF::move(clear));
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
