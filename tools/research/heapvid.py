"""The descriptor heap in a dump: video-like textures. python -I heapvid.py <dump.bin>
Lists the kind-9 records (heap copies), then every heap T# of format R8 (1) / R8G8 (3, 7) whose size has a half-size
partner of the same format (a Y plane + chroma planes, Bink-style), and every T# of a common video size."""
import os
import sys, struct, collections
sys.path.insert(0, os.path.join(os.environ.get("PS5_MVFG", "."), "native", "tools"))  # ps5-mvfg's ps5 helpers
from dcb_probe_decode import records
recs = [(k, i, a, b) for k, i, a, b in records(open(sys.argv[1], "rb").read()) if k == 9]
for k, i, a, b in recs:
    print("heap record at %#x, %d bytes (%d entries)" % (a, len(b), len(b) // 32))
def desc(d):
    if (d[3] >> 28) not in (9, 10, 13): return None
    base = ((d[1] & 0xff) << 32 | d[0]) << 8
    w = ((d[1] >> 30) | ((d[2] & 0xfff) << 2)) + 1; h = ((d[2] >> 14) & 0x3fff) + 1
    return base, w, h, (d[3] >> 20) & 0x1f, (d[1] >> 20) & 0x1ff
VID = {(1280, 720), (640, 360), (1920, 1080), (960, 540), (1024, 576), (512, 288), (854, 480), (640, 480), (1280, 704),
       (1280, 736), (640, 368), (640, 352), (320, 180), (1024, 512), (512, 256), (800, 450), (400, 225)}
for k, i, a, b in recs:
    ents = []
    for j in range(len(b) // 32):
        t = desc(struct.unpack_from("<8I", b, 32 * j))
        if t: ents.append((j,) + t)
    by = collections.defaultdict(list)
    for e in ents: by[(e[2], e[3], e[5])].append(e)
    print("%d T#s in the heap" % len(ents))
    print("R8/R8G8 with a half-size partner:")
    for (w, h, f), es in sorted(by.items()):
        if f in (1, 3, 7) and w >= 128 and (w // 2, h // 2, f) in by or (f in (1, 3, 7) and (w * 2, h * 2, f) in by and w >= 64):
            for e in es[:6]:
                print("   [%6d] %#x %dx%d sw%d f%d" % (e[0], e[1], e[2], e[3], e[4], e[5]))
    print("video sizes:")
    for (w, h, f), es in sorted(by.items()):
        if (w, h) in VID:
            print("   %dx%d f%d: %d entries, e.g. %s" % (w, h, f, len(es), " ".join("[%d]%#x sw%d" % (e[0], e[1], e[4]) for e in es[:4])))
