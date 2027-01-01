/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// SoundPlayerHaiku, the real one, with stand-ins for the Media Kit, on any system: a process with sound players ends while other threads make, start, stop, ask and
// delete them. Each round is a process of its own. Run by run.sh, with the address checker and with the thread checker.

#include "SoundPlayerHaiku.h"

#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>
#include <wtf/WTFProcess.h>

using namespace WebCore;
using Clock = std::chrono::steady_clock;

static int passed = 0;
static int failed = 0;

static void expect(bool good, const char* what)
{
    good ? passed++ : failed++;
    printf("%s: %s\n", good ? "PASS" : "FAIL", what);
    fflush(stdout);
}

/** @brief What the function writes to. If it is called after the player is said to be gone, the address checker sees it. */
struct Cookie {
    std::atomic<int> calls { 0 };
    std::unique_ptr<int> inner { new int(0) };
};

static void play(void* cookie, void*, size_t, const media_raw_audio_format&)
{
    auto& c = *static_cast<Cookie*>(cookie);
    c.calls += 1 + *c.inner;
}

static const media_raw_audio_format format { 48000 };

/** @brief A media element: a thread that uses its player at a high rate, and now and then makes a new one. */
static void useAtRandom(unsigned seed)
{
    for (;;) {
        auto cookie = std::make_unique<Cookie>();
        auto player = SoundPlayerHaiku::create(format, "test", play, cookie.get());
        for (int i = rand_r(&seed) % 60; player && i > 0; i--) {
            switch (rand_r(&seed) % 4) {
            case 0: player->start(); break;
            case 1: player->stop(); break;
            case 2: player->latency(); break;
            case 3: player->format(); break;
            }
        }
        player = nullptr;
        if (rand_r(&seed) % 2)
            snooze(rand_r(&seed) % 500);
    }
}

/** @brief As WTF::terminateProcess(). 0: all buffers were given back. */
[[noreturn]] static void end()
{
    if (auto call = callBeforeProcessEnds.load())
        call();
    _exit(SoundBuffers::used ? 3 : 0);
}

static int inProcess(void (*function)(unsigned), unsigned argument)
{
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        srandom(argument);
        function(argument);
        _exit(9);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 100 + WTERMSIG(status);
}

static void endWhileUsed(unsigned seed)
{
    for (unsigned i = 0; i < 4; i++)
        std::thread(useAtRandom, seed * 31 + i).detach();
    snooze(seed * 7919 % 30000);
    if (seed % 3 == 0)
        std::thread([] { end(); }).detach(); // two at once, as the connection's thread and the main thread
    end();
}

static void endWithoutPlayers(unsigned)
{
    end();
}

static void endWhileACallHangs(unsigned)
{
    Cookie cookies[3];
    std::unique_ptr<SoundPlayerHaiku> players[3];
    for (int i = 0; i < 3; i++)
        players[i] = SoundPlayerHaiku::create(format, "test", play, &cookies[i]);
    players[0]->start();
    BSoundPlayer::startHangs = true;
    std::thread([&] { players[1]->start(); }).detach();
    snooze(50000);
    auto start = Clock::now();
    callBeforeProcessEnds.load()();
    auto time = Clock::now() - start;
    _exit(time < std::chrono::milliseconds(600) && SoundBuffers::used == 23 ? 0 : 4); // only the one that hangs is left
}

static void useAfterTheEnd(unsigned)
{
    Cookie cookie;
    auto player = SoundPlayerHaiku::create(format, "test", play, &cookie);
    player->start();
    callBeforeProcessEnds.load()();
    const int calls = cookie.calls;
    const bool isGone = !player->start() && !player->latency() && !player->format().frame_rate && !SoundBuffers::used;
    player->stop();
    const bool isRefused = !SoundPlayerHaiku::create(format, "test", play, &cookie);
    player = nullptr;
    snooze(10000);
    _exit(isGone && isRefused && calls == cookie.calls ? 0 : 5);
}

static void fullList(unsigned missing)
{
    SoundBuffers::used = SoundBuffers::most - missing;
    Cookie cookie;
    auto player = SoundPlayerHaiku::create(format, "test", play, &cookie);
    const bool isRight = missing > 23 ? !!player : !player;
    player = nullptr;
    _exit(isRight && SoundBuffers::used == SoundBuffers::most - static_cast<int>(missing) ? 0 : 6);
}

int main(int argc, char** argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 300;
    int bad = 0;
    int last = 0;
    for (int i = 0; i < rounds; i++) {
        if (int result = inProcess(endWhileUsed, i)) {
            bad++;
            last = result;
        }
    }
    printf("%d rounds, %d bad, the last with %d\n", rounds, bad, last);
    expect(!bad, "the process ends while four threads use, make and delete players: no fault, no buffer left behind");
    expect(!inProcess(endWithoutPlayers, 0), "a process that never had a player");
    expect(!inProcess(endWhileACallHangs, 0), "a call that the media servers do not answer: its player is left alone, the others are deleted, and the end does not wait for it");
    expect(!inProcess(useAfterTheEnd, 0), "after the end calls do nothing, the function is not called, and there are no new players");
    expect(!inProcess(fullList, 0) && !inProcess(fullList, 10) && !inProcess(fullList, 22), "a full list: no player, and nothing taken");
    expect(!inProcess(fullList, 24), "room for just one player");
    printf("SUMMARY %s checks=%d failures=%d\n", failed ? "FAIL" : "PASS", passed + failed, failed);
    return !!failed;
}
