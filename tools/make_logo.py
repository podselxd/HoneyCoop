"""Draws the HoneyCoop logo (original art): honey hexagon with drips and a cult eye. Writes logo.png + logo.ico."""
import math, sys
from PIL import Image, ImageDraw, ImageFilter
out = sys.argv[1]
S = 1024
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
cx, cy, R = S / 2, S / 2 - 30, 430
def hexpts(r, ox=0, oy=0):
    return [(cx + ox + r * math.cos(math.radians(60 * i - 90)), cy + oy + r * math.sin(math.radians(60 * i - 90))) for i in range(6)]
# shadow
sh = Image.new("RGBA", (S, S), (0, 0, 0, 0)); ImageDraw.Draw(sh).polygon(hexpts(R, 0, 24), fill=(0, 0, 0, 110))
img = Image.alpha_composite(img, sh.filter(ImageFilter.GaussianBlur(18))); d = ImageDraw.Draw(img)
d.polygon(hexpts(R), fill=(120, 62, 10))            # dark rim
d.polygon(hexpts(R - 34), fill=(245, 168, 30))      # honey
# vertical gradient sheen
g = Image.new("RGBA", (S, S), (0, 0, 0, 0)); gd = ImageDraw.Draw(g)
for y in range(S):
    t = y / S; gd.line([(0, y), (S, y)], fill=(255, 230, 140, int(120 * (1 - t) ** 2)))
m = Image.new("L", (S, S), 0); ImageDraw.Draw(m).polygon(hexpts(R - 34), fill=255)
img.paste(Image.alpha_composite(img, g), (0, 0), m); d = ImageDraw.Draw(img)
# drips from the bottom edge
for x, ln, w in [(cx - 150, 150, 62), (cx + 40, 185, 74), (cx + 190, 110, 54)]:
    top = cy + (R - 34) * 0.5 + (1 - abs(x - cx) / ((R - 34) * 0.87)) * (R - 34) * 0.5 - 40
    d.rounded_rectangle([x - w / 2, top, x + w / 2, top + ln], radius=w / 2, fill=(245, 168, 30))
    d.ellipse([x - w / 2 - 6, top + ln - w, x + w / 2 + 6, top + ln + 12], fill=(245, 168, 30))
    d.ellipse([x - w / 4, top + ln - w * 0.55, x - w / 10, top + ln - w * 0.2], fill=(255, 235, 170))
# cult eye
ew, eh = 300, 170
d.ellipse([cx - ew, cy - eh, cx + ew, cy + eh], fill=(70, 30, 70))
d.ellipse([cx - ew + 22, cy - eh + 22, cx + ew - 22, cy + eh - 22], fill=(255, 248, 225))
d.ellipse([cx - 110, cy - 110, cx + 110, cy + 110], fill=(150, 40, 120))
d.ellipse([cx - 55, cy - 55, cx + 55, cy + 55], fill=(30, 10, 30))
d.ellipse([cx - 95, cy - 90, cx - 45, cy - 40], fill=(255, 255, 255))
# rays
for a in range(0, 360, 30):
    if 60 < a < 120: continue
    r1, r2 = R - 70, R - 120
    x1, y1 = cx + r1 * math.cos(math.radians(a)), cy + r1 * math.sin(math.radians(a)) * 0.95
    x2, y2 = cx + r2 * math.cos(math.radians(a)), cy + r2 * math.sin(math.radians(a)) * 0.95
    d.line([(x1, y1), (x2, y2)], fill=(150, 80, 12), width=16)
img = img.resize((512, 512), Image.LANCZOS)
img.save(out + "/logo.png")
img.save(out + "/logo.ico", sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
print("ok")
