#!/usr/bin/env python3
"""ps6sx2 plan D: turn the GS bundle linked on its own (a PIE, gsplugin/link.sh) into /data/ps5-fg/tvgs-plugin.bin,
the file the in-game module (tvcard.inc tv_gsp_load) loads into g_gsp_area while the game runs.

usage: mkgsplugin.py <gsplugin.elf> <mod-pie-gsN.elf of the module build on the console> <out.bin> [area_bytes]

The plugin's undefined symbols are resolved against that exact module build (its build string goes into the header and
the module refuses a file made for another build):
  kind 0  area + val            the plugin's own addresses (RELATIVE, symbols it defines)
  kind 1  module + val          a symbol the module defines (its .symtab, locals included: the module is localized)
  kind 2  *(module + val) + add a symbol the module imports: its GOT slot, as the game resolved it
  kind 3  val                   an undefined weak symbol nobody has: 0
"""
import struct
import sys

WRAPPED = {"mmap", "munmap", "abort", "ps5vk_direct_mapping_create", "ps5vk_direct_mapping_create_device",
           "ps5vk_direct_mapping_destroy"}  # the module links with --wrap=<these>: the plugin gets __wrap_<name> too
API = ["ps2gs_open", "ps2gs_load_state", "ps2gs_transfer", "ps2gs_regs", "ps2gs_regs_bytes", "ps2gs_vsync",
       "ps2gs_readfifo", "ps2gs_frame", "ps2gs_open2", "ps2gs_close", "ps2gs_api_version"]
REQUIRED = 8  # the first eight must be there
R_64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 1, 6, 7, 8
PT_LOAD, PT_TLS = 1, 7


