"""Copy raw ranges of the running game's memory: python -I memraw.py <host> <out.bin> <addr-hex>:<len-hex> ...
(payloads/memsnap.elf, read-only towards the game; "force" adds CPU read to GPU-only memory for the copy). The output
is memsnap's file: per range a 56-byte header ("MSN1", name[24], addr, len, unreadable) then the bytes."""
import ftplib, io, os, socket, sys, time
H, OUT = sys.argv[1], sys.argv[2]
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "memsnap.elf")
lst = "".join("r%s %#x %#x force\n" % (a.split(":")[0], int(a.split(":")[0], 16), int(a.split(":")[1], 16)) for a in sys.argv[3:])
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True)
try:
    f.delete("/data/ps5-memsnap-0.bin")
except ftplib.all_errors:
    pass
f.storbinary("STOR /data/ps5-memsnap.txt", io.BytesIO(lst.encode())); f.quit()
s = socket.create_connection((H, 9021), timeout=30); s.sendall(open(ELF, "rb").read()); s.settimeout(30); o = b""
try:
    while True:
        c = s.recv(65536)
        if not c:
            break
        o += c
except socket.timeout:
    pass
s.close(); print(o.decode("utf-8", "replace")[-1500:]); time.sleep(1)
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True); b = io.BytesIO()
f.retrbinary("RETR /data/ps5-memsnap-0.bin", b.write)
for p in ("/data/ps5-memsnap-0.bin", "/data/ps5-memsnap.txt"):
    try:
        f.delete(p)
    except ftplib.all_errors:
        pass  # this server answers 226, which ftplib calls an error
f.quit(); open(OUT, "wb").write(b.getvalue()); print(OUT, len(b.getvalue()), "bytes")
