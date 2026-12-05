"""Extract the first frame of named sprites from a GMS2 data.win as PNG files.
Usage: python sprite_png.py <data.win> <outdir> <sprite_name> [...]"""
import io
import os
import struct
import sys

from PIL import Image

path, outdir, names = sys.argv[1], sys.argv[2], sys.argv[3:]
os.makedirs(outdir, exist_ok=True)
data = open(path, "rb").read()
chunks, off = {}, 8
while off + 8 <= len(data):
    n = data[off:off + 4].decode("latin1")
    s = struct.unpack_from("<I", data, off + 4)[0]
    chunks[n] = (off + 8, s)
    off += 8 + s


def s_at(p):
    return data[p:data.index(b"\0", p)].decode("utf-8", "replace")


def ptrs(chunk):
    o, _ = chunks[chunk]
    return [struct.unpack_from("<I", data, o + 4 + 4 * i)[0] for i in range(struct.unpack_from("<I", data, o)[0])]


tpag_lo, tpag_size = chunks["TPAG"]
tpag_hi = tpag_lo + tpag_size

pages = []
for e in ptrs("TXTR"):
    png = None
    for k in range(6):
        p = struct.unpack_from("<I", data, e + 4 * k)[0]
        if 0 < p < len(data) - 8 and data[p:p + 8] == b"\x89PNG\r\n\x1a\n":
            png = p
            break
    pages.append(png)

cache = {}
for e in ptrs("SPRT"):
    name = s_at(struct.unpack_from("<I", data, e)[0])
    if name not in names:
        continue
    # Texture list: a small count followed by that many pointers into TPAG.
    item = None
    for k in range(4, 40):
        cnt = struct.unpack_from("<I", data, e + 4 * k)[0]
        if 1 <= cnt <= 256:
            ps = [struct.unpack_from("<I", data, e + 4 * (k + 1 + j))[0] for j in range(cnt)]
            if all(tpag_lo <= p < tpag_hi for p in ps):
                item = ps[0]
                break
    if item is None:
        print(name, "texture list not found")
        continue
    sx, sy, sw, sh, tx, ty, tw, th, bw, bh, page = struct.unpack_from("<10HH", data, item)
    if page >= len(pages) or pages[page] is None:
        print(name, "page", page, "has no PNG")
        continue
    if page not in cache:
        cache[page] = Image.open(io.BytesIO(data[pages[page]:])).convert("RGBA")
    img = cache[page].crop((sx, sy, sx + sw, sy + sh))
    out = os.path.join(outdir, name + ".png")
    img.resize((img.width * 4, img.height * 4), Image.NEAREST).save(out)
    px = [p for p in img.getdata() if p[3] > 200]
    avg = tuple(sum(c[i] for c in px) // max(1, len(px)) for i in range(3))
    print(f"{name}: {sw}x{sh} page {page}, avg opaque colour {avg} -> {out}")
