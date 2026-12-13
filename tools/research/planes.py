"""memsnap file of linear R8 planes -> PNGs (one per range): python -I planes.py <memsnap.bin> <out-prefix> <w> <h> [pitch]"""
import sys, struct
import numpy as np
from PIL import Image
raw = open(sys.argv[1], "rb").read(); pre = sys.argv[2]; W, H = int(sys.argv[3]), int(sys.argv[4])
P = int(sys.argv[5]) if len(sys.argv) > 5 else W
o = 0
while o + 56 <= len(raw):
    addr, ln, bad = struct.unpack_from("<QQQ", raw, o + 28)
    body = raw[o + 56:o + 56 + ln]; o += 56 + ln
    a = np.frombuffer(body[:P * H], dtype=np.uint8).reshape(H, P)[:, :W]
    p = "%s-%x.png" % (pre, addr)
    Image.fromarray(a, "L").resize((W // 2, H // 2)).save(p)
    print("%x min %d max %d mean %.1f -> %s" % (addr, a.min(), a.max(), a.mean(), p))
