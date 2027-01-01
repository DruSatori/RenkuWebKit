/*
 * Copyright (C) 2014, 2024 Haiku, Inc
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "wtf/RunLoop.h"

#include <Application.h>
#include <Handler.h>
#include <Messenger.h>
#include <OS.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <stdio.h>
#include <wtf/Lock.h>

/*
The main idea behind this implementation of RunLoop for Haiku is to use a
BHandler to receive messages. WebKit uses one RunLoop per thread, including
the main thread, which already has a BApplication on it. So,

* If we're on the main thread, we attach the BHandler to the existing
  BApplication, or
* On all other threads, and in programs without a BApplication, run() waits on a
  semaphore and does the work itself. A BLooper of our own would not do:
  BLooper::Quit() calls exit_thread() in the looper's thread, so that run() would
  never return, and a program without a BApplication would end right there.
  There is no BHandler on these threads either: libbe's list of handlers is
  destroyed by exit(), and a thread that ends just then would free from it again.

Timers: each RunLoop's LoopHandler keeps its active timers in a map ordered by
deadline. A timer thread, spawned on first use, sleeps on a semaphore until the
earliest deadline, then posts a single 'tmrf' to the handler (a local port
write; nothing goes through the registrar), or wakes our own loop. The 'tmrf'
carries no timer pointer:
the handler fires whatever is due in the map at that point, so a stopped,
restarted or destroyed timer can never be reached through a stale message.
Only one 'tmrf' is in flight at a time. The map, the thread's bookkeeping and
TimerBase's scheduling fields are guarded by m_timerLock. As on the other
ports, start() may be called from any thread; stop() and destruction of an
active timer must happen on the RunLoop thread.
*/

namespace WTF {

// Deadline arithmetic; intervals may be huge (Seconds::infinity() clamps to INT64_MAX).
static bigtime_t addClamped(bigtime_t time, bigtime_t interval)
{
    return interval > B_INFINITE_TIMEOUT - time ? B_INFINITE_TIMEOUT : time + interval;
}

class LoopHandler
{
    public:
        ~LoopHandler()
        {
            delete m_receiver.load();
            if (m_loopSem >= 0)
                delete_sem(m_loopSem);
            if (m_timerThread < 0)
                return;
            {
                Locker locker { m_timerLock };
                m_quitting = true;
            }
            release_sem(m_timerSem);
            status_t result;
            wait_for_thread(m_timerThread, &result);
            delete_sem(m_timerSem);
        }

        // Called on the RunLoop thread, whose looper this is.
        void attachTo(BLooper& looper)
        {
            if (!m_receiver)
                m_receiver = new Receiver(*this);
            looper.LockLooper();
            looper.AddHandler(m_receiver.load());
            looper.UnlockLooper();

            Locker locker { m_timerLock };
            m_timerTarget = BMessenger(m_receiver.load());
            wakeTimerThreadIfNeeded();
        }

        // Null unless attached to a looper.
        BHandler* receiver() const { return m_receiver; }

        // The loop for threads without a BApplication. May be nested.
        void runOwnLoop(RunLoop& runLoop)
        {
            bool shouldStop = false;
            bool* outerShouldStop;
            {
                Locker locker { m_timerLock };
                if (m_loopSem < 0) {
                    m_loopSem = create_sem(0, "RunLoop");
                    RELEASE_ASSERT(m_loopSem >= 0);
                }
                outerShouldStop = std::exchange(m_shouldStop, &shouldStop);
                m_hasWork = true; // what was dispatched before we were here
                wakeTimerThreadIfNeeded();
            }

            for (;;) {
                bool hasWork;
                bool hasDueTimers;
                {
                    Locker locker { m_timerLock };
                    if (shouldStop) {
                        // An outer loop looks at the flags again before it sleeps.
                        m_shouldStop = outerShouldStop;
                        return;
                    }
                    hasWork = std::exchange(m_hasWork, false);
                    hasDueTimers = std::exchange(m_hasDueTimers, false);
                    m_isSleeping = !hasWork && !hasDueTimers;
                }
                if (hasWork)
                    runLoop.performWork();
                if (hasDueTimers)
                    fireDueTimers();
                if (!hasWork && !hasDueTimers) {
                    while (acquire_sem(m_loopSem) == B_INTERRUPTED) { }
                }
            }
        }

        // These two return false if the loop isn't ours. They may be called from any thread.
        bool stopOwnLoop()
        {
            Locker locker { m_timerLock };
            if (!m_shouldStop)
                return false;
            *m_shouldStop = true;
            wakeOwnLoop();
            return true;
        }

        bool wakeUpOwnLoop()
        {
            Locker locker { m_timerLock };
            if (!m_shouldStop)
                return false;
            m_hasWork = true;
            wakeOwnLoop();
            return true;
        }

