"""Set 32-bit words in the running game (payloads/pokewords.elf: checked against the expected value, game stopped for
the writes, read back, read again 2 s later): python -I poke.py <host> <list-file>
The list file: one "<addr-hex> <expected-hex> <new-hex>" per line. It is written to /data/ps5-poke-words.txt, which is
removed afterwards."""
import ftplib, io, os, socket, sys
H, LST = sys.argv[1], sys.argv[2]
ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "native", "m2r", "pokewords.elf")
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True)
f.storbinary("STOR /data/ps5-poke-words.txt", io.BytesIO(open(LST, "rb").read())); f.quit()
s = socket.create_connection((H, 9021), timeout=30); s.sendall(open(ELF, "rb").read()); s.settimeout(20); o = b""
try:
    while b"pokewords: done" not in o:
        c = s.recv(65536)
        if not c:
            break
        o += c
except socket.timeout:
    pass
s.close(); print(o.decode("utf-8", "replace"))
f = ftplib.FTP(); f.connect(H, 2121, timeout=60); f.login(); f.set_pasv(True)
try:
    f.delete("/data/ps5-poke-words.txt")
except ftplib.all_errors:
    pass
f.quit()
