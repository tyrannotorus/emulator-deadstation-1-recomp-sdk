#!/usr/bin/env python3
"""Disassemble R3000 code from a module's boot EXE or a RAM snapshot, from the module's folder.

    sdk/tools/mips.py 80038b4c 80038cc0                     # from game.toml's exe
    sdk/tools/mips.py 800d3000 800d3100 --ram ram.bin       # code in RAM (DEADSTATION_RAM_DUMP, or the debug server's)

Covers the integer ISA, COP0/COP2 moves and GTE commands (named by their function field). Names from the module's
symbols/*.tsv (address, name) label the functions.
"""
import argparse
import struct
import re
from pathlib import Path

R = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
     "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]
GTE = {0x01: "RTPS", 0x06: "NCLIP", 0x0C: "OP", 0x10: "DPCS", 0x11: "INTPL", 0x12: "MVMVA", 0x13: "NCDS",
       0x14: "CDP", 0x16: "NCDT", 0x1B: "NCCS", 0x1C: "CC", 0x1E: "NCS", 0x20: "NCT", 0x28: "SQR",
       0x29: "DCPL", 0x2A: "DPCT", 0x2D: "AVSZ3", 0x2E: "AVSZ4", 0x30: "RTPT", 0x3D: "GPF", 0x3E: "GPL",
       0x3F: "NCCT"}


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def dis(addr, w):
    op, rs, rt, rd = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    sh, fn, imm = (w >> 6) & 31, w & 63, w & 0xFFFF
    si = s16(imm)
    tgt = (addr & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
    br = (addr + 4 + (si << 2)) & 0xFFFFFFFF
    if w == 0:
        return "nop"
    if op == 0:
        names = {0: "sll", 2: "srl", 3: "sra"}
        if fn in names:
            return f"{names[fn]} {R[rd]}, {R[rt]}, {sh}"
        names = {4: "sllv", 6: "srlv", 7: "srav"}
        if fn in names:
            return f"{names[fn]} {R[rd]}, {R[rt]}, {R[rs]}"
        if fn == 8:
            return f"jr {R[rs]}"
        if fn == 9:
            return f"jalr {R[rd]}, {R[rs]}"
        if fn == 12:
            return "syscall"
        if fn == 13:
            return "break"
        names = {16: "mfhi", 18: "mflo"}
        if fn in names:
            return f"{names[fn]} {R[rd]}"
        names = {17: "mthi", 19: "mtlo"}
        if fn in names:
            return f"{names[fn]} {R[rs]}"
        names = {24: "mult", 25: "multu", 26: "div", 27: "divu"}
        if fn in names:
            return f"{names[fn]} {R[rs]}, {R[rt]}"
        names = {32: "add", 33: "addu", 34: "sub", 35: "subu", 36: "and", 37: "or", 38: "xor", 39: "nor",
                 42: "slt", 43: "sltu"}
        if fn in names:
            if fn == 37 and rt == 0:
                return f"move {R[rd]}, {R[rs]}"
            return f"{names[fn]} {R[rd]}, {R[rs]}, {R[rt]}"
        return f".word 0x{w:08X}"
    if op == 1:
        names = {0: "bltz", 1: "bgez", 16: "bltzal", 17: "bgezal"}
        return f"{names.get(rt, 'regimm?')} {R[rs]}, 0x{br:08X}"
    if op == 2:
        return f"j 0x{tgt:08X}"
    if op == 3:
        return f"jal 0x{tgt:08X}"
    names = {4: "beq", 5: "bne"}
    if op in names:
        return f"{names[op]} {R[rs]}, {R[rt]}, 0x{br:08X}"
    names = {6: "blez", 7: "bgtz"}
    if op in names:
        return f"{names[op]} {R[rs]}, 0x{br:08X}"
    names = {8: "addi", 9: "addiu", 10: "slti", 11: "sltiu"}
    if op in names:
        return f"{names[op]} {R[rt]}, {R[rs]}, {si}"
    names = {12: "andi", 13: "ori", 14: "xori"}
    if op in names:
        return f"{names[op]} {R[rt]}, {R[rs]}, 0x{imm:X}"
    if op == 15:
        return f"lui {R[rt]}, 0x{imm:X}"
    if op in (16, 18):
        cop = op - 16
        if rs == 0:
            return f"mfc{cop} {R[rt]}, ${rd}"
        if rs == 2:
            return f"cfc{cop} {R[rt]}, ${rd}"
        if rs == 4:
            return f"mtc{cop} {R[rt]}, ${rd}"
        if rs == 6:
            return f"ctc{cop} {R[rt]}, ${rd}"
        if rs & 16:
            if cop == 2:
                return f"{GTE.get(fn, 'cop2')} 0x{w & 0x1FFFFFF:07X}"
            return f"cop{cop} 0x{w & 0x1FFFFFF:07X}"
    names = {32: "lb", 33: "lh", 34: "lwl", 35: "lw", 36: "lbu", 37: "lhu", 38: "lwr",
             40: "sb", 41: "sh", 42: "swl", 43: "sw", 46: "swr"}
    if op in names:
        return f"{names[op]} {R[rt]}, {si}({R[rs]})"
    if op == 50:
        return f"lwc2 ${rt}, {si}({R[rs]})"
    if op == 58:
        return f"swc2 ${rt}, {si}({R[rs]})"
    return f".word 0x{w:08X}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("start")
    ap.add_argument("end")
    ap.add_argument("--ram", help="2 MB RAM snapshot to read instead of the EXE")
    ap.add_argument("--exe", help="the boot EXE (default: game.toml's exe)")
    a = ap.parse_args()
    start, end = int(a.start, 16), int(a.end, 16)
    if a.ram:
        mem, base = Path(a.ram).read_bytes(), 0x80000000
    else:
        exe = a.exe
        if exe is None:
            found = re.search(r'^exe\s*=\s*"([^"]+)"', Path("game.toml").read_text(), re.M)
            if not found:
                ap.error("no --exe, and no exe in ./game.toml")
            exe = found.group(1)
        data = open(exe, "rb").read()
        mem, base = data[0x800:], struct.unpack_from("<I", data, 0x18)[0]
    names = {}
    for index in sorted(Path("symbols").glob("*.tsv")):
        for line in index.read_text().splitlines():
            cols = line.split("\t")
            if len(cols) > 1 and not line.startswith("#"):
                try:
                    names.setdefault(int(cols[0], 16), cols[1])
                except ValueError:
                    pass
    for addr in range(start, end, 4):
        if addr in names:
            print(f"{names[addr]}:")
        w = struct.unpack_from("<I", mem, addr - base)[0]
        print(f"  {addr:08X}  {w:08X}  {dis(addr, w)}")


if __name__ == "__main__":
    main()
