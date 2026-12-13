"""Grab N consecutive frames from the core's frame socket (TVF1): mean brightness of each, PNGs of the first few.
Usage: tvgrab.py <host> <port> <n> <outdir>  (the module must be off: the core serves one client at a time)"""
import socket, struct, sys, os, zlib, time
host, port, n, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
os.makedirs(out, exist_ok=True)
def rd(s, k):
    b = bytearray()
    while len(b) < k:
        c = s.recv(k - len(b))
        if not c: raise EOFError
        b += c
    return bytes(b)
def png(path, w, h, rgba):
    raw = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    def ch(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + ch(b"IDAT", zlib.compress(raw, 1)) + ch(b"IEND", b""))
s = socket.create_connection((host, port), timeout=10)
t0 = time.time()
for i in range(n):
    magic, w, h, seq, nb = struct.unpack("<IHHII", rd(s, 16))
    px = rd(s, nb)
    m = sum(px[0::4 * 97]) / max(1, len(px[0::4 * 97]))
    print("%2d seq %6d t %.3f mean R %.1f" % (i, seq, time.time() - t0, m))
    if i < 8: png(os.path.join(out, "f%02d.png" % i), w, h, px)
s.close()
