import ftplib, io, time, sys
host, out = sys.argv[1], sys.argv[2]
f = ftplib.FTP(); f.connect(host, 2121, timeout=15); f.login(); f.set_pasv(True)
f.storbinary("STOR /data/ps6core/trace.txt", io.BytesIO(b"1\n")); f.quit()
time.sleep(10)
f = ftplib.FTP(); f.connect(host, 2121, timeout=15); f.login(); f.set_pasv(True)
b = io.BytesIO(); f.retrbinary("RETR /data/ps6core/trace-out.txt", b.write); f.quit()
t = b.getvalue().decode("utf-8", "replace"); open(out, "w").write(t)
L = t.splitlines(); print(len(L))
import collections
c = collections.Counter((l.split(" rw ")[1][0], l.split("draws ")[1].split(" ")[0], l.split("into shown ")[1].split(" ")[0]) for l in L if " rw " in l)
print("rw, draws, into shown -> vsyncs:", c.most_common(12))
