#!/usr/bin/env python3
"""A recent frame's GP0 commands from the debug server (gpu_frame_dump), as JSON lines to stdout or a
summary of its semi-transparent primitives:  sdk/tools/ns python3 sdk/tools/gp0.py [--save FILE] [--semi]"""
import argparse, collections, json, sys
sys.path.insert(0, __import__('os').path.dirname(__file__))
from psxdbg import request

ap = argparse.ArgumentParser()
ap.add_argument('--save')
ap.add_argument('--semi', action='store_true')
a = ap.parse_args()
F = json.loads(request(4370, {'cmd': 'frame'}, 30))['frame']
g = None
for fr in range(F - 1, F - 12, -1):
    g = json.loads(request(4370, {'cmd': 'gpu_frame_dump', 'frame': fr, 'count': 20000}, 60))
    if g.get('count'):
        break
print('frame', g.get('frame'), 'entries', g.get('count'), file=sys.stderr)
if a.save:
    open(a.save, 'w').write(json.dumps(g))
if a.semi:
    c = collections.Counter()
    tp = 0
    for e in g['entries']:
        w = [int(x, 16) for x in e['w']]
        op = int(e['op'], 16)
        if op == 0xE1:
            tp = w[0]
        if 0x20 <= op < 0x80 and op & 2:
            c[(e['op'], hex(w[0] & 0xFFFFFF), 'mode %d' % ((tp >> 5) & 3))] += 1
    for k, v in c.most_common():
        print(k, v)
