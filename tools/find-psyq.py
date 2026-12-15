#!/usr/bin/env python3
"""Find the PsyQ library functions the SDK replaces (brick/psx_sdk.h) in a PlayStation EXE, by masked byte signatures.

    sdk/tools/find-psyq.py disc/SLUS_123.45                   # a PsxSdkAddresses for the plugin, and what wasn't found
    sdk/tools/find-psyq.py disc/SLUS_123.45 --entries         # game.toml's mod_function_entry_funcs for those functions
    sdk/tools/find-psyq.py disc/SLUS_123.45 --expect FILE     # check against known addresses (FILE: name = 0x... lines)
    sdk/tools/find-psyq.py learn disc/SLUS_123.45 FILE        # add signatures from a game whose addresses are known

A signature is the words from a function's entry, as many as make it unique in the game it was learned from (into the next
functions of its library object when it's short), each masked where linking changes it: a jal's or j's target, a lui's
immediate, the low half of an address built on one (or on $gp), and a branch's offset (which moves with any change
between it and its target). A data address the SDK needs (VSync's counter, a
table, StSetRing's variables) is learned the same way from the code around one place that builds it, and read from the
lui and its low half there. Each signature belongs to a library version (tools/psyq/signatures.json); one that matches
twice is reported, never guessed. A function a game's libraries don't match
(another version, a library patched) is listed by hand, as before this tool: say so in the plugin. A library found in part
(LIBPAD, LIBDS, LIBCD) is said so: the game's own functions left would share a state with native ones; one found less
than half is taken as not linked, its matches look-alikes (a small function's words can be another's). A function may
have a signature from each game it was learned from.
"""
import json
import re
import struct
import sys
from pathlib import Path

SIGNATURES = Path(__file__).resolve().parent / "psyq" / "signatures.json"
WINDOW = 16                 # words, at least; grown by 8 to MOST until unique
MOST = 128
BEFORE = 6                  # words before a data address's lui in its signature

# brick/psx_sdk.h's fields, in its order: (field, kind) where kind is "code" (a function the SDK replaces: a hooked entry),
# "call" (one the SDK calls) or "data"
FIELDS = [
    ("drawOTag", "code"), ("loadImage", "code"), ("moveImage", "code"), ("gpuSize", "data"),
    ("vsyncWait", "code"), ("vsyncCounter", "data"), ("vsync", "code"), ("vsyncInterrupt", "code"),
    ("pad.initDirect", "code"), ("pad.startCom", "code"), ("pad.startComMain", "code"), ("pad.stopCom", "code"),
    ("pad.stopComMain", "code"), ("pad.getState", "code"), ("pad.infoMode", "code"), ("pad.infoAct", "code"),
    ("pad.infoComb", "code"), ("pad.setActAlign", "code"), ("pad.setMainMode", "code"), ("pad.setAct", "code"),
    ("pad.chkVsync", "code"),
    ("ds.init", "code"), ("ds.reset", "code"), ("ds.close", "code"), ("ds.command", "code"), ("ds.packet", "code"),
    ("ds.sync", "code"), ("ds.dataSync", "code"), ("ds.ready", "code"), ("ds.flush", "code"), ("ds.systemStatus", "code"),
    ("ds.queueLen", "code"), ("ds.status", "code"), ("ds.shellOpen", "code"), ("ds.mix", "code"), ("ds.getSector", "code"),
    ("ds.getSector2", "code"), ("ds.controlF", "code"), ("ds.control", "code"), ("ds.controlB", "code"),
    ("ds.getToc", "code"), ("ds.read2", "code"), ("ds.searchFile", "code"), ("ds.startReadySystem", "code"),
    ("ds.endReadySystem", "code"), ("ds.readySystemMode", "code"), ("ds.syncCallback", "code"),
    ("ds.readyCallback", "code"), ("ds.dataCallback", "code"),
    ("cd.init", "code"), ("cd.reset", "code"), ("cd.flush", "code"), ("cd.sync", "code"), ("cd.lastCom", "code"),
    ("cd.diskReady", "code"), ("cd.readyCallback", "code"), ("cd.control", "code"), ("cd.controlF", "code"),
    ("cd.controlB", "code"), ("cd.mix", "code"), ("cd.getSector", "code"), ("cd.searchFile", "code"), ("cd.read", "code"),
    ("cd.readSync", "code"), ("cd.read2", "code"), ("cd.initVol", "call"),
    ("stream.ring", "data"), ("stream.ringSize", "data"), ("stream.getNext", "code"), ("stream.readSlot", "data"),
    ("gte.mulMatrix0", "code"), ("gte.squareRoot0", "code"), ("gte.squareRootTable", "data"),
    ("gte.vectorNormal", "code"), ("gte.vectorNormalS", "code"), ("gte.inverseRootTable", "data"),
]
KIND = dict(FIELDS)
# what psx_sdk_install replaces a function with only given this data
NEEDS = {"vsyncWait": ("vsyncCounter",), "vsync": ("vsyncCounter",), "gte.squareRoot0": ("gte.squareRootTable",),
         "gte.vectorNormal": ("gte.inverseRootTable",), "gte.vectorNormalS": ("gte.inverseRootTable",),
         "stream.getNext": ("stream.ring", "stream.ringSize", "stream.readSlot")}
