"""Who reads the images a frame writes: python -I rtuse.py <dump.bin> [base-hex ...]
For each render target below 3840x2160 (or only the bases given): how many events read it as a T#, their event range,
and the render targets those reads draw into. A TV picture is written by a few draws and read by the scene's
geometry draws (into the 1344x756 G-buffer targets)."""
import os
import sys
sys.path.insert(0, os.path.join(os.environ.get("PS5_MVFG", "."), "native", "tools"))  # ps5-mvfg's ps5 helpers
import collections
import dcb_sizes as D
from dcb_probe_decode import Walker, records, words
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "dcb_spanlib.py")).read())

r = load(sys.argv[1], minpx=32 * 32)
evs, snaps, udmem = r["evs"], r["snaps"], r["udmem"]
want = {int(x, 16) for x in sys.argv[2:]}
written = {k[0]: k for s, e, k, v in r["items"] if v["w"] and k[1] * k[2] < 3840 * 2160}
if want:
    written = {b: k for b, k in written.items() if b in want}
reads = collections.defaultdict(list)
for i, (ev, (cbs, u)) in enumerate(zip(evs, snaps)):
    for q in D.ud_ptrs(u):
        bb = udmem.get(q)
        if bb is None:
            continue
        for b, w, h, sw, wh, off in D.tsharps(bb):
            if b in written:
                tgt = ",".join("%x %dx%d" % (cb[0], cb[1], cb[2]) for cb in cbs[:2]) or "-"
                reads[b].append((i, ev[7], tgt))
for b, k in sorted(written.items(), key=lambda x: x[1][1] * x[1][2]):
    rs = reads.get(b, [])
    tg = collections.Counter(t for i, p, t in rs)
    print("%x %dx%d: read by %d ev %s | into %s" % (b, k[1], k[2], len(rs),
          ("%d..%d" % (rs[0][0], rs[-1][0])) if rs else "", "; ".join("%s x%d" % (t, n) for t, n in tg.most_common(3))))
