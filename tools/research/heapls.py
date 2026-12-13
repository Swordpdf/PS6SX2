"""T#s in a memsnap copy of the descriptor heap: python -I heapls.py <heap.bin> [WxH ...]
Prints a size/format summary, Y+chroma-like sets (R8 / R8G8 with a half-size partner), and the entries of the sizes given."""
import sys, struct, collections
raw = open(sys.argv[1], "rb").read(); body = raw[56:]
want = {tuple(map(int, a.split("x"))) for a in sys.argv[2:]}
def desc(d):
    if (d[3] >> 28) not in (9, 10, 13): return None
    base = ((d[1] & 0xff) << 32 | d[0]) << 8
    w = ((d[1] >> 30) | ((d[2] & 0xfff) << 2)) + 1; h = ((d[2] >> 14) & 0x3fff) + 1
    return base, w, h, (d[3] >> 20) & 0x1f, (d[1] >> 20) & 0x1ff
ents = []
for j in range(len(body) // 32):
    t = desc(struct.unpack_from("<8I", body, 32 * j))
    if t and t[0]: ents.append((j,) + t)
print(len(ents), "T#s")
by = collections.defaultdict(list)
for e in ents: by[(e[2], e[3], e[5])].append(e)
print("R8 (f1) / R8G8 (f3, f7?) with a half-size partner of the same format:")
for (w, h, f), es in sorted(by.items()):
    if f in (1, 3) and w >= 128 and h >= 64 and (w // 2, h // 2, f) in by:
        print("   %dx%d f%d: %d  | half %dx%d: %d" % (w, h, f, len(es), w // 2, h // 2, len(by[(w // 2, h // 2, f)])))
VID = [(1280, 720), (640, 360), (1920, 1080), (960, 540), (1024, 576), (512, 288), (854, 480), (640, 480), (1280, 704),
       (640, 352), (1024, 512), (800, 450), (1280, 768), (1024, 768), (768, 432), (896, 504), (1152, 648)]
print("16:9-ish sizes (w/h 1.7-1.8, w >= 256), non-mip formats:")
for (w, h, f), es in sorted(by.items(), key=lambda x: -x[0][0] * x[0][1]):
    if w >= 256 and 1.70 <= w / h <= 1.80:
        print("   %dx%d f%d: %d entries, e.g. %s" % (w, h, f, len(es), " ".join("[%d]%#x sw%d" % (e[0], e[1], e[4]) for e in es[:3])))
for wh in want:
    for (w, h, f), es in by.items():
        if (w, h) == wh:
            for e in es: print("   want [%d] %#x %dx%d sw%d f%d" % e)
