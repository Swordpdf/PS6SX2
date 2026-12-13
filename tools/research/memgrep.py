"""Find strings in the running game's CPU memory (payloads/memgrep.elf, read-only):
  python -I memgrep.py <host> <out.txt> <pattern> [<pattern> ...]   ("u:" first = also as UTF-16LE)"""
import ftplib, io, os, socket, sys
H, OUT, PATS = sys.argv[1], sys.argv[2], sys.argv[3:]
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "memgrep.elf")
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True)
f.storbinary("STOR /data/ps5-memgrep.txt", io.BytesIO("\n".join(PATS).encode() + b"\n")); f.quit()
s = socket.create_connection((H, 9021), timeout=30); s.sendall(open(ELF, "rb").read()); s.settimeout(200); o = b""
try:
    while True:
        c = s.recv(65536)
        if not c:
            break
        o += c
except socket.timeout:
    pass
s.close()
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True); b = io.BytesIO()
try:
    f.retrbinary("RETR /data/ps5-memgrep-out.txt", b.write)
except ftplib.all_errors as e:
    print("no output file:", e)
for p in ("/data/ps5-memgrep-out.txt", "/data/ps5-memgrep.txt"):
    try:
        f.delete(p)
    except ftplib.all_errors:
        pass
f.quit(); open(OUT, "wb").write(b.getvalue() or o)
t = (b.getvalue() or o).decode("utf-8", "replace")
print("\n".join(l for l in t.splitlines() if not l.startswith("    "))[-3000:])
