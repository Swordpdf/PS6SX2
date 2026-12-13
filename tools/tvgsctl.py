#!/usr/bin/env python3
"""ps6sx2 plan D: drive the GS inside the game (module tvgs8+) without restarting the game.

  tvgsctl.py <ip> plugin <tvgs-plugin.bin>   upload the plugin (used at the next GS open)
  tvgsctl.py <ip> noplugin                   remove it (the next open uses the GS linked into the module)
  tvgsctl.py <ip> opts "<k=v k=v ...>"       options for the next GS open (renderer=hw|sw, blend=.., see ps2gs_api.cpp);
                                              opts "" removes the file (defaults)
  tvgsctl.py <ip> off | on                   the tvgs switch: off closes the GS, on opens it again (plugin/options re-read)
  tvgsctl.py <ip> reopen                     off, wait for "GS closed" (or 15 s), on
  tvgsctl.py <ip> dump <out.png>             one shown frame (640 x 448) -> PNG
  tvgsctl.py <ip> log [n]                    the last n tvgs/tvgsp lines of the worker log
  tvgsctl.py <ip> err [n]                    the last n lines of the driver's stderr/stdout (tvgs10+: tv-stderr.txt)
  tvgsctl.py <ip> stack <mod-pie.elf> <gsplugin.elf> [out.bin]
                                             the stuck GS thread's stack (tvgs10 watchdog) with code addresses named
"""
import ftplib
import io
import struct
import sys
import time
import zlib

PORT = 2121
SW = "/data/ps5-fg/switches/tvgs"
DUMP_SW = "/data/ps5-fg/switches/tvdump"
PLUGIN = "/data/ps5-fg/tvgs-plugin.bin"
OPTS = "/data/ps5-fg/tvgs-opts.txt"
LOG = "/data/ps5-fg/logs/ps5-worker.txt"
FRAME = "/data/ps5-fg/logs/tvgs-frame.rgba"
ERRF = "/data/ps5-fg/logs/tv-stderr.txt"
STACKF = "/data/ps5-fg/logs/tvgs-stuck-stack.bin"
CALLS = ["nothing", "transfer", "vsync", "frame", "load_state", "open", "close", "regs", "readfifo", "regs_bytes"]
W, H = 640, 448


def ftp(ip):
    f = ftplib.FTP()
    f.connect(ip, PORT, timeout=20)
    f.login()
    f.set_pasv(True)
    return f


def get(f, path):
    b = io.BytesIO()
    f.retrbinary("RETR " + path, b.write)
    return b.getvalue()


def put(f, path, data):
    f.storbinary("STOR " + path, io.BytesIO(data))


def delete(f, path):
    try:
        f.delete(path)
    except ftplib.all_errors:
        pass  # this FTP server answers DELE with 226; a missing file is fine too


def log_lines(f):
    try:
        return get(f, LOG).decode("utf-8", "replace").splitlines()
    except ftplib.all_errors:
        return []


def wait_log(f, start, words, secs):
    """the first worker-log line after line `start` holding one of `words`, else None after `secs`"""
    t = time.time() + secs
    while time.time() < t:
        lines = log_lines(f)
        for l in lines[start:]:
            if any(w in l for w in words):
                return l
        time.sleep(1.0)
    return None


