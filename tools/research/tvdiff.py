"""Which images a frame uses only in one state: python -I tvdiff.py <tv-on.bin> [<tv-off.bin>]
With one dump: every render target (an image the frame writes) smaller than the screen, with its size, format, how many
draws write / read it and the first/last event - the TV picture is one written by a few draws and read later by the
scene. With two dumps: the same list, marked NEW for a (size, format, base) the second dump does not have, and the
images (targets or read T#s) present only in the first dump."""
import os
import sys
sys.path.insert(0, os.path.join(os.environ.get("PS5_MVFG", "."), "native", "tools"))  # ps5-mvfg's ps5 helpers
import collections
import dcb_sizes as D
from dcb_probe_decode import Walker, records, words
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "dcb_spanlib.py")).read())

A = load(sys.argv[1], minpx=32 * 32)
B = load(sys.argv[2], minpx=32 * 32) if len(sys.argv) > 2 else None
bkeys = {k for s, e, k, v in B["items"]} if B else set()
bshape = collections.Counter((k[1], k[2], v["what"]) for s, e, k, v in B["items"]) if B else collections.Counter()
print("%s: %d events, %d images" % (sys.argv[1].rsplit("/", 1)[-1], len(A["evs"]), len(A["items"])))
print("\nrender targets below 3840x2160 (written by the frame):")
rows = []
for s, e, k, v in A["items"]:
    base, w, h, sw, bpp = k
    if v["w"] == 0 or w * h >= 3840 * 2160:
        continue
    tag = "" if not B else ("" if k in bkeys else ("NEW-BASE" if bshape[(w, h, v["what"])] else "NEW"))
    rows.append((w * h, base, w, h, v["what"], v["w"], v["r"], v["first"], v["last"], tag))
for px, base, w, h, what, nw, nr, f, l, tag in sorted(rows):
    print("  %#012x %5dx%-5d %-22s writes %4d reads %4d ev %5d..%-5d %s" % (base, w, h, what, nw, nr, f, l, tag))
if B:
    print("\nimages only in the first dump (targets and read T#s, by base+size):")
    for s, e, k, v in A["items"]:
        if k not in bkeys:
            base, w, h, sw, bpp = k
            print("  %#012x %5dx%-5d %-22s writes %4d reads %4d ev %5d..%-5d" % (base, w, h, v["what"], v["w"], v["r"], v["first"], v["last"]))
