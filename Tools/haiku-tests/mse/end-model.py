#!/usr/bin/env python3
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
"""end-model.py [old] [-v]: does a page always hear that a MediaSource video has ended, once, and only then?

The states of MediaPlayerPrivateHaikuMSE::update() and of what HTMLMediaElement does with it, in all orders of the events, by breadth-first search. A model, not
the code: whoever changes the conditions in update() has to change them here, too, and what it finds has to be looked up in the code. old: the condition as it
was until 2026-12-30, which loses the end if HTMLMediaElement pauses the player first.

Checked in every state that can be reached, with loop off and on:
 1. The clock runs => something will call update(): the timer is set.
 2. If nothing more comes from outside, whatever is under way ends with the page having heard of the end, if it plays and there is no more data to come. With loop
    it is never at rest at the end.
 3. "ended" comes at most once until the page seeks or plays again, and only at the end of a stream that has ended.
Time: 0 the beginning, 1 the middle, 2 just before the end, 3 the end of the data."""
import sys
from collections import namedtuple, deque

OLD, VERBOSE = "old" in sys.argv, "-v" in sys.argv
# clock, timer, play, reported, needs, showing, seek (0 none, 1 waits, 2 enqueued), lowered (a stall), visible: the player's. eos: endOfStream() was called.
# elpaused, sent (m_sentEndEvent), heard ("ended" events since the last play or seek; 2: too many): the element's. tasks: on the main thread's queue.
State = namedtuple("State", "time clock timer play reported needs showing seek lowered visible eos elpaused sent heard wrong tasks")
START = State(0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, frozenset())

def explore(loop):
    def update(s):
        was = s.clock
        if s.visible and s.seek != 1 and not s.showing and (s.needs or s.clock):
            s = s._replace(showing=1, tasks=s.tasks | {"shown"})
        waiting = s.needs and s.visible
        if s.seek == 2 and not waiting:
            s = s._replace(seek=0, tasks=s.tasks | {"seeked"})
        can = s.play and not s.seek and not waiting
        run = can and s.time < 3 and not s.lowered
        s = s._replace(clock=int(bool(run)), timer=int(bool(run or (can and s.lowered))))
        if s.time < 3 or (not OLD and not s.eos):
            s = s._replace(reported=0)
        if s.time < 3:
            return s
        at_end = can if OLD else (s.play or was) and not s.seek
        if at_end and s.eos and not s.reported:
            s = s._replace(reported=1, tasks=s.tasks | {"timeChanged"})
        return s

    def look(s):  # HTMLMediaElement::updatePlayState()
        ended = s.time == 3 and s.eos and not loop and not s.seek
        should = not s.elpaused and not ended
        return update(s._replace(play=int(should))) if should != bool(s.play) else s

    def seek(s, to):
        return update(s._replace(time=to, seek=1, reported=0, sent=0, heard=0, tasks=(s.tasks - {"seeked"}) | {"enqueued"}))

    def position_changed(s):  # HTMLMediaElement::handlePlaybackPositionChanged()
        if s.time == 3 and s.eos:
            if loop:
                return seek(s, 0)
            if not s.sent:
                s = s._replace(sent=1, heard=min(s.heard + 1, 2))
            return look(s._replace(elpaused=1))
        return s._replace(sent=0)

    def inside(s):
        if s.clock and s.time < 3:
            yield "time goes on", s._replace(time=s.time + 1)
        if s.timer:
            yield "timer", update(s._replace(timer=0, lowered=0))
        for task in s.tasks:
            q = s._replace(tasks=s.tasks - {task})
            if task == "shown":
                yield task, update(q._replace(showing=0, needs=0))
            elif task == "timeChanged":
                yield task, q if q.seek else position_changed(q)
            elif task == "seeked":
                yield task, look(position_changed(q)) if not q.seek else q
            elif task == "readyState":
                yield task, look(q)
            elif task == "enqueued":
                yield task, update(q._replace(seek=2, needs=1)) if q.seek == 1 else q

    def outside(s):
        if s.elpaused:
            again = s.time == 3 and s.eos and not s.seek
            yield "play()", look((seek(s, 0) if again else s)._replace(elpaused=0, heard=0 if again else s.heard))
        else:
            yield "pause()", look(s._replace(elpaused=1))
        for to in (0, 2, 3):
            yield f"seek to {to}", look(seek(s, to))
        if s.clock and s.time < 3:
            yield "runs dry", update(s._replace(lowered=1, tasks=s.tasks | {"readyState"}))
        yield "the play state is looked at", look(s)
        yield "hidden" if s.visible else "visible", update(s._replace(visible=1 - s.visible, showing=0, tasks=s.tasks - {"shown"}))
        if s.eos:  # The MediaSource is open again, and there may be more data after this time.
            # monitorSourceBuffers() lowers readyState in the append itself, and so the play state is looked at. Another end is to come.
            yield "append after endOfStream()", look(update(s._replace(eos=0, heard=0)))
            if s.time == 3:
                yield "append after it, and the end is later now", look(update(s._replace(eos=0, time=2, heard=0)))
        else:
            yield "endOfStream()", update(s._replace(eos=1))

    before = {START: None}
    queue = deque([START])
    while queue:
        s = queue.popleft()
        for name, n in [*inside(s), *outside(s)]:
            if n.heard > s.heard and not (s.time == 3 and s.eos):
                n = n._replace(wrong=1)
            if n not in before:
                before[n] = (s, name)
                queue.append(n)

    def way(s):
        names = []
        while before[s]:
            s, name = before[s]
            names.append(name)
        return " > ".join(reversed(names))

    faults = {
        "the clock runs and nothing will call update()": [s for s in before if s.clock and not s.timer],
        "plays, at rest at the end, and has not heard of it": [s for s in before if not s.elpaused and s.eos and s.time == 3 and not s.seek and not list(inside(s))],
        "\"ended\" more than once": [s for s in before if s.heard > 1],
        "\"ended\" where it is not the end": [s for s in before if s.wrong],
    }
    print(f"loop {'on' if loop else 'off'}: {len(before)} states")
    for fault, states in faults.items():
        print(f"  {'FAIL' if states else 'ok'}: {fault}: {len(states)}")
        for s in sorted(states, key=lambda s: way(s).count(">"))[:3 if VERBOSE or states else 0]:
            print(f"      {way(s)}")
    return any(faults.values())

sys.exit(any([explore(False), explore(True)]))
