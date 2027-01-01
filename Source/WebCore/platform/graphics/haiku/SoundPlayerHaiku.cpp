/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Of WTF only what ends the process, for Tools/haiku-tests/mse/sound-end-test.
#include "config.h"
#include "SoundPlayerHaiku.h"

#include <BufferGroup.h>
#include <OS.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>
#include <wtf/WTFProcess.h>

namespace WebCore {

struct SoundPlayerHaiku::Player {
    std::mutex lock; // for each use of the player
    BSoundPlayer* player { nullptr }; // null once it is deleted
};

namespace {

struct Players {
    std::mutex lock; // never taken while a Player's is held, nor the other way round
    std::condition_variable changed;
    std::vector<std::shared_ptr<SoundPlayerHaiku::Player>> all;
    unsigned inWork { 0 }; // being made or deleted just now
    bool processIsEnding { false };

    void workDone()
    {
        std::lock_guard locker { lock };
        inWork--;
        changed.notify_all();
    }
};

Players& players()
{
    static auto& players = *new Players; // exit() must not destroy it under the other threads
    return players;
}

status_t deletePlayerAtExit(void* argument)
{
    std::unique_ptr<std::shared_ptr<SoundPlayerHaiku::Player>> shared(static_cast<std::shared_ptr<SoundPlayerHaiku::Player>*>(argument));
    {
        auto& player = **shared;
        std::lock_guard locker { player.lock };
        if (player.player) {
            // Its destructor would wait until all is played, 0.2 s on some machines.
            player.player->Stop(false);
            delete std::exchange(player.player, nullptr);
        }
    }
    players().workDone();
    return B_OK;
}

/** @brief On the thread that ends the process, or on several. */
void deletePlayersBeforeProcessEnds()
{
    constexpr auto longestWait = std::chrono::milliseconds(300); // less than BWebPage::ShutdownOnce() gives the process
    auto& players = WebCore::players();
    std::unique_lock locker { players.lock };
    if (!std::exchange(players.processIsEnding, true)) {
        for (auto& player : std::exchange(players.all, { })) {
            auto* argument = new std::shared_ptr<SoundPlayerHaiku::Player>(player);
            thread_id thread = spawn_thread(deletePlayerAtExit, "end of sound", B_NORMAL_PRIORITY, argument);
            if (thread < 0) {
                delete argument;
                continue;
            }
            players.inWork++;
            resume_thread(thread);
        }
    }
    players.changed.wait_for(locker, longestWait, [&] { return !players.inWork; });
}

/** @brief Whether the list of buffers has room. If a player did not get all of its buffers, those it did get have filled it. */
bool canAddSoundBuffer()
{
    BBufferGroup group(64, 1); // 0.1 ms on a Raspberry Pi 4
    return group.InitCheck() == B_OK;
}

} // namespace

std::unique_ptr<SoundPlayerHaiku> SoundPlayerHaiku::create(const media_raw_audio_format& format, const char* name, BSoundPlayer::BufferPlayerFunc function, void* cookie)
{
    auto& players = WebCore::players();
    {
        std::lock_guard locker { players.lock };
        if (players.processIsEnding)
            return nullptr;
        WTF::setCallBeforeProcessEnds(deletePlayersBeforeProcessEnds);
        players.inWork++; // the end waits for it, too
    }
    auto shared = std::make_shared<Player>();
    shared->player = new BSoundPlayer(&format, name, function, nullptr, cookie);
    const bool isUsable = shared->player->InitCheck() == B_OK && canAddSoundBuffer();
    {
        std::lock_guard locker { players.lock };
        if (isUsable && !players.processIsEnding) {
            players.all.push_back(shared);
            players.inWork--;
            players.changed.notify_all();
            return std::unique_ptr<SoundPlayerHaiku>(new SoundPlayerHaiku(std::move(shared)));
        }
    }
    delete shared->player;
    players.workDone();
    return nullptr;
}

SoundPlayerHaiku::SoundPlayerHaiku(std::shared_ptr<Player>&& player)
    : m_player(std::move(player))
{
}

SoundPlayerHaiku::~SoundPlayerHaiku()
{
    auto& players = WebCore::players();
    {
        std::lock_guard locker { players.lock };
        std::erase(players.all, m_player);
        players.inWork++;
    }
    {
        std::lock_guard locker { m_player->lock };
        delete std::exchange(m_player->player, nullptr); // stops it first, and waits
    }
    players.workDone();
}

bool SoundPlayerHaiku::start()
{
    std::lock_guard locker { m_player->lock };
    return m_player->player && m_player->player->Start() == B_OK;
}

void SoundPlayerHaiku::stop()
{
    std::lock_guard locker { m_player->lock };
    if (m_player->player)
        m_player->player->Stop(false);
}

int64_t SoundPlayerHaiku::latency()
{
    std::lock_guard locker { m_player->lock };
    return m_player->player ? m_player->player->Latency() : 0;
}

media_raw_audio_format SoundPlayerHaiku::format()
{
    std::lock_guard locker { m_player->lock };
    if (!m_player->player)
        return media_raw_audio_format::wildcard;
    return m_player->player->Format();
}

} // namespace WebCore
