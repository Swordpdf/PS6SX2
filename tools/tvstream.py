"""ps6sx2 step 4a: send 640x448 RGBA8 frames to the in-game console (the module's tvcard frame thread, port 9130).

python -I tvstream.py <host> [--fps 30] [--seconds 60] [--listen] (pattern | testsrc | video <file>)
  pattern        : a numpy animation (colour bars sliding, a bouncing box, a frame counter bar)
  testsrc        : ffmpeg's testsrc2 (moving pattern with a frame counter and clock)
  video <file>   : any video ffmpeg reads, scaled to 640x448 (sound ignored)
--listen: wait for the module to connect out (put "<this PC's ip> 9130" in /data/ps5-fg/tvsrc.txt) instead of
          connecting to <host>:9130.
A frame = 16-byte header ("TVF1", u16 640, u16 448, u32 sequence, u32 1146880) + the RGBA8 rows."""
import shutil, socket, struct, subprocess, sys, time

import numpy as np

W, H, BYTES = 640, 448, 640 * 448 * 4
args = sys.argv[1:]
host = args.pop(0)
fps, seconds, listen = 30.0, 60.0, False
while args and args[0].startswith("--"):
    a = args.pop(0)
    if a == "--fps":
        fps = float(args.pop(0))
    elif a == "--seconds":
        seconds = float(args.pop(0))
    elif a == "--listen":
        listen = True
mode = args.pop(0) if args else "pattern"


def frames_pattern():
    x = np.arange(W)
    bars = np.array([[255, 255, 255], [255, 255, 0], [0, 255, 255], [0, 255, 0],
                     [255, 0, 255], [255, 0, 0], [0, 0, 255], [0, 0, 0]], np.uint8)
    n = 0
    while True:
        img = np.zeros((H, W, 4), np.uint8)
        img[..., 3] = 255
        idx = ((x + n * 4) // 80) % 8
        img[:300, :, :3] = bars[idx][None, :, :]
        bx = int((W - 80) * (0.5 + 0.5 * np.sin(n / 20.0)))
        by = 310 + int(40 * (0.5 + 0.5 * np.sin(n / 7.0)))
        img[300:H, :, :3] = 24
        img[by:by + 60, bx:bx + 80, :3] = (255, 128, 0)
        w = (n % 60) * W // 60
        img[H - 16:H, :w, :3] = 255
        yield img.tobytes()
        n += 1


def frames_ffmpeg(src):
    ff = shutil.which("ffmpeg")
    if not ff:
        sys.exit("ffmpeg not found")
    cmd = [ff, "-loglevel", "error"]
    if src == "testsrc":
        cmd += ["-f", "lavfi", "-i", "testsrc2=size=%dx%d:rate=%g" % (W, H, fps)]
    else:
        cmd += ["-i", src]
    cmd += ["-vf", "scale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,fps=%g" % (W, H, W, H, fps),
            "-f", "rawvideo", "-pix_fmt", "rgba", "-"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    while True:
        b = p.stdout.read(BYTES)
        if len(b) < BYTES:
            return
        yield b


if mode == "pattern":
    src = frames_pattern()
elif mode == "testsrc":
    src = frames_ffmpeg("testsrc")
elif mode == "video":
    src = frames_ffmpeg(args.pop(0))
else:
    sys.exit(__doc__)

if listen:
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("0.0.0.0", 9130))
    ls.listen(1)
    print("waiting for the module on port 9130 ...")
    s, peer = ls.accept()
    print("module connected from", peer[0])
else:
    s = socket.create_connection((host, 9130), timeout=10)
    print("connected to %s:9130" % host)
s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)
s.settimeout(10)
t0 = time.perf_counter()
t_next, t_last, n_last = t0, t0, 0
seq = 0
try:
    for frame in src:
        now = time.perf_counter()
        if now - t0 > seconds:
            break
        if now < t_next:
            time.sleep(t_next - now)
        t_next = max(t_next + 1.0 / fps, time.perf_counter() - 0.5)
        s.sendall(struct.pack("<IHHII", 0x31465654, W, H, seq, BYTES) + frame)
        seq += 1
        now = time.perf_counter()
        if now - t_last >= 5:
            print("%5.1f s: %d frames, %.1f/s, %.1f MB/s" % (now - t0, seq, (seq - n_last) / (now - t_last),
                                                           (seq - n_last) * (BYTES + 16) / (now - t_last) / 1e6))
            t_last, n_last = now, seq
except OSError as e:
    print("send stopped:", e)
s.close()
el = time.perf_counter() - t0
print("sent %d frames in %.1f s (%.1f/s)" % (seq, el, seq / el if el else 0))
