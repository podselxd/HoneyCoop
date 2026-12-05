"""List the variables and functions each GML code entry references, from a GMS2 (bytecode 17) data.win.

Usage: python gmrefs.py <data.win> <code-entry-name-regex>
e.g.   python gmrefs.py data.win "obj_customer_(Create|CleanUp)"

VARI/FUNC entries store the address of their first occurrence; each occurrence's operand word holds
(in its low 27 bits) the distance to the next one. Walking those chains maps every occurrence address
to a name; a code entry references whatever occurrences fall inside its bytecode range.
"""
import re
import struct
import sys

path, pattern = sys.argv[1], re.compile(sys.argv[2])
data = open(path, "rb").read(0x21C1380)

chunks, off = {}, 8
while off + 8 <= len(data):
    name = data[off:off + 4].decode("latin1")
    size = struct.unpack_from("<I", data, off + 4)[0]
    chunks[name] = (off + 8, size)
    off += 8 + size
    if name == "STRG":
        break


def s_at(ptr):
    return data[ptr:data.index(b"\0", ptr)].decode("utf-8", "replace")


INST_TYPES = {-1: "self", -2: "other", -5: "global", -6: "builtin", -7: "local", -16: "static"}


def walk(first, count, label, out):
    addr = first
    for _ in range(count):
        out.append((addr, label))
        operand = struct.unpack_from("<I", data, addr + 4)[0]
        addr += operand & 0x07FFFFFF


refs = []
vo, vs = chunks["VARI"]
p = vo + 12
while p + 20 <= vo + vs:
    nptr, itype, vid, occ, first = struct.unpack_from("<IiiII", data, p)
    if occ > 0:
        walk(first, occ, ("var", s_at(nptr), INST_TYPES.get(itype, str(itype))), refs)
    p += 20

fo, fs = chunks["FUNC"]
nfunc = struct.unpack_from("<I", data, fo)[0]
for i in range(nfunc):
    nptr, occ, first = struct.unpack_from("<III", data, fo + 4 + 12 * i)
    if occ > 0:
        walk(first, occ, ("call", s_at(nptr), ""), refs)

refs.sort()
addrs = [a for a, _ in refs]

import bisect

co, _ = chunks["CODE"]
ncode = struct.unpack_from("<I", data, co)[0]
for i in range(ncode):
    e = struct.unpack_from("<I", data, co + 4 + 4 * i)[0]
    nptr, length = struct.unpack_from("<II", data, e)
    name = s_at(nptr)
    if not pattern.search(name):
        continue
    rel = struct.unpack_from("<i", data, e + 12)[0]
    start = e + 12 + rel
    lo, hi = bisect.bisect_left(addrs, start), bisect.bisect_left(addrs, start + length)
    print(f"== {name}  (bytecode {hex(start)}, {length} bytes)")
    for _, (kind, ref, scope) in refs[lo:hi]:
        print(f"   {kind:4} {ref}" + (f"  [{scope}]" if scope else ""))
