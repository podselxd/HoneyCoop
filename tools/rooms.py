"""List rooms of a GMS2 (bytecode 17) data.win, or the object instances placed in rooms matching a regex.
Usage: python rooms.py <data.win> [room-name-regex]"""
import re
import struct
import sys

data = open(sys.argv[1], "rb").read(0x21C1380)
pat = re.compile(sys.argv[2]) if len(sys.argv) > 2 else None
chunks, off = {}, 8
while off + 8 <= len(data):
    n = data[off:off + 4].decode("latin1")
    s = struct.unpack_from("<I", data, off + 4)[0]
    chunks[n] = (off + 8, s)
    off += 8 + s
    if n == "STRG":
        break


def s_at(p):
    return data[p:data.index(b"\0", p)].decode("utf-8", "replace")


def plist(o):
    return [struct.unpack_from("<I", data, o + 4 + 4 * i)[0] for i in range(struct.unpack_from("<I", data, o)[0])]


objs = [s_at(struct.unpack_from("<I", data, e)[0]) for e in plist(chunks["OBJT"][0])]
for i, e in enumerate(plist(chunks["ROOM"][0])):
    name = s_at(struct.unpack_from("<I", data, e)[0])
    if pat is None:
        print(i, name)
        continue
    if not pat.search(name):
        continue
    # name, caption, w, h, speed, persistent, colour, drawColour, creationCode, flags, bgs, views, objects, tiles
    go_ptr = struct.unpack_from("<I", data, e + 48)[0]
    counts = {}
    for g in plist(go_ptr):
        x, y, obj = struct.unpack_from("<iii", data, g)
        nm = objs[obj] if 0 <= obj < len(objs) else str(obj)
        counts[nm] = counts.get(nm, 0) + 1
    print(f"== room {i} {name}: {sum(counts.values())} instances")
    for nm in sorted(counts):
        print("  ", nm, counts[nm] if counts[nm] > 1 else "")
