"""Draws that read a video-like texture set: python -I vidtex.py <dump.bin>
Lists every event that reads 2+ single-channel (R8 / R8G8) textures, or a texture whose size is a typical video size,
with its T#s (base, size, format) and the event's render targets. A Bink picture is a Y plane + half-size chroma planes
read together by the draw that puts the screen on the TV."""
import os
import sys
sys.path.insert(0, os.path.join(os.environ.get("PS5_MVFG", "."), "native", "tools"))  # ps5-mvfg's ps5 helpers
import collections
import dcb_sizes as D
from dcb_probe_decode import Walker, records, words
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "dcb_spanlib.py")).read())
r = load(sys.argv[1], minpx=16 * 16)
evs, snaps, udmem = r["evs"], r["snaps"], r["udmem"]
VID = {(1280, 720), (640, 360), (1920, 1080), (960, 540), (1024, 576), (512, 288), (854, 480), (427, 240), (640, 480),
       (320, 240), (720, 400), (1280, 736), (640, 368), (1024, 512), (512, 256)}
seen = collections.Counter()
for i, (ev, (cbs, u)) in enumerate(zip(evs, snaps)):
    ts = []
    for q in D.ud_ptrs(u):
        bb = udmem.get(q)
        if bb is None:
            continue
        for b, w, h, sw, wh, off in D.tsharps(bb):
            ts.append((b, w, h, sw, wh))
    ts = sorted(set(ts))
    small = [t for t in ts if int(t[4].split(" fmt ")[1]) in (1, 3, 4, 5, 6, 7, 128, 129) and t[1] * t[2] >= 64 * 64]
    vid = [t for t in ts if (t[1], t[2]) in VID]
    if len(small) >= 2 or vid:
        key = tuple(ts)
        seen[key] += 1
        if seen[key] > 1:
            continue
        tg = ",".join("%x %dx%d" % (c[0], c[1], c[2]) for c in cbs[:2]) or "-"
        print("ev %d prog %s -> %s" % (i, ev[7], tg))
        for t in ts:
            print("     %x %dx%d sw %d %s%s" % (t[0], t[1], t[2], t[3], t[4], "  <- video size" if (t[1], t[2]) in VID else ""))
