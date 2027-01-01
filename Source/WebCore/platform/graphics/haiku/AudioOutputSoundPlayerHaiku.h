/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include "AudioOutputHaiku.h"
#include "SoundPlayerHaiku.h"
#include <atomic>

namespace WebCore {

/**
 * @brief The sound card, or whatever the system mixer plays to: a BSoundPlayer of its own for each AudioRendererHaiku.
 *
 * Everything here asks the media servers, which can take 15 seconds each time if they do not answer, or longer if a
 * connection is half made. So it all happens on the renderer's thread, which nobody waits for. If the web process ends
 * meanwhile, the thread ends with it: the process leaves through _exit() when the UI process is gone or closes the
 * connection, so no destructor of libmedia runs while the thread is in there. SoundPlayerHaiku gives back what the media
 * servers would keep of it.
 *
 * A BSoundPlayer that is going away is counted (SoundPlayerTeardownHaiku.h) from willBeDestroyed() until it is deleted, and a
 * new one waits for up to two seconds until none is, like the progressive player's.
 *
 * The volume is not BSoundPlayer's: SetVolume() cannot reach silence and moves a slider in the system's mixer.
 */
class AudioOutputSoundPlayerHaiku final : public AudioOutputHaiku {
public:
    /** @brief An AudioOutputHaiku::Factory. Null if there is no mixer to play to. */
    static std::unique_ptr<AudioOutputHaiku> create(int rate, Fill&&);
    ~AudioOutputSoundPlayerHaiku() final;

    bool start() final;
    void stop() final;
    int64_t latency() final;
    void willBeDestroyed() final;

private:
    AudioOutputSoundPlayerHaiku(const media_raw_audio_format&, Fill&&);
    static void play(void* cookie, void* buffer, size_t, const media_raw_audio_format&);

    const Fill m_fill;
    std::atomic<bool> m_isCounted { false };
    std::unique_ptr<SoundPlayerHaiku> m_player;
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
