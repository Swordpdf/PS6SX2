"""Copy render targets out of the running game and save them as PNGs: python -I tvsnap.py <host> <out-dir> <label>
<base-hex>:<w>x<h> ...   Each image is RGBA8 in 64 KiB tiles (sw_mode 27, the layout detile_frames.py reads). Writes
/data/ps5-memsnap.txt (one "force" line per image), sends payloads/memsnap.elf (read-only towards the game; GPU-only
memory gets CPU read for the copy, then its old protection back), fetches /data/ps5-memsnap-0.bin, removes both from the
console, writes <out-dir>/<label>-<base>.png."""
import ftplib, io, os, socket, struct, sys, time
import numpy as np
from PIL import Image

FILE = sys.argv[2] if sys.argv[1] == "--file" else None
if FILE:
    sys.argv = sys.argv[:1] + sys.argv[3:]
    sys.argv.insert(1, "-")
H, OUT, LABEL = sys.argv[1], sys.argv[2], sys.argv[3]
imgs = []
for a in sys.argv[4:]:
    b, wh = a.split(":"); w, h = wh.split("x")
    imgs.append((int(b, 16), int(w), int(h)))
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "memsnap.elf")


def ftp():
    f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True); return f


def span(w, h):
    return -(-w // 128) * -(-h // 128) * 65536


def snap():
    lst = "".join("i%x %#x %#x force\n" % (b, b, span(w, h)) for b, w, h in imgs)
    f = ftp()
    try:
        f.delete("/data/ps5-memsnap-0.bin")
    except ftplib.all_errors:
        pass
    f.storbinary("STOR /data/ps5-memsnap.txt", io.BytesIO(lst.encode())); f.quit()
    s = socket.create_connection((H, 9021), timeout=30); s.sendall(open(ELF, "rb").read())
    s.settimeout(30); outp = b""
    try:
        while True:
            c = s.recv(65536)
            if not c:
                break
            outp += c
    except socket.timeout:
        pass
    s.close()
    print(outp.decode("utf-8", "replace")[-2500:])
    time.sleep(1)
    f = ftp(); bio = io.BytesIO()
    f.retrbinary("RETR /data/ps5-memsnap-0.bin", bio.write)
    for p in ("/data/ps5-memsnap-0.bin", "/data/ps5-memsnap.txt"):
        try:
            f.delete(p)
        except ftplib.all_errors as e:
            print("delete", p, e)
    f.quit()
    return bio.getvalue()


raw = open(FILE, "rb").read() if FILE else snap()
os.makedirs(OUT, exist_ok=True)
if not FILE:
    open(os.path.join(OUT, LABEL + "-memsnap.bin"), "wb").write(raw)


def d4x(x):
    x &= 127
    return ((x << 2) & 0x0C) ^ ((x << 5) & 0x380) ^ ((x << 4) & 0x400) ^ ((x << 6) & 0x800) ^ ((x << 9) & 0xA000)


def d4y(y):
    y &= 127
    return ((y << 4) & 0x70) ^ ((y << 5) & 0xF00) ^ ((y << 9) & 0x1000) ^ ((y << 8) & 0x4000)


o = 0
while o + 56 <= len(raw):
    magic, name, addr, ln, bad = raw[o:o + 4], raw[o + 4:o + 28], *struct.unpack_from("<QQQ", raw, o + 28)
    body = raw[o + 56:o + 56 + ln]  # 56-byte header: 52 + 4 padding
    o += 56 + ln
    m = [(b, w, h) for b, w, h in imgs if b == addr]
    if magic != b"MSN1" or not m:
        print("record", magic, hex(addr), "skipped"); continue
    b, w, h = m[0]
    tpr = -(-w // 128)
    xs, ys = np.arange(w), np.arange(h)
    dx = np.array([d4x(x) for x in range(128)])[xs & 127]
    dy = np.array([d4y(y) for y in range(128)])[ys & 127]
    idx = ((ys >> 7)[:, None] * tpr * 65536 + (xs >> 7)[None, :] * 65536 + (dx[None, :] ^ dy[:, None])) >> 2
    tex = np.frombuffer(body[:len(body) // 4 * 4], dtype=np.uint32)
    img = tex[np.minimum(idx, len(tex) - 1)].view(np.uint8).reshape(h, w, 4)
    p = os.path.join(OUT, "%s-%x.png" % (LABEL, b))
    Image.fromarray(np.ascontiguousarray(img[:, :, :3]), "RGB").save(p)
    print("%x %dx%d unreadable %#x -> %s" % (b, w, h, bad, p))
