"""T#s of a memsnap heap copy within an index range, or of given formats: python -I heapnear.py <heap.bin> <lo> <hi> [minpx]"""
import sys, struct
body = open(sys.argv[1], "rb").read()[56:]
lo, hi = int(sys.argv[2]), int(sys.argv[3]); minpx = int(sys.argv[4]) if len(sys.argv) > 4 else 0
for j in range(lo, min(hi, len(body) // 32)):
    d = struct.unpack_from("<8I", body, 32 * j)
    if (d[3] >> 28) not in (9, 10, 13): continue
    base = ((d[1] & 0xff) << 32 | d[0]) << 8
    if not base: continue
    w = ((d[1] >> 30) | ((d[2] & 0xfff) << 2)) + 1; h = ((d[2] >> 14) & 0x3fff) + 1
    if w * h < minpx: continue
    sw, f = (d[3] >> 20) & 0x1f, (d[1] >> 20) & 0x1ff
    lastmip = (d[3] >> 16) & 0xf
    print("[%d] %#x %dx%d f%d sw%d mips%d w6=%#x" % (j, base, w, h, f, sw, lastmip + 1, d[6]))