        // May be called from any thread (e.g. JSC's GC thread scheduling heap timers).
        void schedule(RunLoop::TimerBase& timer, bigtime_t interval, bool repeat)
        {
            Locker locker { m_timerLock };
            if (timer.m_isActive)
                m_timers.erase({ timer.m_fireTime, timer.m_sequence });
            bigtime_t fireTime = addClamped(system_time(), interval);
            timer.m_interval = interval;
            timer.m_isRepeating = repeat;
            timer.m_fireTime = fireTime;
            timer.m_sequence = m_nextSequence++;
            timer.m_isActive = true;
            m_timers.emplace(std::make_pair(fireTime, timer.m_sequence), &timer);
            wakeTimerThreadIfNeeded();
        }

        void unschedule(RunLoop::TimerBase& timer)
        {
            Locker locker { m_timerLock };
            if (timer.m_isActive)
                m_timers.erase({ timer.m_fireTime, timer.m_sequence });
            timer.m_isActive = false;
            // No wake-up: the thread may wake at the old deadline and find nothing due.
        }

    private:
        class Receiver : public BHandler
        {
            public:
                Receiver(LoopHandler& owner)
                    : BHandler("RunLoop")
                    , m_owner(owner)
                {
                }

                void MessageReceived(BMessage* message) override
                {
                    if (message->what == 'loop') {
                        RunLoop::currentSingleton().performWork();
                    } else if (message->what == 'tmrf') {
                        m_owner.fireDueTimers();
                    } else {
                        message->PrintToStream();
                        BHandler::MessageReceived(message);
                    }
                }

            private:
                LoopHandler& m_owner;
        };

        using TimerKey = std::pair<bigtime_t, uint64_t>; // deadline, then start order

        void fireDueTimers()
        {
            {
                Locker locker { m_timerLock };
                m_firePosted = false;
                m_waitingUntil = B_INFINITE_TIMEOUT; // the thread sleeps until signalled
            }

            // Look each timer up again after every callback: a callback may stop,
            // restart or destroy any timer.
            bigtime_t now = system_time();
            for (;;) {
                RunLoop::TimerBase* timer;
                {
                    Locker locker { m_timerLock };
                    if (m_timers.empty() || m_timers.begin()->first.first > now)
                        break;
                    timer = m_timers.begin()->second;
                    m_timers.erase(m_timers.begin());
                    if (timer->m_isRepeating) {
                        bigtime_t next = addClamped(timer->m_fireTime, timer->m_interval);
                        // Fell behind (or zero interval): resume the period from now, no burst.
                        if (next <= now)
                            next = addClamped(now, std::max<bigtime_t>(timer->m_interval, 1));
                        timer->m_fireTime = next;
                        timer->m_sequence = m_nextSequence++;
                        m_timers.emplace(std::make_pair(next, timer->m_sequence), timer);
                    } else
                        timer->m_isActive = false;
                }
                timer->fired();
            }

            Locker locker { m_timerLock };
            wakeTimerThreadIfNeeded();
        }

        // Call after setting a flag. The loop looks at the flags before it sleeps, so
        // the semaphore is only needed, and only released once, while it sleeps.
        void wakeOwnLoop() WTF_REQUIRES_LOCK(m_timerLock)
        {
            if (std::exchange(m_isSleeping, false))
                release_sem_etc(m_loopSem, 1, B_DO_NOT_RESCHEDULE);
        }

        void wakeTimerThreadIfNeeded() WTF_REQUIRES_LOCK(m_timerLock)
        {
            if (m_timers.empty() || m_timers.begin()->first.first >= m_waitingUntil)
                return;
            if (m_timerThread < 0) {
                m_timerSem = create_sem(0, "RunLoop timers");
                m_timerThread = spawn_thread(timerThreadEntry, "RunLoop timers",
                    B_URGENT_DISPLAY_PRIORITY, this);
                RELEASE_ASSERT(m_timerSem >= 0 && m_timerThread >= 0);
                resume_thread(m_timerThread);
            }
            m_waitingUntil = m_timers.begin()->first.first;
            release_sem_etc(m_timerSem, 1, B_DO_NOT_RESCHEDULE);
        }

        static status_t timerThreadEntry(void* handler)
        {
            static_cast<LoopHandler*>(handler)->timerThreadLoop();
            return B_OK;
        }

        void timerThreadLoop()
        {
            m_timerLock.lock();
            while (!m_quitting) {
                bigtime_t deadline = B_INFINITE_TIMEOUT;
                // Without a target yet (RunLoop::run() not reached) wait for attachTo() or runOwnLoop().
                if (!m_firePosted && !m_timers.empty() && (m_shouldStop || m_timerTarget.IsValid()))
                    deadline = m_timers.begin()->first.first;

                if (deadline <= system_time()) {
                    m_firePosted = true;
                    m_waitingUntil = 0; // fireDueTimers() takes over the waking
                    if (m_shouldStop) {
                        m_hasDueTimers = true;
                        wakeOwnLoop();
                        continue;
                    }
                    BMessenger target = m_timerTarget;
                    m_timerLock.unlock();
                    // Fails harmlessly once the looper is gone (RunLoop::stop()).
                    target.SendMessage('tmrf');
                    m_timerLock.lock();
                    continue;
                }

                if (!m_firePosted)
                    m_waitingUntil = deadline;
                m_timerLock.unlock();
                acquire_sem_etc(m_timerSem, 1, B_ABSOLUTE_TIMEOUT, deadline);
                m_timerLock.lock();
            }
            m_timerLock.unlock();
        }

