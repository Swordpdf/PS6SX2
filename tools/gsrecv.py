"""gsrecv.py <host> [seconds] [save.bin]: plan D check - read the core's GS stream (port 9132, opts gsstream=1) from the PC,
parse every packet the way the in-game module does (tvcard.inc tv_gs_thread) and print rates every 5 s. With save.bin the
first 64 MiB go to that file."""
import socket, struct, sys, time

H = sys.argv[1]
SECS = float(sys.argv[2]) if len(sys.argv) > 2 else 60.0
SAVE = sys.argv[3] if len(sys.argv) > 3 else None
REGS = 8192  # sizeof(GSPrivRegSet): the core sends what its build has; checked against the header's packets below


class R:
    def __init__(self, s):
        self.s, self.buf, self.pos, self.total = s, b"", 0, 0
        self.save = open(SAVE, "wb") if SAVE else None
        self.saved = 0

    def need(self, n):
        while len(self.buf) - self.pos < n:
            d = self.s.recv(1 << 20)
            if not d:
                raise EOFError
            self.total += len(d)
            if self.save and self.saved < (64 << 20):
                self.save.write(d)
                self.saved += len(d)
            self.buf = self.buf[self.pos:] + d
            self.pos = 0

    def read(self, n):
        self.need(n)
        b = self.buf[self.pos:self.pos + n]
        self.pos += n
        return b


s = socket.create_connection((H, 9132), timeout=20)
s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
r = R(s)
t0 = tlast = time.time()
n = {0: 0, 1: 0, 2: 0, 3: 0}
paths = [0, 0, 0, 0]
xbytes = 0
headers = 0
last = dict(total=0, v=0, x=0)
try:
    while time.time() - t0 < SECS:
        i = r.read(1)[0]
        if i == 0xFF:
            assert r.read(3) == b"\xff\xff\xff", "bad header magic"
            hsize, = struct.unpack("<I", r.read(4))
            h = struct.unpack("<9I", r.read(36))
            r.read(hsize - 36)
            st = r.read(h[1])
            r.read(REGS)
            headers += 1
            print("header %d: hsize %d, state %d bytes (version word %#x), crc %#x at %.1f s" % (headers, hsize, h[1], struct.unpack_from("<I", st)[0], h[4], time.time() - t0))
            continue
        if not headers:
            raise SystemExit("packet %d before a header" % i)
        if i == 0:
            p, sz = struct.unpack("<BI", r.read(5))
            r.read(sz)
            paths[p & 3] += sz
            xbytes += sz
        elif i == 1:
            r.read(1)
        elif i == 2:
            r.read(4)
        elif i == 3:
            r.read(REGS)
        else:
            raise SystemExit("unknown packet %d after %d bytes" % (i, r.total))
        n[i] += 1
        now = time.time()
        if now - tlast >= 5:
            dt = now - tlast
            print("%5.1f s: %.1f MB/s in, %.1f vsyncs/s, %.0f transfers/s (%.1f MB/s of data; per path %s), FIFO reads %d, regs %d" % (
                now - t0, (r.total - last["total"]) / 1e6 / dt, (n[1] - last["v"]) / dt, (n[0] - last["x"]) / dt,
                xbytes / 1e6 / dt, "/".join("%.1f" % (b / 1e6 / dt) for b in paths), n[2], n[3]))
            last = dict(total=r.total, v=n[1], x=n[0])
            paths = [0, 0, 0, 0]
            xbytes = 0
            tlast = now
except EOFError:
    print("the core closed the stream")
print("done: %.1f MB in %.1f s, %d headers, %d vsyncs, %d transfers, %d FIFO reads" % (r.total / 1e6, time.time() - t0, headers, n[1], n[0], n[2]))
