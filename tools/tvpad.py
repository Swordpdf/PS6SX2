"""tvpad.py <host> <seconds> <outdir> [WHEN:BUTTONS[:MS] ...]: the in-game TV module's side of the ps6core connection,
from the PC (ps6sx2 step 5 test): connects to <host>:9131, takes the frames (saves <outdir>/latest.png about once a second
and <outdir>/at-<WHEN>.png just before each press), and sends pad messages ("TVP1" + u32 PS5 ScePadData buttons + u8 lx ly
rx ry l2 r2 + 2 zero bytes) every 100 ms, with BUTTONS held for MS milliseconds (default 150) at WHEN seconds.
BUTTONS: names joined by '+': up right down left triangle circle cross square options touchpad l1 r1 l2 r2 l3 r3,
or lx=N / ly=N / rx=N / ry=N (0..255) to hold a stick. Example: tvpad.py <console-ip> 40 pro2/pad1 12:cross 20:options"""
import os, socket, struct, sys, threading, time
from PIL import Image

H, SECS, OUT = sys.argv[1], float(sys.argv[2]), sys.argv[3]
BITS = {"l3": 0x2, "r3": 0x4, "options": 0x8, "up": 0x10, "right": 0x20, "down": 0x40, "left": 0x80, "l2": 0x100,
        "r2": 0x200, "l1": 0x400, "r1": 0x800, "triangle": 0x1000, "circle": 0x2000, "cross": 0x4000, "square": 0x8000,
        "touchpad": 0x100000}
events = []
for a in sys.argv[4:]:
    p = a.split(":")
    events.append((float(p[0]), p[1], float(p[2]) if len(p) > 2 else 150.0))
os.makedirs(OUT, exist_ok=True)
s = socket.create_connection((H, 9131), timeout=10)
s.settimeout(10)
lock = threading.Lock()
latest = [None]
t0 = time.time()
stop = [False]


def recv_all(n):
    b = bytearray()
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise ConnectionError("closed")
        b += c
    return bytes(b)


def frames():
    n = 0
    last_save = 0.0
    try:
        while not stop[0]:
            magic, w, h, seq, nbytes = struct.unpack("<IHHII", recv_all(16))
            if magic != 0x31465654:
                print("bad header", hex(magic)); break
            px = recv_all(nbytes)
            n += 1
            with lock:
                latest[0] = (w, h, px)
            if time.time() - last_save > 1.0:
                Image.frombytes("RGBA", (w, h), px).convert("RGB").save(os.path.join(OUT, "latest.png"))
                last_save = time.time()
    except Exception as e:
        print("frames ended:", type(e).__name__, e)
    print("frames received:", n, flush=True)


def save(name):
    with lock:
        f = latest[0]
    if f:
        Image.frombytes("RGBA", (f[0], f[1]), f[2]).convert("RGB").save(os.path.join(OUT, name))


th = threading.Thread(target=frames, daemon=True)
th.start()
held = []  # (until, buttons, sticks)
done = set()
while time.time() - t0 < SECS:
    t = time.time() - t0
    for i, (when, btn, ms) in enumerate(events):
        if i not in done and t >= when:
            done.add(i)
            save("at-%g.png" % when)
            b, st = 0, {}
            for name in btn.split("+"):
                if "=" in name:
                    k, v = name.split("="); st[k] = int(v)
                else:
                    b |= BITS[name]
            held.append((time.time() + ms / 1000.0, b, st))
            print("%.1fs press %s for %d ms" % (t, btn, ms), flush=True)
    now = time.time()
    held = [h for h in held if h[0] > now]
    b = 0
    st = {"lx": 128, "ly": 128, "rx": 128, "ry": 128}
    for _, hb, hs in held:
        b |= hb
        st.update(hs)
    l2 = 255 if b & 0x100 else 0
    r2 = 255 if b & 0x200 else 0
    s.sendall(struct.pack("<IIBBBBBBBB", 0x31505654, b, st["lx"], st["ly"], st["rx"], st["ry"], l2, r2, 0, 0))
    time.sleep(0.02 if held else 0.1)
save("end.png")
stop[0] = True
s.close()
print("done")
