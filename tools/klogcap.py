"""klogcap.py <host> <seconds> <outfile>: save the PS5's klog stream (port 3232) to a file (ps6sx2: PCSX2's console
output from the GS inside the game, if the game's stdout reaches it)."""
import socket, sys, time

H, SECS, OUT = sys.argv[1], float(sys.argv[2]), sys.argv[3]
s = socket.create_connection((H, 3232), timeout=10)
s.settimeout(1.0)
end = time.time() + SECS
with open(OUT, "wb") as f:
    while time.time() < end:
        try:
            d = s.recv(65536)
        except socket.timeout:
            continue
        if not d:
            break
        f.write(d)
        f.flush()
