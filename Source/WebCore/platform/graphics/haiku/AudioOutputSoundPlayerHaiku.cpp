/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "AudioOutputSoundPlayerHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "SoundPlayerTeardownHaiku.h"
#include <algorithm>
#include <wtf/StdLibExtras.h>

namespace WebCore {

static constexpr size_t bytesPerFrame = 2 * sizeof(float);

std::unique_ptr<AudioOutputHaiku> AudioOutputSoundPlayerHaiku::create(int rate, Fill&& fill)
{
    waitForSoundPlayerTeardowns();

    media_raw_audio_format format = media_raw_audio_format::wildcard; // The buffer size is the mixer's choice.
    format.frame_rate = rate;
    format.channel_count = 2;
    format.format = media_raw_audio_format::B_AUDIO_FLOAT;
    format.byte_order = B_MEDIA_HOST_ENDIAN;
    std::unique_ptr<AudioOutputSoundPlayerHaiku> output(new AudioOutputSoundPlayerHaiku(format, WTF::move(fill)));
    if (output->m_player->InitCheck() != B_OK)
        return nullptr;
    auto actual = output->m_player->Format();
    if (actual.frame_rate != format.frame_rate || actual.channel_count != format.channel_count || actual.format != format.format || actual.byte_order != format.byte_order)
        return nullptr;
    return output;
}

AudioOutputSoundPlayerHaiku::AudioOutputSoundPlayerHaiku(const media_raw_audio_format& format, Fill&& fill)
    : m_fill(WTF::move(fill))
    , m_player(makeUniqueWithoutFastMallocCheck<BSoundPlayer>(&format, "HTML5 Audio (MSE)", play, nullptr, this))
{
}

AudioOutputSoundPlayerHaiku::~AudioOutputSoundPlayerHaiku()
{
    willBeDestroyed();
    m_player = nullptr; // Returns when play() has, for the last time.
    soundPlayerTeardownEnded();
}

void AudioOutputSoundPlayerHaiku::willBeDestroyed()
{
    if (!m_isCounted.exchange(true))
        soundPlayerTeardownBegan();
}

bool AudioOutputSoundPlayerHaiku::start()
{
    return m_player->Start() == B_OK;
}

void AudioOutputSoundPlayerHaiku::stop()
{
    m_player->Stop(false); // The renderer has it play silence for a while before.
}

int64_t AudioOutputSoundPlayerHaiku::latency()
{
    // From the call of play() on: the node is called this long before the performance time of the buffer. 0 after an error.
    return m_player->Latency();
}

/** @brief The media node's real-time thread. */
void AudioOutputSoundPlayerHaiku::play(void* cookie, void* buffer, size_t size, const media_raw_audio_format&)
{
    const size_t frames = size / bytesPerFrame;
    static_cast<AudioOutputSoundPlayerHaiku*>(cookie)->m_fill(static_cast<float*>(buffer), frames);
    std::fill_n(static_cast<char*>(buffer) + frames * bytesPerFrame, size % bytesPerFrame, 0);
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
