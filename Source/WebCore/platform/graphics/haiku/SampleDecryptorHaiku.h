/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "SampleEncryptionHaiku.h"
#include <functional>
#include <memory>

extern "C" {
#include <libavcodec/packet.h>
}

namespace WebCore {

/**
 * @brief Decrypts coded frames for the decoders: all that they know of a CDM.
 *
 * One belongs to each CDM instance (MediaKeys object), for all tracks and media elements that use it. Any thread may call it.
 *
 * It may answer at once, as ClearKeyDecryptorHaiku does, or later and on another thread, as one would that hands the frames to
 * another process. So callers have to count on both. There is nothing to cancel: who does not want the answer any more ignores it.
 */
class SampleDecryptorHaiku {
public:
    enum class Result : uint8_t {
        Decrypted,
        NoKey, /**< Try again after Observer::keysChanged(). */
        Failed, /**< This frame cannot be decrypted. */
    };

    struct PacketDeleter {
        void operator()(AVPacket* packet) const { av_packet_free(&packet); }
    };
    using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;

    /** @brief Gets the clear frame, or the encrypted one back unchanged. May be called during decrypt(). */
    using Callback = std::function<void(Result, PacketPtr&&)>;

    /** @brief Hears that keys came, went or changed, on any thread. It may call decrypt() from there. */
    class Observer {
    public:
        virtual ~Observer() = default;
        virtual void keysChanged() = 0;
    };

    virtual ~SampleDecryptorHaiku() = default;

    /**
     * @brief Decrypts a packet, whose data may be shared with others and is not changed; its other fields stay as they are.
     * A wrong key is not an error here: the result is noise.
     */
    virtual void decrypt(PacketPtr&&, std::shared_ptr<const SampleEncryptionHaiku>, Callback&&) = 0;
    /**
     * @brief Adds an observer for as long as it exists. To miss no key, add it before the first decrypt(), and take note of
     * keysChanged() also while decrypt() goes on.
     */
    virtual void addObserver(std::weak_ptr<Observer>) = 0;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
