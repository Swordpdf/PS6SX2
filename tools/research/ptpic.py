"""Run payloads/ptpic.elf: python -I ptpic.py <host> <addr-hex> <len-hex> [<file to write>]
Without a file: a read-only page-table walk. With one: its bytes are written at addr through the game's page tables."""
import ftplib, io, os, socket, sys
H, A, L = sys.argv[1], sys.argv[2], sys.argv[3]
DATA = sys.argv[4] if len(sys.argv) > 4 else None
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "ptpic.elf")
f = ftplib.FTP(); f.connect(H, 2121, timeout=30); f.login(); f.set_pasv(True)
try:
    f.delete("/data/ps5-ptpic.bin")
except ftplib.all_errors:
    pass
f.storbinary("STOR /data/ps5-ptpic.txt", io.BytesIO(("%s %s\n" % (A, L)).encode()))
if DATA:
    f.storbinary("STOR /data/ps5-ptpic.bin", io.BytesIO(open(DATA, "rb").read()))
f.quit()
s = socket.create_connection((H, 9021), timeout=30); s.sendall(open(ELF, "rb").read()); s.settimeout(30); o = b""
try:
    while b"ptpic: done" not in o:
        c = s.recv(65536)
        if not c:
            break
        o += c
except socket.timeout:
    print("(timeout)")
s.close(); print(o.decode("utf-8", "replace"))
f = ftplib.FTP(); f.connect(H, 2121, timeout=30); f.login(); f.set_pasv(True)
for p in ("/data/ps5-ptpic.txt", "/data/ps5-ptpic.bin"):
    try:
        f.delete(p)
    except ftplib.all_errors:
        pass
f.quit()
