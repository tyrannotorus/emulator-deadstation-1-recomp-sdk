#!/usr/bin/env python3
"""Talk to a running PSXRecomp runtime's TCP debug server (127.0.0.1 only).

One JSON request per line, one JSON response per line (psxrecomp docs/TCP_COMMANDS.md).

    sdk/tools/dbg ping                        # (dbg: this, inside the PC build's sandbox)
    sdk/tools/dbg screenshot path=/tmp/shot.png
    sdk/tools/dbg read_ram addr=0x80010000 len=64
    sdk/tools/dbg --wait 30 ping              # retry until the server answers
    sdk/tools/dbg --port 4371 quit

Arguments after the command are key=value pairs; values that parse as JSON (numbers,
true/false, quoted strings) are sent as such, anything else as a string.
"""
import argparse
import json
import socket
import sys
import time


def parse_value(raw):
    try:
        return json.loads(raw)
    except ValueError:
        return raw


def request(port, payload, timeout):
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.sendall((json.dumps(payload) + "\n").encode())
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = sock.recv(1 << 20)
            if not chunk:
                break
            buf += chunk
    return buf.decode(errors="replace").strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=4370)
    ap.add_argument("--timeout", type=float, default=30.0, help="per-request socket timeout (s)")
    ap.add_argument("--wait", type=float, default=0.0, help="keep retrying the connection for this long (s)")
    ap.add_argument("cmd")
    ap.add_argument("args", nargs="*", help="key=value")
    opts = ap.parse_args()

    payload = {"cmd": opts.cmd}
    for kv in opts.args:
        key, sep, val = kv.partition("=")
        if not sep:
            ap.error(f"expected key=value, got {kv!r}")
        payload[key] = parse_value(val)

    deadline = time.monotonic() + opts.wait
    while True:
        try:
            print(request(opts.port, payload, opts.timeout))
            return 0
        except (ConnectionRefusedError, socket.timeout, OSError) as exc:
            if time.monotonic() >= deadline:
                print(f"psxdbg: {exc}", file=sys.stderr)
                return 1
            time.sleep(0.5)


if __name__ == "__main__":
    sys.exit(main())