        std::atomic<BHandler*> m_receiver { nullptr };
        Lock m_timerLock;
        std::map<TimerKey, RunLoop::TimerBase*> m_timers WTF_GUARDED_BY_LOCK(m_timerLock);
        uint64_t m_nextSequence WTF_GUARDED_BY_LOCK(m_timerLock) { 0 };
        BMessenger m_timerTarget WTF_GUARDED_BY_LOCK(m_timerLock);
        bigtime_t m_waitingUntil WTF_GUARDED_BY_LOCK(m_timerLock) { B_INFINITE_TIMEOUT };
        bool m_firePosted WTF_GUARDED_BY_LOCK(m_timerLock) { false };
        bool m_quitting WTF_GUARDED_BY_LOCK(m_timerLock) { false };
        bool* m_shouldStop WTF_GUARDED_BY_LOCK(m_timerLock) { nullptr }; // of the innermost runOwnLoop()
        bool m_hasWork WTF_GUARDED_BY_LOCK(m_timerLock) { false };
        bool m_hasDueTimers WTF_GUARDED_BY_LOCK(m_timerLock) { false };
        bool m_isSleeping WTF_GUARDED_BY_LOCK(m_timerLock) { false }; // or about to
        sem_id m_loopSem { -1 };
        sem_id m_timerSem { -1 };
        thread_id m_timerThread { -1 };
};


RunLoop::RunLoop()
    : m_handler(new LoopHandler)
{
}

RunLoop::~RunLoop()
{
    stop();
    delete m_handler;
}

void RunLoop::run()
{
    auto& runLoop = currentSingleton();

    // Find the looper that we should attach our handler to. This thread may
    // already have one (likely the BApplication looper).
    BLooper* looper = BLooper::LooperForThread(find_thread(NULL));
    if (!looper && be_app) {
        // If BApplication has not been started yet and we are on the main
        // thread, it will almost certainly become this thread's BLooper in the
        // future.
        thread_info mainThread;
        int32 cookie = 0;
        get_next_thread_info(0, &cookie, &mainThread);
        if (find_thread(NULL) == mainThread.thread)
            looper = be_app;
    }
    if (!looper) {
        runLoop.m_handler->runOwnLoop(runLoop);
        return;
    }

    runLoop.m_handler->attachTo(*looper);

    // There might already be messages available to process, so lets address
    // those if there are any.
    runLoop.wakeUp();
}

void RunLoop::stop()
{
    if (m_handler->stopOwnLoop())
        return;

    BHandler* receiver = m_handler->receiver();
    if (!receiver || !receiver->LockLooper())
        return;

    BLooper* looper = receiver->Looper();
    looper->RemoveHandler(receiver);
    looper->Unlock();
}

void RunLoop::wakeUp()
{
    if (m_handler->wakeUpOwnLoop())
        return;

    // We shouldn't wake up the looper if the RunLoop hasn't been started yet
    // or after it has been shut down. Both of these can be caught simply by
    // checking if there is a Looper available to message in the first place.
    BHandler* receiver = m_handler->receiver();
    if (receiver && receiver->Looper())
        receiver->Looper()->PostMessage('loop', receiver);
}

RunLoop::TimerBase::TimerBase(WTF::Ref<RunLoop>&& runLoop, WTF::ASCIILiteral description)
    : m_runLoop(runLoop)
    , m_description(description)
{
}

RunLoop::TimerBase::~TimerBase()
{
    stop();
}

void RunLoop::TimerBase::start(Seconds nextFireInterval, bool repeat)
{
    bigtime_t interval = std::max<bigtime_t>(nextFireInterval.microsecondsAs<bigtime_t>(), 0);
    m_runLoop->m_handler->schedule(*this, interval, repeat);
}

bool RunLoop::TimerBase::isActive() const
{
    return m_isActive;
}

void RunLoop::TimerBase::stop()
{
    if (!m_isActive)
        return;
    assertIsCurrent(m_runLoop.get());
    m_runLoop->m_handler->unschedule(*this);
}

RunLoop::CycleResult RunLoop::cycle(RunLoopMode)
{
    RunLoop::currentSingleton().performWork();

    BHandler* receiver = RunLoop::currentSingleton().m_handler->receiver();
    BLooper* looper = receiver ? receiver->Looper() : nullptr;
    if (looper && looper->IsMessageWaiting())
        return CycleResult::Continue;
    else
        return CycleResult::Stop;
}

Seconds RunLoop::TimerBase::secondsUntilFire() const
{
    if (!m_isActive)
        return 0_s;
    return Seconds::fromMicroseconds(std::max<bigtime_t>(m_fireTime - system_time(), 0));
}
}
