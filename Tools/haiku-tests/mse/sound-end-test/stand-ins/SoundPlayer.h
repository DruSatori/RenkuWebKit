/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once
#include <OS.h>
#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>

struct media_multi_audio_format;
struct media_raw_audio_format {
    float frame_rate { 0 };
    static const media_multi_audio_format wildcard;
};
struct media_multi_audio_format : media_raw_audio_format { };
inline const media_multi_audio_format media_raw_audio_format::wildcard { };

/** @brief The list all programs share. A group takes what it needs, one by one, and keeps what it got when it was not enough. */
struct SoundBuffers {
    static constexpr int most = 2047;
    static inline std::atomic<int> used { 0 };
    static int take(int count)
    {
        int got = 0;
        for (; got < count; got++) {
            if (used.fetch_add(1) >= most) {
                used--;
                break;
            }
        }
        return got;
    }
};

/** @brief Takes 23 buffers, calls its function from a thread of its own, and every call takes a while and looks at what the destructor frees. */
class BSoundPlayer {
public:
    using BufferPlayerFunc = void (*)(void*, void*, size_t, const media_raw_audio_format&);
    using EventNotifierFunc = void (*)(void*, int, ...);

    static inline std::atomic<bool> startHangs { false };

    BSoundPlayer(const media_raw_audio_format* format, const char*, BufferPlayerFunc function, EventNotifierFunc, void* cookie)
        : m_format(new media_raw_audio_format(*format))
        , m_buffers(SoundBuffers::take(23))
    {
        snooze(random() % 2000);
        m_thread = std::thread([this, function, cookie] {
            char buffer[64];
            while (!m_isEnding) {
                if (m_isPlaying && m_buffers == 23)
                    function(cookie, buffer, sizeof(buffer), *m_format);
                snooze(200);
            }
        });
    }
    ~BSoundPlayer()
    {
        if (m_isPlaying)
            Stop();
        m_isEnding = true;
        m_thread.join();
        m_format = nullptr;
        SoundBuffers::used -= m_buffers;
    }
    status_t InitCheck() { return B_OK; } // also with too few buffers
    status_t Start()
    {
        if (startHangs)
            snooze(5000000);
        use();
        m_isPlaying = true;
        return B_OK;
    }
    void Stop(bool block = true)
    {
        use();
        m_isPlaying = false;
        if (block)
            snooze(20000);
    }
    bigtime_t Latency()
    {
        use();
        return 1000;
    }
    media_raw_audio_format Format()
    {
        use();
        return *m_format;
    }

private:
    void use()
    {
        for (int i = 0; i < 3; i++) {
            m_uses += m_format->frame_rate > 0;
            snooze(random() % 100);
        }
    }

    std::unique_ptr<media_raw_audio_format> m_format;
    const int m_buffers;
    std::atomic<int> m_uses { 0 };
    std::atomic<bool> m_isPlaying { false };
    std::atomic<bool> m_isEnding { false };
    std::thread m_thread;
};
