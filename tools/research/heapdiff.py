"""Heap entries (T#s) that differ between two memsnap heap copies: python -I heapdiff.py <a-heap.bin> <b-heap.bin> [minpx]"""
import sys, struct
A = open(sys.argv[1], "rb").read()[56:]; B = open(sys.argv[2], "rb").read()[56:]
minpx = int(sys.argv[3]) if len(sys.argv) > 3 else 128 * 128
def desc(d):
    if (d[3] >> 28) not in (9, 10, 13): return None
    base = ((d[1] & 0xff) << 32 | d[0]) << 8
    w = ((d[1] >> 30) | ((d[2] & 0xfff) << 2)) + 1; h = ((d[2] >> 14) & 0x3fff) + 1
    return base, w, h, (d[3] >> 20) & 0x1f, (d[1] >> 20) & 0x1ff
s = lambda t: "-" if t is None else "%#x %dx%d sw%d f%d" % t
n = 0
for j in range(min(len(A), len(B)) // 32):
    a = struct.unpack_from("<8I", A, 32 * j); b = struct.unpack_from("<8I", B, 32 * j)
    if a == b: continue
    da, db = desc(a), desc(b)
    if not any(t and t[1] * t[2] >= minpx for t in (da, db)): continue
    n += 1
    print("[%6d] A: %-40s B: %s" % (j, s(da), s(db)))
print(n, "changed entries")
