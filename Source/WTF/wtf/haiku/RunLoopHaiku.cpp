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
#include <map>
#include <stdio.h>
#include <wtf/Lock.h>

/*
The main idea behind this implementation of RunLoop for Haiku is to use a
BHandler to receive messages. WebKit uses one RunLoop per thread, including
the main thread, which already has a BApplication on it. So,

* If we're on the main thread, we attach the BHandler to the existing
  BApplication, or
* If we're on a new thread, we create a new BLooper ourselves and attach the
  BHandler to it.

Either way, the RunLoop should then be ready to handle messages sent to it.

Timers: each RunLoop's LoopHandler keeps its active timers in a map ordered by
deadline. A timer thread, spawned on first use, sleeps on a semaphore until the
earliest deadline, then posts a single 'tmrf' to the handler (a local port
write; nothing goes through the registrar). The 'tmrf' carries no timer pointer:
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

class LoopHandler: public BHandler
{
    public:
        LoopHandler()
            : BHandler("RunLoop")
        {
        }

        ~LoopHandler()
        {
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

        void MessageReceived(BMessage* message) override
        {
            if (message->what == 'loop') {
                RunLoop::currentSingleton().performWork();
            } else if (message->what == 'tmrf') {
                fireDueTimers();
            } else {
                message->PrintToStream();
                BHandler::MessageReceived(message);
            }
        }

        // Called on the RunLoop thread once the handler is attached to its looper.
        void setTimerTarget()
        {
            Locker locker { m_timerLock };
            m_timerTarget = BMessenger(this);
            wakeTimerThreadIfNeeded();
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
                // Without a target yet (RunLoop::run() not reached) wait for setTimerTarget().
                if (!m_firePosted && !m_timers.empty() && m_timerTarget.IsValid())
                    deadline = m_timers.begin()->first.first;

                if (deadline <= system_time()) {
                    m_firePosted = true;
                    m_waitingUntil = 0; // fireDueTimers() takes over the waking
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

        Lock m_timerLock;
        std::map<TimerKey, RunLoop::TimerBase*> m_timers WTF_GUARDED_BY_LOCK(m_timerLock);
        uint64_t m_nextSequence WTF_GUARDED_BY_LOCK(m_timerLock) { 0 };
        BMessenger m_timerTarget WTF_GUARDED_BY_LOCK(m_timerLock);
        bigtime_t m_waitingUntil WTF_GUARDED_BY_LOCK(m_timerLock) { B_INFINITE_TIMEOUT };
        bool m_firePosted WTF_GUARDED_BY_LOCK(m_timerLock) { false };
        bool m_quitting WTF_GUARDED_BY_LOCK(m_timerLock) { false };
        sem_id m_timerSem { -1 };
        thread_id m_timerThread { -1 };
};


RunLoop::RunLoop()
    : m_looper(nullptr)
    , m_handler(new LoopHandler)
{
}

RunLoop::~RunLoop()
{
    stop();
    delete m_handler;
}

void RunLoop::run()
{
    // Find the looper that we should attach our handler to.
    BLooper* looper;
    BLooper* currentLooper = BLooper::LooperForThread(find_thread(NULL));
    if (currentLooper) {
        // This thread already has a looper (likely the BApplication looper).
        // Attach our handler to it.
        looper = currentLooper;
    } else {
        thread_info main_thread;
        int32 cookie = 0;
        get_next_thread_info(0, &cookie, &main_thread);
		if (find_thread(NULL) == main_thread.thread) {
		    if (be_app) {
		        // BApplication has not been started yet and we are on the main
		        // thread. This BApplication will almost certainly become this
		        // thread's BLooper in the future.
		        looper = be_app;
		    } else {
		        // No BApplication on the main thread (e.g. NetworkProcess, which
		        // doesn't run one) — create our own BLooper, same as we would on
		        // a secondary thread.
		        currentSingleton().m_looper = looper = new BLooper();
		    }
		} else {
		    // No existing BLooper or BApplication is on this thread. Let's
		    // create one and manage its lifecycle.
		    currentSingleton().m_looper = looper = new BLooper();
		}
    }

    looper->LockLooper();
    looper->AddHandler(currentSingleton().m_handler);
    looper->UnlockLooper();
    static_cast<LoopHandler*>(currentSingleton().m_handler)->setTimerTarget();

    // There might already be messages available to process, so lets address
    // those if there are any.
    currentSingleton().wakeUp();

    if (currentSingleton().m_looper) {
        // We need to run the looper we created.
        currentSingleton().m_looper->Loop();
    }
}

void RunLoop::stop()
{
    if (!m_handler->LockLooper())
        return;

    BLooper* looper = m_handler->Looper();
    looper->RemoveHandler(m_handler);
    looper->Unlock();

    if (m_looper) {
        // We created the looper that we attached to. We have to stop that as
        // well.
        thread_id thread = m_looper->Thread();
        status_t ret;

        m_looper->PostMessage(B_QUIT_REQUESTED);
        m_looper = nullptr;

        wait_for_thread(thread, &ret);
    }
}

void RunLoop::wakeUp()
{
    // We shouldn't wake up the looper if the RunLoop hasn't been started yet
    // or after it has been shut down. Both of these can be caught simply by
    // checking if there is a Looper available to message in the first place.
    if (m_handler->Looper())
        m_handler->Looper()->PostMessage('loop', m_handler);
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
    static_cast<LoopHandler*>(m_runLoop->m_handler)->schedule(*this, interval, repeat);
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
    static_cast<LoopHandler*>(m_runLoop->m_handler)->unschedule(*this);
}

RunLoop::CycleResult RunLoop::cycle(RunLoopMode)
{
    RunLoop::currentSingleton().performWork();

    if (RunLoop::currentSingleton().m_handler->Looper()->IsMessageWaiting())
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
