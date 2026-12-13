"""Watch a core run's live log and step its live settings down until it runs at full speed.
Usage: autotune.py <host> <live-log> <seconds>   (steps never go back up; each is logged)"""
import ftplib, io, re, sys, time
host, path, secs = sys.argv[1], sys.argv[2], float(sys.argv[3])
STEPS = [  # each: (live.txt text, what it is)
    ("eerate=-3\n", "PS2 processor at 50%"),
    ("maxskip=5\n", "frame skip up to 5 in a row"),
    ("eeskip=1\n", "EE cycle skip 1"),
    ("mipmap=0\n", "no mipmapping"),
    ("eeskip=2\n", "EE cycle skip 2"),
    ("eeskip=3\n", "EE cycle skip 3"),
]
def put(text):
    f = ftplib.FTP(); f.connect(host, 2121, timeout=15); f.login(); f.set_pasv(True)
    f.storbinary("STOR /data/ps6core/live.txt", io.BytesIO(text.encode())); f.quit()
step, seen, last_change, t0 = 0, 0, 0.0, time.time()
while time.time() - t0 < secs and step < len(STEPS):
    time.sleep(5)
    try:
        speeds = [int(m) for m in re.findall(r"load: speed (\d+)%", open(path, encoding="utf-8", errors="replace").read())]
    except OSError:
        continue
    if len(speeds) <= seen:
        continue
    seen = len(speeds)
    recent = speeds[-4:]
    if time.time() - last_change < 25 or len(recent) < 4:
        continue
    if max(recent) < 97:
        text, what = STEPS[step]
        put(text)
        print(time.strftime("%H:%M:%S"), "speeds %s -> step %d: %s (%s)" % (recent, step + 1, what, text.strip()), flush=True)
        step += 1
        last_change = time.time()
print(time.strftime("%H:%M:%S"), "autotune done at step", step, flush=True)
