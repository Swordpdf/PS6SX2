"""ftpping.py <host> <seconds>: the console's system side responsiveness while a test runs - one FTP connect + LIST
every 2 s, prints the time it took (or the error). Read-only."""
import ftplib, sys, time
H, S = sys.argv[1], float(sys.argv[2])
t0 = time.time()
while time.time() - t0 < S:
    a = time.time()
    try:
        f = ftplib.FTP(); f.connect(H, 2121, timeout=10); f.login(); f.set_pasv(True); L = []; f.retrlines("LIST /data/ps6core", L.append); f.quit()
        r = "%4.0f ms" % ((time.time() - a) * 1000)
    except Exception as e:
        r = "FAIL %s after %.1f s" % (type(e).__name__, time.time() - a)
    print(time.strftime("%H:%M:%S"), r, flush=True)
    time.sleep(max(0.0, 2.0 - (time.time() - a)))