# the libraries whose functions share a state (the pads', the drive's): found in part, the rest are the game's
LIBRARIES = (("pad.", "LIBPAD"), ("ds.", "LIBDS"), ("cd.", "LIBCD"))


class Exe:
    def __init__(self, path):
        data = Path(path).read_bytes()
        if data[:8] != b"PS-X EXE":
            raise SystemExit(f"find-psyq: {path} is not a PS-X EXE")
        self.base, size = struct.unpack_from("<II", data, 0x18)
        self.text = data[0x800:0x800 + size]
        self.words = struct.unpack_from(f"<{len(self.text) // 4}I", self.text)
        found = re.search(rb"\$Id: sys\.c,v ([0-9.]+) ", data)
        self.version = f"sys.c {found.group(1).decode()}" if found else "unknown"

    def index(self, addr):
        i = (addr - self.base) // 4
        if addr % 4 or not 0 <= i < len(self.words):
            raise SystemExit(f"find-psyq: 0x{addr:08X} is not in the EXE's text")
        return i


def masks(words):
    """each word's mask: 0 bits where linking changes it"""
    out, upper = [], set()          # registers holding a lui's upper half
    for w in words:
        op, rs, rt, rd = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        m = 0xFFFFFFFF
        if op in (2, 3):
            m = 0xFC000000
        elif op in (1, 4, 5, 6, 7, 20, 21, 22, 23):
            m = 0xFFFF0000
        elif op == 15:
            m = 0xFFFF0000
        elif op >= 8 and (rs == 28 or rs in upper):
            m = 0xFFFF0000
        # what it writes stops holding an upper half (a lui starts one; an index added to one keeps it)
        written = rt if 8 <= op < 32 or 32 <= op < 40 else rd if op == 0 else None
        if op == 15:
            upper.add(rt)
        elif op == 0 and w & 63 in (0x20, 0x21) and (rs in upper or rt in upper):
            upper.add(rd)
        elif written is not None and written in upper and not (op in (9, 13) and rs == written):
            upper.discard(written)
        out.append(m)
    return out


