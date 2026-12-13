"""Draws into given render targets and the textures they read: python -I drawreads.py <dump.bin> <WxH|base-hex> ...
Lists every event whose first colour target matches (size or base), with the T#s found through its user data."""
import os
import sys
sys.path.insert(0, os.path.join(os.environ.get("PS5_MVFG", "."), "native", "tools"))  # ps5-mvfg's ps5 helpers
import collections
import dcb_sizes as D
from dcb_probe_decode import Walker, records, words
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "dcb_spanlib.py")).read())
r = load(sys.argv[1], minpx=16 * 16)
evs, snaps, udmem = r["evs"], r["snaps"], r["udmem"]
sizes, bases = set(), set()
for a in sys.argv[2:]:
    if "x" in a: sizes.add(tuple(map(int, a.split("x"))))
    else: bases.add(int(a, 16))
tex = collections.Counter()
for i, (ev, (cbs, u)) in enumerate(zip(evs, snaps)):
    if not cbs: continue
    cb = cbs[0]
    if (cb[1], cb[2]) not in sizes and cb[0] not in bases: continue
    ts = []
    for q in D.ud_ptrs(u):
        bb = udmem.get(q)
        if bb is None: continue
        for b, w, h, sw, wh, off in D.tsharps(bb):
            ts.append("%x %dx%d sw%d" % (b, w, h, sw)); tex[(b, w, h, sw)] += 1
    print("ev %d rt %x %dx%d | %d T#: %s" % (i, cb[0], cb[1], cb[2], len(ts), "  ".join(dict.fromkeys(ts))))
print("--- textures read by those draws:")
for (b, w, h, sw), n in tex.most_common(): print("  %x %dx%d sw%d x%d" % (b, w, h, sw, n))
