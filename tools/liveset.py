import ftplib, io, sys
f = ftplib.FTP(); f.connect(sys.argv[1], 2121, timeout=15); f.login(); f.set_pasv(True)
f.storbinary("STOR /data/ps6core/live.txt", io.BytesIO(("\n".join(sys.argv[2:]) + "\n").encode())); f.quit()
print("live:", " ".join(sys.argv[2:]))
