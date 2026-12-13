"""corerun.py <host> <elf> <tag> <seconds> [opt=value ...]: write /data/ps6core/seconds.txt and opts.txt (none = removed),
run the core payload, print its settings/load/end lines and save the report as pro2/<tag>-report.txt."""
import ftplib, io, subprocess, sys
H, ELF, TAG, SECS = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
opts = sys.argv[5:]
f = ftplib.FTP(); f.connect(H, 2121, timeout=15); f.login(); f.set_pasv(True)
f.storbinary("STOR /data/ps6core/seconds.txt", io.BytesIO(SECS.encode() + b"\n"))
if opts:
    f.storbinary("STOR /data/ps6core/opts.txt", io.BytesIO(("\n".join(opts) + "\n").encode()))
else:
    try:
        f.delete("/data/ps6core/opts.txt")
    except ftplib.all_errors:
        pass
f.quit()
out = subprocess.run([sys.executable, "-I", "tools/runprobe.py", H, ELF, "pro2/%s-report.txt" % TAG], capture_output=True, text=True).stdout
for l in out.splitlines():
    if any(k in l for k in ("settings:", "load:", "frameskip", "Initialize", "ending", ": done", "thread new", "thread main", "(no output", "closed")):
        print(l)
