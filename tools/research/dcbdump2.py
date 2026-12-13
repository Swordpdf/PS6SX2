"""One frame command-buffer dump on the console, new /data/ps5-fg layout (runs/rig-scripts/dcbdump.py used the old one).
  python -I dcbdump2.py <host> <out-dir> <label> [--deep] [--noheap]
Creates /data/ps5-fg/switches/dcbdump (the probe removes it when armed); --deep / --noheap also create dcbdump-deep /
dcbdump-noheap for this one dump and remove them afterwards. Waits for the worker's "dcbprobe: wrote" line, fetches
/data/ps5-fg/logs/ps5-dcb.bin / .txt as <out-dir>/<label>-ps5-dcb.bin / .txt plus the worker's dcbprobe lines.
Read-only otherwise. Exit 1 if no dump within 60 s."""
import ftplib, io, os, sys, time

H, OUT, LABEL = sys.argv[1], sys.argv[2], sys.argv[3]
SW, LOG = "/data/ps5-fg/switches/", "/data/ps5-fg/logs/"
extra = [n for f, n in (("--deep", "dcbdump-deep"), ("--noheap", "dcbdump-noheap")) if f in sys.argv]


def ftp():
    f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True); return f


def get(f, p):
    b = io.BytesIO(); f.retrbinary("RETR " + p, b.write); return b.getvalue()


f = ftp()
w0 = get(f, LOG + "ps5-worker.txt")
n0 = w0.count(b"dcbprobe: wrote")
for n in extra + ["dcbdump"]:
    try:
        f.mkd(SW + n)
    except ftplib.all_errors as e:
        print("mkd", n, ":", e)
f.quit()
t0, ok = time.time(), False
while time.time() - t0 < 60:
    time.sleep(2.0)
    f = ftp()
    w = get(f, LOG + "ps5-worker.txt")
    if w.count(b"dcbprobe: wrote") > n0:
        time.sleep(1.5)
        os.makedirs(OUT, exist_ok=True)
        for n in ("ps5-dcb.bin", "ps5-dcb.txt"):
            data = get(f, LOG + n)
            open(os.path.join(OUT, LABEL + "-" + n), "wb").write(data)
            print(n, len(data), "bytes")
        new = w[len(w0):].decode("utf-8", "replace") if w.startswith(w0[:4096]) else w.decode("utf-8", "replace")
        lines = [l for l in new.splitlines() if "dcbprobe" in l]
        open(os.path.join(OUT, LABEL + "-worker.txt"), "w", encoding="utf-8").write("\n".join(lines) + "\n")
        ok = True
    if ok or time.time() - t0 >= 58:
        for n in extra:
            try:
                f.rmd(SW + n)
            except ftplib.all_errors as e:
                print("rmd", n, ":", e)
    f.quit()
    if ok:
        print("dump", LABEL, "in %.0f s" % (time.time() - t0))
        sys.exit(0)
print("no dump within 60 s")
sys.exit(1)
