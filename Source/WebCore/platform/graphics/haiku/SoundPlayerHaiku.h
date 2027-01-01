/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#include <SoundPlayer.h>
#include <cstdint>
#include <memory>

namespace WebCore {

/**
 * @brief A BSoundPlayer that is deleted before the process ends, whoever uses it then.
 *
 * All programs share one list of 2047 sound buffers, and a player takes up to 23 of them. What a process does not give back before it
 * ends stays in the list for ever, and when the list is full, no program can play sound any more. So all players of this process are
 * known here, and when it ends in order (WTF::terminateProcess(), exitProcess()), on whatever thread, those that are left are deleted.
 *
 * Other threads go on meanwhile. So every call goes through here and has the player's lock as long as it takes, and the end takes that
 * lock, too. Later calls find no player and do nothing. The end waits for all of this 0.3 s at most: a call that the media servers do
 * not answer keeps its player, whose buffers are left behind then.
 *
 * The player's own function must not call any of this: it is waited for with the lock held.
 */
class SoundPlayerHaiku {
public:
    struct Player;

    /**
     * @brief Null if no sound would come out of it. Asks the media servers, so not on the main thread.
     *
     * With a full list BSoundPlayer::InitCheck() is good nevertheless, but the player never asks for sound. This finds out.
     */
    static std::unique_ptr<SoundPlayerHaiku> create(const media_raw_audio_format&, const char* name, BSoundPlayer::BufferPlayerFunc, void* cookie);

    /** @brief Waits until all is played and the function has returned for the last time, also if the end of the process is at it. */
    ~SoundPlayerHaiku();

    bool start();
    void stop(); /**< Does not wait. */
    int64_t latency(); /**< As BSoundPlayer::Latency(), in microseconds. 0 after an error. */
    media_raw_audio_format format();

private:
    explicit SoundPlayerHaiku(std::shared_ptr<Player>&&);

    const std::shared_ptr<Player> m_player;
};

} // namespace WebCore
