"""Copy textures out of the running game by heap index and save them as PNGs (read-only):
  python -I texdump.py <host> <heap.bin> <out-dir> <index> [<index> ...]
  python -I texdump.py --file <memsnap.bin> <heap.bin> <out-dir> <index> ...   (decode an earlier copy again)
BC1..BC7 (formats 169-182) and 8_8_8_8 (56 / 130) with swizzle 0 (linear), 5 (4KB_S) or 9 (64KB_S). The standard
swizzle's bit order is not certain for every element size: each texture is decoded with a few candidate orders and the
smoothest result is kept (its name is in the file name). Only mip level 0 of single-mip textures is placed for sure; for a
mipped texture mip 0 is tried at the start and at the end of the allocation (GFX10 keeps the small mips first)."""
import io, os, struct, subprocess, sys
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
A = sys.argv[1:]
if A[0] == "--file":
    HOST, SNAP, A = None, A[1], A[2:]
else:
    HOST, SNAP, A = A[0], None, A[1:]
HEAP, OUT, IDX = A[0], A[1], [int(a) for a in A[2:]]
os.makedirs(OUT, exist_ok=True)

DXGI = {169: 71, 170: 72, 171: 74, 172: 75, 173: 77, 174: 78, 175: 80, 176: 81, 177: 83, 178: 84,
        179: 95, 180: 96, 181: 98, 182: 99}
BPE = {169: 8, 170: 8, 175: 8, 176: 8}


def tdesc(j):
    body = open(HEAP, "rb").read()[56:]
    d = struct.unpack_from("<8I", body, 32 * j)
    base = ((d[1] & 0xff) << 32 | d[0]) << 8
    w = ((d[1] >> 30) | ((d[2] & 0xfff) << 2)) + 1; h = ((d[2] >> 14) & 0x3fff) + 1
    return dict(j=j, base=base, w=w, h=h, f=(d[1] >> 20) & 0x1ff, sw=(d[3] >> 20) & 0x1f, mips=((d[3] >> 16) & 0xf) + 1)


def X(i): return ("x", i)
def Y(i): return ("y", i)


# candidate bit orders (element-offset bit 0 upward), 16 bits = a 64 KiB block for 16-byte elements
CAND = {  # 4KB_S orders found by search on the Pro's textures (12-12): BC7 portrait clean with 16-byte "a"
    16: {"a": [Y(0), Y(1), X(0), X(1), Y(2), X(2), Y(3), X(3), Y(4), X(4), Y(5), X(5)],
         "b": [Y(0), Y(1), X(0), X(1), Y(2), X(2), Y(3), X(3), X(4), Y(4), X(5), Y(5)]},
    8: {"a": [X(0), Y(0), Y(1), X(1), X(2), Y(2), X(3), Y(3), X(4), Y(4), X(5), Y(5), X(6)],
        "b": [X(0), Y(0), Y(1), X(1), X(2), Y(2), X(3), Y(3), X(4), X(5), Y(4), Y(5), X(6)]},
    4: {"a": [X(0), X(1), Y(0), Y(1), X(2), Y(2), X(3), Y(3), X(4), Y(4), X(5), Y(5), X(6), Y(6)],
        "b": [X(0), X(1), Y(0), Y(1), Y(2), X(2), Y(3), X(3), Y(4), X(4), Y(5), X(5), Y(6), X(6)]},
}


