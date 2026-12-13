"""Run payloads/psbudget.elf (ps6sx2 step 4b) on the console and print its report as it comes:
python -I psbudget.py <host> [report.txt]"""
import os, socket, sys, time
H = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else None
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "psbudget.elf")
s = socket.create_connection((H, 9021), timeout=30)
s.sendall(open(ELF, "rb").read())
s.settimeout(60)
o = b""
t0 = time.time()
try:
    while b"psbudget: done" not in o and time.time() - t0 < 300:
        c = s.recv(65536)
        if not c:
            break
        o += c
        sys.stdout.write(c.decode("utf-8", "replace")); sys.stdout.flush()
except socket.timeout:
    print("\n(no output for 60 s)")
s.close()
if OUT:
    open(OUT, "w", encoding="utf-8").write(time.strftime("%Y-%m-%d %H:%M:%S\n") + o.decode("utf-8", "replace"))
