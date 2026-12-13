def tbpp(f):
    if 1 <= f <= 6 or f == 128: return 1
    if 7 <= f <= 19 or f == 129 or 132 <= f <= 136: return 2
    if 20 <= f <= 61 or f in (130, 131, 139): return 4
    if 62 <= f <= 71: return 8
    if 72 <= f <= 74: return 12
    if 75 <= f <= 77: return 16
    return 4
CBB = {1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 4, 7: 4, 8: 4, 9: 4, 10: 4, 11: 8, 12: 8, 13: 12, 14: 16, 16: 2, 17: 2, 18: 2, 19: 2, 20: 4}
def blk(sw, bpp):
    if sw == 0: return 1, 1, 1
    size = 256 if sw <= 3 else (4096 if sw <= 11 else 65536)
    el = size // bpp
    lg = el.bit_length() - 1
    bw = 1 << ((lg + 1) // 2); bh = el // bw
    return bw, bh, size
def span(w, h, sw, bpp):
    bw, bh, size = blk(sw, bpp)
    return (-(-w // bw) * bw) * (-(-h // bh) * bh) * bpp
def load(binp, minpx=64 * 64):
    tables, calls, links, udmem, recs = {}, {}, [], {}, []
    for kind, index, addr, b in records(open(binp, "rb").read()):
        recs.append((kind, index, addr, b))
        if kind == 2: tables[addr] = b
        elif kind == 3: calls[addr] = words(b)
        elif kind == 7: links.append((index >> 16, index & 0xffff, addr, words(b)))
        elif kind == 8: udmem[addr] = b
    wk = Walker(tables, calls, True, 0, 0)
    wk.events = D.Snaps(wk)
    for kk, li, ad, w in sorted(links):
        if kk == 0: wk.walk(w, ad, f"k{kk}.{li}")
    evs, snaps = list(wk.events), wk.events.snaps
    imgs = {}
    def add(base, w, h, sw, bpp, what, i, wr):
        if w * h < minpx: return
        key = (base, w, h, sw, bpp)
        r = imgs.setdefault(key, {"what": what, "first": i, "last": i, "w": 0, "r": 0, "progs": collections.Counter()})
        r["last"] = i; r["w" if wr else "r"] += 1; r["progs"][evs[i][7]] += 1
    for i, (ev, (cbs, u)) in enumerate(zip(evs, snaps)):
        for b, w, h, sw, wh in cbs:
            f = int(wh.split(" fmt ")[1])
            bpp = (2 if f == 1 else 4) if wh.startswith("depth") else CBB.get(f, 4)
            add(b, w, h, sw, bpp, wh, i, True)
        for q in D.ud_ptrs(u):
            bb = udmem.get(q)
            if bb is None: continue
            for b, w, h, sw, wh, off in D.tsharps(bb):
                add(b, w, h, sw, tbpp(int(wh.split(" fmt ")[1])), wh, i, False)
    items = sorted(((k[0], k[0] + span(k[1], k[2], k[3], k[4]), k, v) for k, v in imgs.items()))
    return {"evs": evs, "snaps": snaps, "udmem": udmem, "recs": recs, "items": items}
