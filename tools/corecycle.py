"""corecycle.py <host> <elf> <tag> <seconds> [opt=value ...] [--press=WHEN:BUTTONS ...]: restart the ps6core payload
beside whatever runs: stop file -> wait for the old run's 'ps6core: done' (pro2/<old>-live.txt not needed: polls
/data/ps6core/core.log's last line) -> opts.txt + seconds.txt -> runprobe in this process -> presses at WHEN seconds."""
import ftplib, io, os, subprocess, sys, threading, time
H, ELF, TAG, SECS = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
opts = [a for a in sys.argv[5:] if not a.startswith("--press=")]
presses = [a[8:].split(":", 1) for a in sys.argv[5:] if a.startswith("--press=")]
D = os.path.dirname(os.path.abspath(__file__))
def ftp():
    f = ftplib.FTP(); f.connect(H, 2121, timeout=15); f.login(); f.set_pasv(True); return f
def rm(f, p):
    try:
        f.delete(p)
    except ftplib.all_errors:
        pass
f = ftp(); f.storbinary("STOR /data/ps6core/stop", io.BytesIO(b"1\n")); f.quit()
for _ in range(30):
    time.sleep(1)
    f = ftp(); b = io.BytesIO()
    try:
        f.retrbinary("RETR /data/ps6core/core.log", b.write)
    except ftplib.all_errors:
        pass
    f.quit()
    if b"ps6core: done" in b.getvalue()[-400:]:
        break
f = ftp(); rm(f, "/data/ps6core/stop"); rm(f, "/data/ps6core/press.txt")
if opts:
    f.storbinary("STOR /data/ps6core/opts.txt", io.BytesIO(("\n".join(opts) + "\n").encode()))
else:
    rm(f, "/data/ps6core/opts.txt")
f.storbinary("STOR /data/ps6core/seconds.txt", io.BytesIO((SECS + "\n").encode())); f.quit()
print(time.strftime("%H:%M:%S"), "restart", TAG, opts, presses, flush=True)
def press_later(when, buttons):
    time.sleep(float(when))
    g = ftp(); g.storbinary("STOR /data/ps6core/press.txt", io.BytesIO((buttons.replace("+", " ") + "\n").encode())); g.quit()
    print(time.strftime("%H:%M:%S"), "press", buttons, flush=True)
for w, b in presses:
    threading.Thread(target=press_later, args=(w, b), daemon=True).start()
pro2 = os.path.join(D, "..", "pro2")
with open(os.path.join(pro2, TAG + "-live.txt"), "w") as out:
    subprocess.run([sys.executable, "-I", os.path.join(D, "runprobe.py"), H, ELF, os.path.join(pro2, TAG + "-report.txt")], stdout=out, stderr=subprocess.STDOUT)
print(time.strftime("%H:%M:%S"), "run ended", flush=True)
