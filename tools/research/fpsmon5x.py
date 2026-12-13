"""fpsmon5x.py (copy of runs/rig-scripts/fpsmon.py with the 5X log paths) <host> <seconds> [out.csv]: read-only live sampler while someone plays (2026-12-04, combat drop study).
Every ~1 s it reads the run counters (/data/ps5-fg/logs/ps5-lsfg-run.txt) and the launcher's sensor line, and
prints one line per interval:
  real   real (game) frames shown per second
  gen/r  generated frames per real frame (0 = frame generation off)
  held   share of real frames the limiter held back (> 0: the game was faster than the lock - not the bottleneck)
  slack  limiter wait per real frame, ms (how far ahead of the lock the game was)
  mark   wait for the generation chain's GPU marker per real frame, ms (GPU busy)
  copy   CPU frame copy-in per real frame, ms
  rcpu   render thread CPU time, pad read -> flip, ms (EWMA, anti-lag's measure; counted with anti-lag off too)
  gdt    GPU completion cadence, ms (EWMA)
  cpu% / gpuMHz / W from the auto-launcher's sensors
Nothing is written on the console."""
import ftplib
import io
import re
import sys
import time

H, SECS = sys.argv[1], float(sys.argv[2])
OUT = sys.argv[3] if len(sys.argv) > 3 else None


def get(f, p):
    b = io.BytesIO()
    f.retrbinary("RETR " + p, b.write)
    return b.getvalue().decode("utf-8", "replace")


def num(t, k):
    m = re.search(r"\b" + re.escape(k) + r"[= ](\d+(?:\.\d+)?)", t)
    return float(m.group(1)) if m else float("nan")


def sample(f):
    t = get(f, "/data/ps5-fg/logs/ps5-lsfg-run.txt")
    try:
        s = get(f, "/data/ps5-fg/logs/ps5-fg-sensors.txt")
    except ftplib.all_errors:
        s = ""
    d = {k: num(t, k) for k in ("flips", "gen", "elapsed_ms", "limited", "limit_wait_ms", "marker_wait_ms",
                                "copyin_us", "ren_cpu_us", "gpu_dt_us", "ft_us")}
    for k in ("cpu_pct", "gpu_mhz", "power_w", "cpu_c", "gpu_c"):
        d[k] = num(s, k)
    d["fsr3"] = "fsr3: on" in t or bool(re.search(r"fsr3: ON", t))
    d["mvfg"] = bool(re.search(r"mvfg: ON", t))
    return d


f = ftplib.FTP()
f.connect(H, 2121, timeout=15)
f.login()
f.set_pasv(True)
out = open(OUT, "w", encoding="utf-8") if OUT else None
hdr = "time      real  gen/r  held  slack  mark  copy  rcpu   gdt  cpu% gpuMHz    W"
print(hdr, flush=True)
if out:
    out.write("time,real,gen_per_real,held,slack_ms,mark_ms,copy_ms,rcpu_ms,gdt_ms,cpu_pct,gpu_mhz,power_w\n")
prev = sample(f)
t_end = time.time() + SECS
while time.time() < t_end:
    time.sleep(1.0)
    try:
        cur = sample(f)
    except ftplib.all_errors:
        try:
            f.close()
        except Exception:
            pass
        f = ftplib.FTP()
        f.connect(H, 2121, timeout=15)
        f.login()
        f.set_pasv(True)
        continue
    dfl, dms = cur["flips"] - prev["flips"], cur["elapsed_ms"] - prev["elapsed_ms"]
    if dms <= 0 or dfl <= 0:
        prev = cur
        continue
    real = dfl * 1000.0 / dms
    per = lambda k, sc=1.0: (cur[k] - prev[k]) / dfl * sc
    row = (time.strftime("%H:%M:%S"), real, (cur["gen"] - prev["gen"]) / dfl, per("limited"), per("limit_wait_ms"),
           per("marker_wait_ms"), per("copyin_us", 0.001), cur["ren_cpu_us"] / 1000.0, cur["gpu_dt_us"] / 1000.0,
           cur["cpu_pct"], cur["gpu_mhz"], cur["power_w"])
    print("%s %5.1f %6.2f %5.2f %6.2f %5.2f %5.2f %5.1f %5.1f %5.0f %6.0f %4.0f" % row, flush=True)
    if out:
        out.write(",".join(str(round(x, 3)) if isinstance(x, float) else x for x in row) + "\n")
        out.flush()
    prev = cur
f.quit()
