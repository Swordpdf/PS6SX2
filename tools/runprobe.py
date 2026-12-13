"""Send a probe ELF to the console's ELF loader (9021) and print its report until a line is just '<name>: done'
(a line that starts with the word, so a '[dbg] x: done' line inside the report does not end it):
python -I runprobe.py <host> <elf> [report.txt]   (gives up after 30 s without output)"""
import re, socket, sys, time
END = re.compile(rb"(^|\n)[A-Za-z0-9_]+: done\r?\n")
H, ELF = sys.argv[1], sys.argv[2]
OUT = sys.argv[3] if len(sys.argv) > 3 else None
s = socket.create_connection((H, 9021), timeout=30)
s.sendall(open(ELF, "rb").read())
s.settimeout(30)
o = b""
try:
    while not END.search(o):
        c = s.recv(65536)
        if not c:
            print("\n(the loader closed the connection)")
            break
        o += c
        sys.stdout.write(c.decode("utf-8", "replace")); sys.stdout.flush()
except socket.timeout:
    print("\n(no output for 30 s)")
s.close()
if OUT:
    open(OUT, "w", encoding="utf-8").write(time.strftime("%Y-%m-%d %H:%M:%S\n") + o.decode("utf-8", "replace"))
