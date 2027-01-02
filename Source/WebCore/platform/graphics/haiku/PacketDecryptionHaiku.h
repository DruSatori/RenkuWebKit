/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "SampleDecryptorHaiku.h"
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <wtf/StdLibExtras.h>

namespace WebCore {

/**
 * @brief How a decoder thread gets its encrypted packets decrypted: the part that VideoDecoderHaiku and AudioDecoderHaiku share.
 *
 * It belongs to the State that a decoder's owner and its thread share, and uses that one's lock and condition. The thread calls
 * decrypt() before it decodes, and waits in there for the decryptor's answer and, if the key is missing, for the key: without a
 * limit, as the page may ask the user for it. Nothing is lost meanwhile. A flush and the end of the decoder interrupt it.
 *
 * Without a decryptor no key is there.
 */
class PacketDecryptionHaiku {
public:
    /** @brief The owner's: a CDM instance was attached, or, if null, detached. Frames that were decoded before are not affected. */
    template<typename SharedState> static void setDecryptor(const std::shared_ptr<SharedState>& state, std::shared_ptr<SampleDecryptorHaiku> decryptor)
    {
        auto observer = std::make_shared<KeyObserver<SharedState>>(state);
        if (decryptor)
            decryptor->addObserver(observer); // Before it is used, to miss nothing.
        {
            std::lock_guard locker { state->lock };
            std::swap(state->decryption.m_decryptor, decryptor);
            state->decryption.m_observer = WTF::move(observer);
            state->decryption.m_mayHaveNewKeys = true;
        }
        state->changed.notify_all();
    }

    /** @brief With the lock. The presentation time of the packet whose key is missing. Everything before it in decoding order was decoded. */
    std::optional<int64_t> keyWaitTime() const { return m_keyWaitTime; }

    /**
     * @brief The decoder thread's, without the lock: decrypts @a packet.data, which then is clear.
     * @param isCurrent with the lock: false once the packet does not matter any more.
     * @param beforeWaiting without the lock: the key is missing, and it will take a while.
     * @param waitingChanged without the lock: keyWaitTime() has changed.
     * @return false if the packet cannot be decoded. Then @a packet.data is null if it does not matter any more.
     */
    template<typename SharedState, typename Packet, typename IsCurrent, typename BeforeWaiting, typename WaitingChanged>
    static bool decrypt(const std::shared_ptr<SharedState>& state, Packet& packet, IsCurrent&& isCurrent, BeforeWaiting&& beforeWaiting, WaitingChanged&& waitingChanged)
    {
        using Result = SampleDecryptorHaiku::Result;
        struct Answer {
            std::optional<Result> result;
            SampleDecryptorHaiku::PacketPtr packet;
        };
        auto& decryption = state->decryption;
        bool isWaiting = false;
        auto setKeyWaitTime = [&](std::optional<int64_t> time) {
            {
                std::lock_guard locker { state->lock };
                decryption.m_keyWaitTime = time;
            }
            isWaiting = time.has_value();
            waitingChanged();
        };

        Result result = Result::NoKey;
        bool isStillCurrent = true;
        while (true) {
            std::shared_ptr<SampleDecryptorHaiku> decryptor;
            {
                std::lock_guard locker { state->lock };
                isStillCurrent = isCurrent();
                decryptor = decryption.m_decryptor;
                decryption.m_mayHaveNewKeys = false; // What comes from here on is noticed.
            }
            if (!isStillCurrent)
                break;
            if (decryptor) {
                // The answer may come after this thread has gone on: it has its own references.
                auto answer = std::make_shared<Answer>();
                decryptor->decrypt(SampleDecryptorHaiku::PacketPtr(packet.data.release()), packet.encryption, [state, answer](Result result, SampleDecryptorHaiku::PacketPtr&& data) {
                    {
                        std::lock_guard locker { state->lock };
                        answer->result = result;
                        answer->packet = WTF::move(data);
                    }
                    state->changed.notify_all();
                });
                std::unique_lock locker { state->lock };
                state->changed.wait(locker, [&] { return answer->result || !isCurrent(); });
                isStillCurrent = isCurrent();
                if (!isStillCurrent)
                    break;
                result = *answer->result;
                packet.data.reset(answer->packet.release());
            }
            if (result != Result::NoKey)
                break;
            if (!isWaiting) {
                beforeWaiting();
                setKeyWaitTime(packet.presentationTime);
            }
            std::unique_lock locker { state->lock };
            state->changed.wait(locker, [&] { return decryption.m_mayHaveNewKeys || !isCurrent(); });
        }
        if (!isStillCurrent)
            packet.data.reset();
        if (isWaiting)
            setKeyWaitTime(std::nullopt);
        return isStillCurrent && result == Result::Decrypted;
    }

private:
    template<typename SharedState> class KeyObserver final : public SampleDecryptorHaiku::Observer {
    public:
        explicit KeyObserver(const std::shared_ptr<SharedState>& state)
            : m_state(state)
        {
        }

    private:
        void keysChanged() final
        {
            auto state = m_state.lock();
            if (!state)
                return;
            {
                std::lock_guard locker { state->lock };
                // Also from a decryptor that was replaced meanwhile: then it is one attempt too many.
                state->decryption.m_mayHaveNewKeys = true;
            }
            state->changed.notify_all();
        }

        const std::weak_ptr<SharedState> m_state;
    };

    // All with the lock.
    std::shared_ptr<SampleDecryptorHaiku> m_decryptor;
    std::shared_ptr<SampleDecryptorHaiku::Observer> m_observer;
    bool m_mayHaveNewKeys { false };
    std::optional<int64_t> m_keyWaitTime;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