def references(words, target):
    """each (lui, low) pair of word indices that builds target"""
    out = []
    for i, w in enumerate(words):
        if w >> 26 != 15:
            continue
        reg, hi = (w >> 16) & 31, (w & 0xFFFF) << 16
        for j in range(i + 1, min(len(words), i + 12)):
            v = words[j]
            op, rs, rt = v >> 26, (v >> 21) & 31, (v >> 16) & 31
            if op >= 8 and op != 15 and rs == reg:
                lo = v & 0xFFFF
                lo = lo - 0x10000 if lo & 0x8000 and op != 13 else lo
                if (hi + lo) & 0xFFFFFFFF == target:
                    out.append((i, j))
                    break
            if (op == 15 or 8 <= op < 32 or 32 <= op < 40) and rt == reg and not (op >= 8 and rs == reg):
                break
    return out


def pattern(words, start, count):
    chunk = list(words[start:start + count])
    return [(w & m, m) for w, m in zip(chunk, masks(chunk))]


def matches(exe, pat):
    w0, m0 = pat[0]
    return [i for i in range(len(exe.words) - len(pat) + 1)
            if exe.words[i] & m0 == w0 and all(exe.words[i + k] & m == w for k, (w, m) in enumerate(pat))]


def unique(exe, start):
    """the shortest pattern from start that matches only there, or None"""
    count = WINDOW
    while count <= MOST and start + count <= len(exe.words):
        pat = pattern(exe.words, start, count)
        if matches(exe, pat) == [start]:
            return pat
        count += 8
    return None


def address_at(words, lui, low):
    hi = (words[lui] & 0xFFFF) << 16
    v = words[low]
    lo = v & 0xFFFF
    lo = lo - 0x10000 if lo & 0x8000 and v >> 26 != 13 else lo
    return (hi + lo) & 0xFFFFFFFF


def read_known(path):
    known = {}
    for line in Path(path).read_text().splitlines():
        line = line.split("#")[0].strip()
        if line:
            name, _, value = line.partition("=")
            known[name.strip()] = int(value.strip(), 16)
    for name in known:
        if name not in KIND:
            raise SystemExit(f"find-psyq: {name} is not a field of PsxSdkAddresses")
    return known


def learn(exe_path, known_path):
    exe, known = Exe(exe_path), read_known(known_path)
    version = exe.version
    sigs = json.loads(SIGNATURES.read_text()) if SIGNATURES.exists() else []
    learned = []
    for name, addr in known.items():
        if any(place(exe, s)[0] == addr for s in sigs if s["name"] == name):
            continue        # found already (by another game's signature, of the same code)
        if KIND[name] != "data":
            pat, extra = unique(exe, exe.index(addr)), {}
        else:
            pat = None
            for lui, low in references(exe.words, addr):
                start = max(0, lui - BEFORE)
                pat = unique(exe, start)
                if pat and low - start < len(pat):
                    extra = {"lui": lui - start, "low": low - start}
                    for k in (lui - start, low - start):
                        pat[k] = (pat[k][0] & 0xFFFF0000, 0xFFFF0000)
                    break
                pat = None
        if pat is None:
            print(f"find-psyq: {name} (0x{addr:08X}): no unique signature, left out", file=sys.stderr)
            continue
        sigs.append({"version": version, "name": name, **extra, "words": [f"{w:08X}/{m:08X}" for w, m in pat]})
        learned.append(name)
    order = [f for f, _ in FIELDS]
    SIGNATURES.parent.mkdir(exist_ok=True)
    SIGNATURES.write_text(json.dumps(sorted(sigs, key=lambda s: (s["version"], order.index(s["name"]))), indent=1) + "\n")
    print(f"find-psyq: {len(learned)} signatures learned for version {version}" + (f" ({', '.join(learned)})" if learned else ""))


def place(exe, sig):
    """what a signature finds in the EXE: (its address, or None, and how many places match)"""
    pat = [tuple(int(x, 16) for x in p.split("/")) for p in sig["words"]]
    hits = matches(exe, pat)
    if len(hits) != 1:
        return None, len(hits)
    i = hits[0]
    return (address_at(exe.words, i + sig["lui"], i + sig["low"]) if "lui" in sig else exe.base + 4 * i), 1