def png(path, rgba, w, h):
    raw = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                           chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def elf_funcs(path):
    """(sorted [(value, size, name)] of STT_FUNC symbols, value of tvgsp_anchor or None) from an ELF's .symtab"""
    d = open(path, "rb").read()
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", d, 0x3a)
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize) for i in range(shnum)]
    out, anchor = [], None
    for sh in secs:
        if sh[1] != 2:  # SHT_SYMTAB
            continue
        stro = secs[sh[6]][4]
        for k in range(sh[5] // 24):
            nm, info, _, _, val, size = struct.unpack_from("<IBBHQQ", d, sh[4] + k * 24)
            e = d.index(b"\0", stro + nm)
            name = d[stro + nm:e].decode("ascii", "replace")
            if name == "tvgsp_anchor":
                anchor = val
            if info & 0xf == 2 and val:
                out.append((val, size, name))
    out.sort()
    return out, anchor


def name_of(funcs, off):
    import bisect
    i = bisect.bisect_right(funcs, (off, 1 << 62, "")) - 1
    if i < 0:
        return None
    v, sz, n = funcs[i]
    if off - v > max(sz, 1) + 64:
        return None
    return "%s+%#x" % (n, off - v)


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    ip, cmd, rest = sys.argv[1], sys.argv[2], sys.argv[3:]
    f = ftp(ip)
    if cmd == "plugin":
        data = open(rest[0], "rb").read()
        put(f, PLUGIN + ".tmp", data)
        delete(f, PLUGIN)
        f.rename(PLUGIN + ".tmp", PLUGIN)
        print("plugin %s (%d bytes) in place: used at the next GS open (reopen)" % (rest[0], len(data)))
    elif cmd == "noplugin":
        delete(f, PLUGIN)
        print("plugin removed")
    elif cmd == "opts":
        text = " ".join(rest).strip()
        if text:
            put(f, OPTS, text.encode() + b"\n")
            print("options for the next GS open: %s" % text)
        else:
            delete(f, OPTS)
            print("options removed (defaults)")
    elif cmd == "off":
        delete(f, SW)
        print("tvgs off")
    elif cmd == "on":
        put(f, SW, b"1\n")
        print("tvgs on")
    elif cmd == "reopen":
        start = len(log_lines(f))
        delete(f, SW)
        l = wait_log(f, start, ["GS closed", "switched off after the GS gave up"], 15)
        print(l.strip() if l else "(no 'GS closed' line in 15 s - the GS may not have been open)")
        start = len(log_lines(f))
        put(f, SW, b"1\n")
        l = wait_log(f, start, ["GS open ->", "NOT loaded", "cannot start again", "did not open"], 60)
        for x in log_lines(f)[start:]:
            if "tvgs" in x:
                print(x.strip()[:300])
        if not l:
            print("(no open line in 60 s)")
    elif cmd == "dump":
        start = len(log_lines(f))
        put(f, DUMP_SW, b"1\n")
        l = wait_log(f, start, ["written to /data/ps5-fg/logs/tvgs-frame.rgba"], 20)
        if not l:
            delete(f, DUMP_SW)
            raise SystemExit("no frame written in 20 s (is the GS drawing?)")
        data = get(f, FRAME)
        if len(data) != W * H * 4:
            raise SystemExit("frame file has %d bytes, not %d" % (len(data), W * H * 4))
        png(rest[0], data, W, H)
        print("%s -> %s" % (l.strip(), rest[0]))
    elif cmd == "err":
        n = int(rest[0]) if rest else 40
        try:
            lines = get(f, ERRF).decode("utf-8", "replace").splitlines()
        except ftplib.all_errors as e:
            raise SystemExit("no %s (%s)" % (ERRF, e))
        print("%s: %d lines" % (ERRF, len(lines)))
        for l in lines[-n:]:
            print(l[:400])
    elif cmd == "stack":
        data = get(f, STACKF)
        if rest[2:]:
            open(rest[2], "wb").write(data)
        magic, anchor, area, gen, sp, lo, n, what = struct.unpack_from("<8Q", data, 0)
        if magic != 0x314b545347535654:
            raise SystemExit("not a stuck-stack file")
        mod, mod_anchor = elf_funcs(rest[0])
        plug, _ = elf_funcs(rest[1])
        if mod_anchor is None:
            raise SystemExit("no tvgsp_anchor in %s" % rest[0])
        base = anchor - mod_anchor
        print("stuck in %s, plugin #%d at %#x, module base %#x, sp %#x, %d bytes from %#x" %
              (CALLS[what] if what < len(CALLS) else what, gen, area, base, sp, n, lo))
        body = data[64:64 + n]
        for q in range(len(body) // 8 - 1, -1, -1):
            addr = lo + q * 8
            if addr >= sp:
                continue
            v, = struct.unpack_from("<Q", body, q * 8)
            nm = None
            if area <= v < area + (12 << 20):
                nm = name_of(plug, v - area)
                nm = nm and "plugin " + nm
            elif base <= v < base + (128 << 20):
                nm = name_of(mod, v - base)
                nm = nm and "module " + nm
            if nm:
                print("  sp-%#06x  %#x  %s" % (sp - addr, v, nm))
    elif cmd == "log":
        n = int(rest[0]) if rest else 20
        lines = [l for l in log_lines(f) if "tvgs" in l or "tvgsp" in l or "tv mode" in l]
        for l in lines[-n:]:
            print(l[:400])
    else:
        raise SystemExit(__doc__)
    f.quit()


if __name__ == "__main__":
    main()