def geometry(t):
    bc = t["f"] in DXGI
    bpe = BPE.get(t["f"], 16) if bc else 4
    ew, eh = (-(-t["w"] // 4), -(-t["h"] // 4)) if bc else (t["w"], t["h"])
    blk = {0: 256, 5: 4096, 9: 65536}.get(t["sw"])
    return bc, bpe, ew, eh, blk


def nbits(blk, bpe):
    return (blk // bpe).bit_length() - 1


def dims(pat):
    return 1 << sum(1 for a, _ in pat if a == "x"), 1 << sum(1 for a, _ in pat if a == "y")


def span(t):
    bc, bpe, ew, eh, blk = geometry(t)
    if t["sw"] == 0:
        return -(-ew * bpe // 256) * 256 * eh * (2 if t["mips"] > 1 else 1)
    pat = CAND[bpe]["a"][:nbits(blk, bpe)]
    bw, bh = dims(pat)
    one = -(-ew // bw) * -(-eh // bh) * blk
    return one * 2 if t["mips"] > 1 else one


def place(raw, t, pat, off):
    bc, bpe, ew, eh, blk = geometry(t)
    bw, bh = dims(pat)
    xs, ys = np.arange(ew), np.arange(eh)
    ox = np.zeros(ew, np.int64); oy = np.zeros(eh, np.int64)
    for bit, (a, i) in enumerate(pat):
        if a == "x": ox |= ((xs >> i) & 1) << bit
        else: oy |= ((ys >> i) & 1) << bit
    tpr = -(-ew // bw)
    eoff = ((ys // bh)[:, None] * tpr + (xs // bw)[None, :]) * (blk // bpe) + (ox[None, :] | oy[:, None])
    src = np.frombuffer(raw, np.uint8)
    byt = off + eoff[..., None] * bpe + np.arange(bpe)
    if byt.max() >= len(src):
        return None
    return src[byt].reshape(eh, ew * bpe)


def linear(raw, t, off):
    bc, bpe, ew, eh, blk = geometry(t)
    pitch = -(-ew * bpe // 256) * 256
    src = np.frombuffer(raw, np.uint8)
    if off + pitch * eh > len(src): return None
    return src[off:off + pitch * eh].reshape(eh, pitch)[:, :ew * bpe]


def decode(blocks, t):
    bc, bpe, ew, eh, blk = geometry(t)
    if not bc:
        img = blocks.reshape(eh, ew, 4)
        return Image.fromarray(np.ascontiguousarray(img), "RGBA")
    hdr = struct.pack("<4sIIIIIII44s", b"DDS ", 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000, eh * 4, ew * 4,
                      len(blocks.tobytes()), 0, 1, b"\0" * 44)
    hdr += struct.pack("<II4s20s", 32, 0x4, b"DX10", b"\0" * 20) + struct.pack("<IIIII", 0x1000, 0, 0, 0, 0)
    hdr += struct.pack("<IIIII", DXGI[t["f"]], 3, 0, 1, 0)
    img = Image.open(io.BytesIO(hdr + blocks.tobytes())); img.load()
    return img.convert("RGBA").crop((0, 0, t["w"], t["h"]))


def roughness(img):
    a = np.asarray(img.convert("L"), np.float32)
    return float(np.abs(np.diff(a, axis=0)).mean() + np.abs(np.diff(a, axis=1)).mean())


ts = [tdesc(j) for j in IDX]
if SNAP:
    raw = open(SNAP, "rb").read()
else:
    snap = os.path.join(OUT, "texdump-memsnap.bin")
    args = [sys.executable, "-I", os.path.join(HERE, "memraw.py"), HOST, snap]
    args += ["%x:%x" % (t["base"], span(t)) for t in ts]
    subprocess.run(args, check=True)
    raw = open(snap, "rb").read()
recs = {}
o = 0
while o + 56 <= len(raw):
    addr, ln, bad = struct.unpack_from("<QQQ", raw, o + 28)
    recs[addr] = (raw[o + 56:o + 56 + ln], bad); o += 56 + ln
for t in ts:
    body, bad = recs.get(t["base"], (b"", 0))
    bc, bpe, ew, eh, blk = geometry(t)
    tag = "[%d] %#x %dx%d f%d sw%d mips%d" % (t["j"], t["base"], t["w"], t["h"], t["f"], t["sw"], t["mips"])
    if not body or (t["f"] not in DXGI and t["f"] not in (56, 130)) or blk is None:
        print(tag, "skipped (no copy / format / swizzle)", "unreadable %#x" % bad); continue
    offs = [0]
    if t["mips"] > 1:
        one = span(t) // 2
        offs.append(len(body) - one)
    best = None
    for off in offs:
        pats = {"lin": None} if t["sw"] == 0 else {k: p[:nbits(blk, bpe)] for k, p in CAND[bpe].items()}
        for k, p in pats.items():
            bl = linear(body, t, off) if p is None else place(body, t, p, off)
            if bl is None: continue
            try:
                img = decode(bl, t)
            except Exception as e:
                print(tag, k, "decode failed:", e); continue
            r = roughness(img)
            if best is None or r < best[0]: best = (r, k, off, img)
    if not best:
        print(tag, "nothing decoded"); continue
    r, k, off, img = best
    p = os.path.join(OUT, "t%d-%dx%d-f%d-%s%s.png" % (t["j"], t["w"], t["h"], t["f"], k, "-end" if off else ""))
    img.save(p)
    print(tag, "-> %s (order %s, roughness %.1f, unreadable %#x)" % (os.path.basename(p), k, r, bad))
