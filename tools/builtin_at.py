"""Which GML built-in (F_ routine registered through Function_Add) is nearest below an address.
Usage: python builtin_at.py <game.exe> <hex address> [...]"""
import bisect
import re
import struct
import sys

exe = open(sys.argv[1], "rb").read()
pe = struct.unpack_from("<I", exe, 0x3C)[0]
nsec = struct.unpack_from("<H", exe, pe + 6)[0]
optsz = struct.unpack_from("<H", exe, pe + 20)[0]
base = struct.unpack_from("<I", exe, pe + 24 + 28)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + optsz + 40 * i
    vsz, va, rsz, raw = struct.unpack_from("<IIII", exe, o + 8)
    secs.append((va, rsz, raw))


def va2off(v):
    for va, rsz, raw in secs:
        if base + va <= v < base + va + rsz:
            return v - base - va + raw


def off2va(off):
    for va, rsz, raw in secs:
        if raw <= off < raw + rsz:
            return base + va + off - raw


FUNCTION_ADD = 0x56FF00
funcs = []
# push imm8 (6A xx); push imm8 argc (6A xx); push imm32 F (68 ...); push imm32 name (68 ...); call rel32 (E8 ...)
for m in re.finditer(rb"\x6A.\x6A.\x68(....)\x68(....)\xE8(....)", exe, re.S):
    call_va = off2va(m.start() + 14)
    if call_va is None:
        continue
    target = call_va + 5 + struct.unpack("<i", m.group(3))[0]
    if target != FUNCTION_ADD:
        continue
    f = struct.unpack("<I", m.group(1))[0]
    name_off = va2off(struct.unpack("<I", m.group(2))[0])
    if name_off is None:
        continue
    name = exe[name_off:exe.index(b"\0", name_off)].decode("latin1")
    funcs.append((f, name))
funcs.sort()
addrs = [f for f, _ in funcs]
print(f"{len(funcs)} registered built-ins found")
for a in sys.argv[2:]:
    v = int(a, 16)
    i = bisect.bisect_right(addrs, v) - 1
    for j in range(max(0, i - 2), min(len(funcs), i + 3)):
        mark = "  <== nearest below" if j == i else ""
        print(f"  {funcs[j][0]:#x} {funcs[j][1]}{mark}")
