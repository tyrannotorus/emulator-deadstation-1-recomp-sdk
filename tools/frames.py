#!/usr/bin/env python3
"""Frame-exact shots from a save state: park the emulator (frame_hold, patch 0005), load SLOT, arm an input
route, then step to each shot's frame (counted from the load) and screenshot it there.

    sdk/tools/ns python3 sdk/tools/frames.py --load 1 --out DIR --route right:40,square:4 a:20 b:50 c:53

Route tokens as route.py's (<buttons>:<frames>, idle:<frames>); shots are NAME:FRAME.
"""
import argparse, json, os, sys, time
sys.path.insert(0, os.path.dirname(__file__))
from psxdbg import request
from route import pad_word

def call(**kw):
    r = json.loads(request(4370, kw, 60))
    if not r.get('ok', False):
        raise SystemExit(f"frames: {kw.get('cmd')}: {r}")
    return r

ap = argparse.ArgumentParser()
ap.add_argument('--load', type=int, required=True)
ap.add_argument('--out', required=True)
ap.add_argument('--route', default='')
ap.add_argument('shots', nargs='+')
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
deadline = time.time() + 60
while True:
    try:
        f0 = call(cmd='frame')['frame'] + 30
        break
    except Exception:
        if time.time() > deadline: raise
        time.sleep(0.5)
call(cmd='frame_hold', frame=f0)
while call(cmd='frame')['frame'] < f0:
    time.sleep(0.01)
call(cmd='savestate', op='load', slot=a.load)
call(cmd='input_route_clear')
segments = []
for tok in filter(None, a.route.split(',')):
    kind, _, n = tok.partition(':')
    segments.append((0xFFFF if kind == 'idle' else pad_word(kind.split('+')), int(n)))
for buttons, n in segments + [(0xFFFF, 1)]:
    call(cmd='input_route_append', buttons=buttons, frames=n)
call(cmd='input_route_start')
for shot in sorted(a.shots, key=lambda s: int(s.split(':')[1])):
    name, _, at = shot.partition(':')
    target = f0 + int(at)
    call(cmd='frame_hold', frame=target)
    while call(cmd='frame')['frame'] < target:
        time.sleep(0.01)
    path = os.path.join(os.path.abspath(a.out), name + '.png')
    request(4370, {'cmd': 'screenshot', 'path': path}, 30)
    print(f'{name}: frame {target - f0} after the load -> {path}')
call(cmd='frame_hold', frame=0)
