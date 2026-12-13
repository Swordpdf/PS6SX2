"""Log every change of the game's console prompt buffer (eboot VA 0xb3a7ee8) for <seconds>: python -I promptwatch.py <host> <s>"""
import os, subprocess, sys, time, struct
H, T = sys.argv[1], float(sys.argv[2])
HERE = os.path.dirname(os.path.abspath(__file__)); tmp = os.path.join(HERE, "..", "pro3", "pw.bin")
last = None; t0 = time.time()
while time.time() - t0 < T:
    subprocess.run([sys.executable, "-I", os.path.join(HERE, "memraw.py"), H, tmp, "b3a7e80:100"], capture_output=True)
    try:
        raw = open(tmp, "rb").read()[56:]
    except OSError:
        continue
    s = raw[0x68:0x68 + 64].split(b"\0")[0].decode("utf-8", "replace")
    pre = raw[0x40:0x68].hex()
    if (s, pre) != last:
        print("%6.1f s  %-40r  before: %s" % (time.time() - t0, s, pre), flush=True); last = (s, pre)
