#!/usr/bin/env python3
"""Merge a runtime's overlay captures into the committed overlays/overlay_captures.json.

    sdk/tools/merge_captures.py CAPTURE.json overlays/overlay_captures.json

CAPTURE.json: what DEADSTATION_CAPTURE named (a module's handheld or PC run).

The runtime keeps the latest snapshot in CAPTURE.json and every snapshot it ever wrote in
CAPTURE.json.d/ (compile_overlays.py unions the two); both are merged here, so the committed file holds everything captured so far. Records are keyed by
(load address, bytes); a repeat merges its executed PCs and seeds.
"""
import json
import sys
from pathlib import Path

LIST_KEYS = ("dispatch_entry_pcs", "function_entry_pcs", "seeds")


def key(rec):
    return rec["load_addr"], rec["size"], rec["bytes_b64"]


def merge_into(dst, src):
    for k in LIST_KEYS:
        if k in src:
            dst[k] = sorted(set(dst.get(k, [])) | set(src[k]), key=lambda pc: int(pc, 16))
    segs = dst.get("dispatch_entry_segments")
    if segs is not None and "dispatch_entry_segments" in src:
        for seg, pcs in src["dispatch_entry_segments"].items():
            segs[seg] = sorted(set(segs.get(seg, [])) | set(pcs), key=lambda pc: int(pc, 16))
    a, b = dst.get("executed_pcs"), src.get("executed_pcs")
    if isinstance(a, str) and isinstance(b, str):
        pcs = set(json.loads(a.replace("'", '"'))) | set(json.loads(b.replace("'", '"')))
        dst["executed_pcs"] = str(sorted(pcs, key=lambda pc: int(pc, 16)))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src_path, dst_path = Path(sys.argv[1]), Path(sys.argv[2])
    dst = json.loads(dst_path.read_text()) if dst_path.exists() else []
    index = {key(r): r for r in dst}
    added = 0
    snapshots = [src_path] + sorted(Path(str(src_path) + ".d").glob("*.json"))
    records = [rec for snap in snapshots if snap.exists() for rec in json.loads(snap.read_text())]
    for rec in records:
        k = key(rec)
        if k in index:
            merge_into(index[k], rec)
        else:
            dst.append(rec)
            index[k] = rec
            added += 1
    dst.sort(key=lambda r: (int(r["load_addr"], 16), r["size"]))
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    dst_path.write_text(json.dumps(dst, indent=1) + "\n")
    print(f"{added} new, {len(dst)} total")


if __name__ == "__main__":
    main()
