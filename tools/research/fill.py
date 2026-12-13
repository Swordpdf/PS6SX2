"""Fill ranges of the running game with one byte each (payloads/memfill.elf: game stopped for the writes,
GPU-only memory gets CPU write for the fill, each range read back): python -I fill.py <host> <list-file>
The list file: one "<addr-hex> <len-hex> <byte-hex>" per line, 8 at most. It is written to /data/ps5-memfill.txt, which is
removed afterwards."""
import ftplib, io, os, socket, sys
H, LST = sys.argv[1], sys.argv[2]
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "memfill.elf")
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True)
f.storbinary("STOR /data/ps5-memfill.txt", io.BytesIO(open(LST, "rb").read())); f.quit()
s = socket.create_connection((H, 9021), timeout=30); s.sendall(open(ELF, "rb").read()); s.settimeout(20); o = b""
try:
    while b"memfill: done" not in o:
        c = s.recv(65536)
        if not c:
            break
        o += c
except socket.timeout:
    pass
s.close(); print(o.decode("utf-8", "replace"))
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True)
try:
    f.delete("/data/ps5-memfill.txt")
except ftplib.all_errors:
    pass
f.quit()
