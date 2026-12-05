"""Dump global variable, object and script names from a GMS2 (bytecode 17) data.win."""
import struct, sys, os

src, outdir = sys.argv[1], sys.argv[2]
os.makedirs(outdir, exist_ok=True)
data = open(src, "rb").read(0x21C1380)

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


def ptr_list(chunk):
    o, _ = chunks[chunk]
    n = struct.unpack_from("<I", data, o)[0]
    return [struct.unpack_from("<I", data, o + 4 + 4 * i)[0] for i in range(n)]


vo, vs = chunks["VARI"]
globs = []
p = vo + 12
while p + 20 <= vo + vs:
    nptr, itype = struct.unpack_from("<Ii", data, p)
    if itype == -5:
        globs.append(s_at(nptr))
    p += 20

objects = [s_at(struct.unpack_from("<I", data, e)[0]) for e in ptr_list("OBJT")]
scripts = [s_at(struct.unpack_from("<I", data, e)[0]) for e in ptr_list("SCPT")]

for fname, items in (("globals.txt", sorted(set(globs))), ("objects.txt", objects), ("scripts.txt", scripts)):
    with open(os.path.join(outdir, fname), "w", encoding="utf-8") as f:
        f.write("\n".join(items) + "\n")
    print(fname, len(items))
