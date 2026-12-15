#!/usr/bin/env python3
"""Drive the game with a frame-exact input route and screenshot at marked points.

The route runs inside the emulator (debug server input_route_*), one segment per
run of guest vblanks, so host/TCP latency and headless speed don't affect timing.

    sdk/tools/ns python3 sdk/tools/route.py --out /tmp/shots start:6 idle:120 circle:6 idle:90 shot:select

Tokens:
    <buttons>:<frames>   hold buttons (joined with '+', e.g. down+circle:4) for N frames
    idle:<frames>        hold nothing for N frames
    shot:<name>          screenshot <out>/<name>.png once the route reaches this point
    save:<slot>          savestate to <slot> once the route reaches this point
Buttons: select l3 r3 start up right down left l2 r2 l1 r1 triangle circle cross square
"""
import argparse
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from psxdbg import request  # noqa: E402

BITS = {"select": 0, "l3": 1, "r3": 2, "start": 3, "up": 4, "right": 5, "down": 6, "left": 7,
        "l2": 8, "r2": 9, "l1": 10, "r1": 11, "triangle": 12, "circle": 13, "cross": 14, "square": 15}


def pad_word(names):
    word = 0xFFFF
    for name in names:
        if name not in BITS:
            raise SystemExit(f"route: unknown button {name!r}")
        word &= ~(1 << BITS[name])
    return word


def call(port, **payload):
    reply = json.loads(request(port, payload, timeout=30))
    if not reply.get("ok"):
        raise SystemExit(f"route: {payload['cmd']} failed: {reply}")
    return reply


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=4370)
    ap.add_argument("--out", default=".", help="directory for shot:<name> screenshots")
    ap.add_argument("--mark-idle", type=int, default=20, help="idle frames inserted at each shot/save mark")
    ap.add_argument("tokens", nargs="+")
    opts = ap.parse_args()

    segments, marks = [], []          # marks: (segment index reached, kind, arg)
    for tok in opts.tokens:
        kind, _, arg = tok.partition(":")
        if kind in ("shot", "save"):
            # Fire during a short idle of its own, so the snapshot never catches the
            # first frames of the next press (marks are polled, so they land a few
            # frames after their segment starts).
            marks.append((len(segments), kind, arg))
            segments.append((0xFFFF, opts.mark_idle))
        elif kind == "idle":
            segments.append((0xFFFF, int(arg)))
        else:
            segments.append((pad_word(kind.split("+")), int(arg)))
    if not segments:
        raise SystemExit("route: no input segments")
    segments.append((0xFFFF, 1))      # trailing release so the last shot has a step to reach

    os.makedirs(opts.out, exist_ok=True)
    call(opts.port, cmd="input_route_clear")
    for buttons, frames in segments:
        call(opts.port, cmd="input_route_append", buttons=buttons, frames=frames)
    start = call(opts.port, cmd="input_route_start")

    pending = list(marks)
    while True:
        status = call(opts.port, cmd="input_route_status")
        index = status["index"] if status["active"] else len(segments)
        while pending and index >= pending[0][0]:
            _, kind, arg = pending.pop(0)
            frame = call(opts.port, cmd="frame")["frame"]
            if kind == "save":
                call(opts.port, cmd="savestate", op="save", slot=int(arg))
                print(f"save slot {arg}: frame {frame}")
                continue
            path = os.path.join(os.path.abspath(opts.out), arg + ".png")
            reply = json.loads(request(opts.port, {"cmd": "screenshot", "path": path}, timeout=30))
            if reply.get("ok"):
                print(f"shot {arg}: frame {frame} -> {path}")
            else:                    # e.g. "display disabled" during loads; keep going
                print(f"shot {arg}: frame {frame} skipped ({reply.get('error')})")
        if not status["active"] and not pending:
            break
        time.sleep(0.01)
    print(f"route done: {len(segments)} segments from frame {start.get('start_frame')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
