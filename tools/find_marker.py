"""Find cursor-like sprites and event-less, parent-less objects (usable as inert markers) in data.win."""
import re
import struct
import sys

data = open(sys.argv[1], "rb").read(0x21C1380)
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


def ptrs(chunk):
    o, _ = chunks[chunk]
    return [struct.unpack_from("<I", data, o + 4 + 4 * i)[0] for i in range(struct.unpack_from("<I", data, o)[0])]


sprites = [s_at(struct.unpack_from("<I", data, e)[0]) for e in ptrs("SPRT")]
print("cursor-like sprites:", [(i, n) for i, n in enumerate(sprites) if re.search("cursor|mouse|pointer", n, re.I)][:30])

code_names = set(s_at(struct.unpack_from("<I", data, e)[0]) for e in ptrs("CODE"))
with_code = set()
for c in code_names:
    m = re.match(r"gml_Object_(.+)_[A-Za-z]+_\d+$", c)
    if m:
        with_code.add(m.group(1))
cands = []
for i, e in enumerate(ptrs("OBJT")):
    name = s_at(struct.unpack_from("<I", data, e)[0])
    sprite, visible, solid, depth, persistent, parent = struct.unpack_from("<iiiiii", data, e + 4)
    if name not in with_code and parent < 0:
        cands.append((i, name, sprite))
print(len(cands), "event-less parent-less objects:", cands[:25])
