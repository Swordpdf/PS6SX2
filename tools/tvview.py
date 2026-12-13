"""tvview.py <host> [seconds] [outdir]: connect to the PS5SX2 core payload's frame port (9131) and save what it shows.
Frames are the ps6sx2 format (16-byte header: magic 'TVF1', u16 w, u16 h, u32 seq, u32 bytes, then w*h RGBA).
Writes <outdir>/latest.png about once a second and <outdir>/first.png, prints the rate every 5 s; keeps
reconnecting until the time is up (the payload may still be starting)."""
import os
import socket
import struct
import sys
import time

from PIL import Image

H = sys.argv[1]
SECS = float(sys.argv[2]) if len(sys.argv) > 2 else 120.0
OUT = sys.argv[3] if len(sys.argv) > 3 else "."
PORT = 9131
os.makedirs(OUT, exist_ok=True)


def recv_all(s, n):
    b = bytearray()
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise ConnectionError("closed")
        b += c
    return bytes(b)


def save(px, w, h, name):
    Image.frombytes("RGBA", (w, h), px).convert("RGB").save(os.path.join(OUT, name))


t_end = time.time() + SECS
total = 0
first_saved = False
while time.time() < t_end:
    try:
        s = socket.create_connection((H, PORT), timeout=5)
    except OSError:
        time.sleep(2)
        continue
    print(time.strftime("%H:%M:%S"), "connected", flush=True)
    s.settimeout(15)
    n = 0
    t_rate, n_rate, t_png = time.time(), 0, 0.0
    try:
        while time.time() < t_end:
            magic, w, h, seq, nbytes = struct.unpack("<IHHII", recv_all(s, 16))
            if magic != 0x31465654 or nbytes != w * h * 4:
                print("bad header", hex(magic), w, h, nbytes, flush=True)
                break
            px = recv_all(s, nbytes)
            n += 1
            total += 1
            n_rate += 1
            now = time.time()
            if not first_saved:
                save(px, w, h, "first.png")
                first_saved = True
            if now - t_png >= 1.0:
                save(px, w, h, "latest.png")
                t_png = now
            if now - t_rate >= 5.0:
                print(time.strftime("%H:%M:%S"), "frames %d (%.1f/s), seq %d, %dx%d" % (total, n_rate / (now - t_rate), seq, w, h),
                      flush=True)
                t_rate, n_rate = now, 0
    except (OSError, ConnectionError) as e:
        print(time.strftime("%H:%M:%S"), "connection ended:", type(e).__name__, e, flush=True)
    s.close()
print("done: %d frames" % total)
