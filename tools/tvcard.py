"""ps6sx2 step 3 helper: python -I tvcard.py <host> on|off|log [card.rgba]
on  : (optional) upload card.rgba to /data/ps5-fg/tvcard.rgba, then create the switch /data/ps5-fg/switches/tvcard
off : remove the switch (the module puts the game's words back) and the picture file
log : the worker log's tvcard lines"""
import ftplib, io, sys
H, CMD = sys.argv[1], sys.argv[2]
f = ftplib.FTP(); f.connect(H, 2121, timeout=30); f.login(); f.set_pasv(True)
def rm(p):
    try:
        f.delete(p)
    except ftplib.all_errors:
        pass
if CMD == "on":
    if len(sys.argv) > 3:
        f.storbinary("STOR /data/ps5-fg/tvcard.rgba", io.BytesIO(open(sys.argv[3], "rb").read()))
    f.storbinary("STOR /data/ps5-fg/switches/tvcard", io.BytesIO(b"1\n"))
    print("switch on")
elif CMD == "off":
    rm("/data/ps5-fg/switches/tvcard"); rm("/data/ps5-fg/tvcard.rgba"); print("switch off")
b = io.BytesIO(); f.retrbinary("RETR /data/ps5-fg/logs/ps5-worker.txt", b.write); f.quit()
for l in b.getvalue().decode("utf-8", "replace").splitlines():
    if "tvcard" in l:
        print(l)
