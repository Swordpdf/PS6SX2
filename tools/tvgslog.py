"""tvgslog.py <host> [n]: the last n (40) tvcard / tvgs / ps2gs lines of the in-game module's worker log
(/data/ps5-fg/logs/ps5-worker.txt) and any /data/ps5-fg/logs/ps2gs-* files' names."""
import ftplib, io, sys

H = sys.argv[1]
N = int(sys.argv[2]) if len(sys.argv) > 2 else 40
f = ftplib.FTP()
f.connect(H, 2121, timeout=15)
f.login()
f.set_pasv(True)
b = io.BytesIO()
try:
    f.retrbinary("RETR /data/ps5-fg/logs/ps5-worker.txt", b.write)
except ftplib.all_errors as e:
    print("no worker log:", e)
try:
    names = [n for n in f.nlst("/data/ps5-fg/logs") if "ps2gs" in n]
except ftplib.all_errors:
    names = []
f.quit()
lines = [l for l in b.getvalue().decode("utf-8", "replace").splitlines() if "tvgs" in l or "ps2gs" in l or "tvcard" in l or "vkhw" in l or "[GS" in l]
print("\n".join(lines[-N:]))
if names:
    print("ps2gs files:", names)
