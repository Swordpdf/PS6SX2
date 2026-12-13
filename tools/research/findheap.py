"""Big stride-32 V# buffers (descriptor heaps) referenced by a dump's tables: python -I findheap.py <dump.bin>"""
import os
import sys, struct, collections
sys.path.insert(0, os.path.join(os.environ.get("PS5_MVFG", "."), "native", "tools"))  # ps5-mvfg's ps5 helpers
from dcb_probe_decode import records
cnt = collections.Counter()
for k, i, a, b in records(open(sys.argv[1], "rb").read()):
    if k not in (2, 8):
        continue
    for o in range(0, len(b) - 15, 4):
        w0, w1, w2, w3 = struct.unpack_from("<4I", b, o)
        base = w0 | ((w1 & 0xffff) << 32)
        stride = (w1 >> 16) & 0x3fff
        if stride in (16, 32) and w2 * stride >= (1 << 20) and (w3 >> 30) == 0 and 0x1000000000 <= base < 0x20000000000:
            cnt[(base, stride, w2)] += 1
for (base, stride, n), c in cnt.most_common(15):
    print("%#x stride %d records %d (%.2f MiB) seen %d" % (base, stride, n, n * stride / 1048576, c))