def find(exe_path):
    exe = Exe(exe_path)
    found, notes, ambiguous = {}, [], {}
    for sig in json.loads(SIGNATURES.read_text()):
        addr, count = place(exe, sig)
        if count > 1:
            ambiguous.setdefault(sig["name"], f"{sig['name']} ({sig['version']}): {count} matches, none taken")
        if addr is None:
            continue
        prior = found.get(sig["name"])
        if prior and prior[0] != addr:
            notes.append(f"{sig['name']}: versions {prior[1]} and {sig['version']} disagree (0x{prior[0]:08X}, 0x{addr:08X})")
        found.setdefault(sig["name"], (addr, sig["version"]))
    notes += [note for name, note in ambiguous.items() if name not in found]
    for group, library in LIBRARIES:
        code = [n for n, kind in FIELDS if n.startswith(group) and kind == "code"]
        have = [n for n in code if n in found]
        if have and 2 * len(have) < len(code):
            notes.append(f"{library}: {', '.join(have)} alone of its {len(code)} found: look-alikes, {library} not linked")
            for n in have:
                del found[n]
    return found, notes


def wrapped(text, indent="\t\t// "):
    lines, line = [], ""
    for word in text.split(" "):
        if line and len(line) + 1 + len(word) > 110:
            lines.append(indent + line)
            line = word
        else:
            line = f"{line} {word}" if line else word
    return "\n".join(lines + [indent + line])


def main():
    args = sys.argv[1:]
    if len(args) == 3 and args[0] == "learn":
        return learn(args[1], args[2])
    if not (len(args) == 1 or (len(args) == 2 and args[1] == "--entries") or (len(args) == 3 and args[1] == "--expect")):
        raise SystemExit(__doc__)
    found, notes = find(args[0])
    if len(args) != 3:
        for name, data in NEEDS.items():
            lacking = [d for d in data if d not in found]
            if name in found and lacking:
                notes.append(f"{name} found, its {', '.join(lacking)} not: left out")
                del found[name]
    if len(args) == 2:
        entries = [f'"0x{found[n][0]:08X}"' for n, kind in FIELDS if kind == "code" and n in found]
        print(wrapped(f"mod_function_entry_funcs = [{', '.join(entries)}]", indent="").replace("\n", "\n    "))
        return 0
    for note in notes:
        print(wrapped(f"find-psyq: {note}"))
    if len(args) == 3:
        known, bad = read_known(args[2]), 0
        for name, addr in known.items():
            got = found.get(name)
            if not got or got[0] != addr:
                bad += 1
                print(f"{name}: expected 0x{addr:08X}, found {'nothing' if not got else f'0x{got[0]:08X}'}")
        extra = [n for n in found if n not in known]
        print(f"find-psyq: {len(known) - bad} of {len(known)} known addresses found" + (f"; also found {', '.join(extra)}" if extra else ""))
        return 1 if bad else 0
    versions = sorted({v for _, v in found.values()})
    print(f"\t\t// the PlayStation SDK as host code: libraries of LIBGPU {', '.join(versions) or '(none matched)'} (sdk/tools/find-psyq.py)")
    print("\t\tPsxSdkAddresses sdk;")
    for name, _ in FIELDS:
        if name in found:
            print(f"\t\tsdk.{name} = 0x{found[name][0]:08X};")
    for group, library in LIBRARIES:
        names = [n for n, kind in FIELDS if n.startswith(group) and kind == "code"]
        have = [n for n in names if n in found]
        if have and len(have) < len(names):
            print(wrapped(f"{library} in part: {', '.join(n for n in names if n not in found)} not found. Each found is native, the"
                          f" rest the game's, sharing the drive's or the pads' state: find the rest by hand, or leave {library} as"
                          f" the game's (its lines out)."))
    missing = [n for n, _ in FIELDS if n not in found]
    if missing:
        print(wrapped(f"not found (another library version, or not linked): {', '.join(missing)}"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