class Elf:
    def __init__(self, path):
        self.path = path
        self.b = open(path, "rb").read()
        b = self.b
        if b[:4] != b"\x7fELF" or b[4] != 2 or b[5] != 1:
            raise SystemExit("%s: not a 64-bit little-endian ELF" % path)
        (_, _, _, _, phoff, shoff, _, _, phentsize, phnum, shentsize, shnum, shstrndx) = struct.unpack_from(
            "<HHIQQQIHHHHHH", b, 16)
        self.ph = [struct.unpack_from("<IIQQQQQQ", b, phoff + i * phentsize) for i in range(phnum)]
        self.sh = [struct.unpack_from("<IIQQQQIIQQ", b, shoff + i * shentsize) for i in range(shnum)]
        stroff = self.sh[shstrndx][4]
        self.names = [self.cstr(stroff + h[0]) for h in self.sh]

    def cstr(self, off):
        return self.b[off:self.b.index(b"\0", off)].decode("utf-8", "replace")

    def sec(self, name):
        for i, n in enumerate(self.names):
            if n == name:
                return self.sh[i]
        return None

    def syms(self, name):
        sh = self.sec(name)
        if sh is None:
            return []
        stroff = self.sh[sh[6]][4]
        out = []
        for i in range(sh[5] // 24):
            st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", self.b, sh[4] + i * 24)
            out.append((self.cstr(stroff + st_name), st_value, st_size, st_info, st_other, st_shndx))
        return out

    def relas(self, name):
        sh = self.sec(name)
        if sh is None:
            return []
        return [struct.unpack_from("<QQq", self.b, sh[4] + i * 24) for i in range(sh[5] // 24)]

    def read_va(self, va, n):
        for (t, _, off, vaddr, _, filesz, _, _) in self.ph:
            if t == PT_LOAD and vaddr <= va and va + n <= vaddr + filesz:
                return self.b[off + va - vaddr: off + va - vaddr + n]
        raise SystemExit("%s: %#x is not file-backed" % (self.path, va))


def main():
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    args0 = [a for a in sys.argv[1:] if a != "-v"]
    plug, mod, out = Elf(args0[0]), Elf(args0[1]), args0[2]
    args = [a for a in sys.argv[1:] if a != "-v"]
    area = int(args[3], 0) if len(args) > 3 else 16 << 20
    loads = [p for p in plug.ph if p[0] == PT_LOAD]
    if any(p[0] == PT_TLS for p in plug.ph):
        raise SystemExit("the plugin has thread-local data: not supported")
    if min(p[3] for p in loads) != 0:
        raise SystemExit("the plugin does not start at 0")
    image_bytes = (max(p[3] + p[6] for p in loads) + 0x3fff) & ~0x3fff
    file_bytes = max(p[3] + p[5] for p in loads)
    if image_bytes > area:
        raise SystemExit("the plugin needs %d KiB, the area has %d KiB" % (image_bytes >> 10, area >> 10))
    img = bytearray(file_bytes)
    for (_, _, off, vaddr, _, filesz, _, _) in loads:
        img[vaddr:vaddr + filesz] = plug.b[off:off + filesz]

    # the module: what it defines (static symtab, locals too) and what it imports (GOT slots)
    mdef = {}
    for (n, v, _, info, _, shndx) in mod.syms(".symtab"):
        if n and shndx not in (0, 0xfff1) and (info & 0xf) in (0, 1, 2):  # NOTYPE OBJECT FUNC, not undefined/abs
            mdef.setdefault(n, set()).add((v, info >> 4))
    mimp = {}
    mdyn = mod.syms(".dynsym")
    for sec in (".rela.dyn", ".rela.plt"):
        for (off, info, add) in mod.relas(sec):
            t, si = info & 0xffffffff, info >> 32
            if t in (R_GLOB_DAT, R_JUMP_SLOT, R_64) and si and add == 0:
                mimp.setdefault(mdyn[si][0], off)
    anchor = mdef.get("tvgsp_anchor")
    bsym = mdef.get("g_tvgsp_build")
    if not anchor or len(anchor) != 1 or not bsym or len(bsym) != 1:
        raise SystemExit("the module build has no (unique) tvgsp_anchor / g_tvgsp_build: a module before tvgs8?")
    anchor_off = next(iter(anchor))[0]
    build = mod.read_va(next(iter(bsym))[0], 32)

    pdyn = plug.syms(".dynsym")
    rel = []
    counts = [0, 0, 0, 0]
    missing, ambiguous, how, clash = [], [], {}, set()
    for sec in (".rela.dyn", ".rela.plt"):
        for (off, info, add) in plug.relas(sec):
            t, si = info & 0xffffffff, info >> 32
            if t == R_RELATIVE:
                rel.append((off, add, 0, 0))
                counts[0] += 1
                continue
            if t not in (R_64, R_GLOB_DAT, R_JUMP_SLOT):
                raise SystemExit("relocation type %d at %#x: not supported" % (t, off))
            name, value, _, sinfo, _, shndx = pdyn[si]
            if shndx != 0:  # the plugin defines it
                rel.append((off, value + add, 0, 0))
                counts[0] += 1
                continue
            want = "__wrap_" + name if name in WRAPPED else name
            d = mdef.get(want)
            if d:
                vals = {v for (v, _) in d}
                glob = {v for (v, bind) in d if bind in (1, 2)}
                if len(vals) > 1 and len(glob) == 1:
                    vals = glob
                if len(vals) != 1:
                    ambiguous.append("%s (%d definitions)" % (want, len(vals)))
                    continue
                rel.append((off, next(iter(vals)) + add, 1, 0))
                counts[1] += 1
                how[name] = "module %s" % want
                if want in mimp and not {v for (v, bind) in d if bind in (1, 2)}:
                    clash.add(want)  # only a local definition, and the module imports the name too: which one did the link use?
                continue
            if want in mimp:
                rel.append((off, mimp[want], 2, add))
                counts[2] += 1
                how[name] = "module import"
                continue
            if (sinfo >> 4) == 2:  # weak
                rel.append((off, 0, 3, 0))
                counts[3] += 1
                how[name] = "weak, 0"
                continue
            missing.append(want)
    for c in sorted(clash):
        print("CHECK    %s: a local definition in the module AND a module import - the plugin takes the local one" % c)
    if missing or ambiguous:
        for m in sorted(set(missing)):
            print("MISSING  ", m)
        for a in sorted(set(ambiguous)):
            print("AMBIGUOUS", a)
        raise SystemExit("not resolved: %d missing, %d ambiguous" % (len(set(missing)), len(set(ambiguous))))

    ctors = plug.sec(".ctors")
    ia = plug.sec(".init_array")
    if ia is not None and ia[5]:
        raise SystemExit("the plugin has .init_array (%d bytes): the loader runs .ctors only" % ia[5])
    ctors_off, ctors_n = (ctors[3], ctors[5] // 8) if ctors is not None else (0, 0)
    api = []
    for n in API:
        v = [s[1] for s in pdyn if s[0] == n and s[5] != 0]
        api.append(v[0] if v else 0)
    if not all(api[:REQUIRED]):
        raise SystemExit("entry points missing: %s" % ", ".join(n for n, v in zip(API, api) if not v))

    hdr = struct.pack("<8sIIQQQ32sQII11Q", b"TVGSP01\0", 176, len(rel), image_bytes, file_bytes, anchor_off, build,
                      ctors_off, ctors_n, 0, *api)
    assert len(hdr) == 176
    blob = bytearray(hdr) + img
    for (off, val, kind, add) in rel:
        blob += struct.pack("<QQqII", off, val & 0xffffffffffffffff, add, kind, 0)
    open(out, "wb").write(blob)
    print("plugin %s: image %d KiB (file part %d KiB), %d relocations (own %d, module %d, module imports %d, weak 0 %d), "
          "%d constructors, module build '%s', anchor %#x -> %s (%d bytes)" % (
              sys.argv[1], image_bytes >> 10, file_bytes >> 10, len(rel), counts[0], counts[1], counts[2], counts[3],
              ctors_n, build.split(b"\0")[0].decode(), anchor_off, out, len(blob)))
    if "-v" in sys.argv:
        for n in sorted(how):
            print("  %-40s %s" % (n, how[n]))


if __name__ == "__main__":
    main()
