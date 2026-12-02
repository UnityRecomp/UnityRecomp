"""Function table of an Android ARM64 shared object, from .eh_frame_hdr and
the FDEs it indexes: start, size and LSDA (exception table) of every
function that has unwind info, which on Android NDK builds is all of them.

usage: python -I elf_functions.py libil2cpp.so out.json

Output: {"sections": {name: [start, end]}, "functions": [{"addr", "size",
"lsda", "sec"}]} with addresses as image offsets (the .so is linked at 0).
"""
import json, struct, sys
from elftools.elf.elffile import ELFFile

DW_EH_PE_absptr, DW_EH_PE_omit = 0x00, 0xFF


class Image:
    def __init__(self, path):
        self.f = open(path, "rb")
        self.elf = ELFFile(self.f)
        self.raw = open(path, "rb").read()
        self.loads = [(s["p_vaddr"], s["p_filesz"], s["p_offset"])
                      for s in self.elf.iter_segments() if s["p_type"] == "PT_LOAD"]
        self.sections = {s.name: (s["sh_addr"], s["sh_addr"] + s["sh_size"])
                         for s in self.elf.iter_sections() if s["sh_addr"]}

    def off(self, va):
        for v, sz, o in self.loads:
            if v <= va < v + sz:
                return o + va - v
        raise ValueError("va %#x not file backed" % va)

    def read(self, va, n):
        o = self.off(va)
        return self.raw[o:o + n]

    def u8(self, va): return self.raw[self.off(va)]
    def u32(self, va): return struct.unpack_from("<I", self.raw, self.off(va))[0]
    def s32(self, va): return struct.unpack_from("<i", self.raw, self.off(va))[0]
    def u64(self, va): return struct.unpack_from("<Q", self.raw, self.off(va))[0]

    def uleb(self, va):
        r = sh = 0
        while True:
            b = self.u8(va)
            va += 1
            r |= (b & 0x7F) << sh
            sh += 7
            if not b & 0x80:
                return r, va

    def sleb(self, va):
        r = sh = 0
        while True:
            b = self.u8(va)
            va += 1
            r |= (b & 0x7F) << sh
            sh += 7
            if not b & 0x80:
                if b & 0x40:
                    r -= 1 << sh
                return r, va

    def encoded(self, va, enc):
        """Reads a DW_EH_PE-encoded value at va; returns (value, next_va)."""
        if enc == DW_EH_PE_omit:
            return None, va
        fmt = enc & 0x0F
        app = enc & 0x70
        if fmt == 0x00:
            v, n = self.u64(va), va + 8
        elif fmt == 0x01:
            v, n = self.uleb(va)
        elif fmt == 0x02:
            v, n = struct.unpack("<H", self.read(va, 2))[0], va + 2
        elif fmt == 0x03:
            v, n = self.u32(va), va + 4
        elif fmt == 0x04:
            v, n = self.u64(va), va + 8
        elif fmt == 0x09:
            v, n = self.sleb(va)
        elif fmt == 0x0A:
            v, n = struct.unpack("<h", self.read(va, 2))[0], va + 2
        elif fmt == 0x0B:
            v, n = self.s32(va), va + 4
        elif fmt == 0x0C:
            v, n = struct.unpack("<q", self.read(va, 8))[0], va + 8
        else:
            raise ValueError("encoding %#x" % enc)
        if app == 0x10:  # pcrel
            v += va
        elif app not in (0x00,):
            raise ValueError("application %#x" % enc)
        return v & 0xFFFFFFFFFFFFFFFF, n


def parse_cie(img, va, cache):
    if va in cache:
        return cache[va]
    length = img.u32(va)
    p = va + 4
    if length == 0xFFFFFFFF:
        raise ValueError("64-bit CIE")
    p += 4  # CIE id
    version = img.u8(p)
    p += 1
    aug = b""
    while img.u8(p):
        aug += bytes([img.u8(p)])
        p += 1
    p += 1
    _, p = img.uleb(p)  # code align
    _, p = img.sleb(p)  # data align
    if version == 1:
        p += 1
    else:
        _, p = img.uleb(p)
    info = {"fde_enc": 0, "lsda_enc": DW_EH_PE_omit, "aug_z": False}
    if aug.startswith(b"z"):
        info["aug_z"] = True
        _, p = img.uleb(p)
        for ch in aug[1:]:
            c = chr(ch)
            if c == "R":
                info["fde_enc"] = img.u8(p)
                p += 1
            elif c == "L":
                info["lsda_enc"] = img.u8(p)
                p += 1
            elif c == "P":
                enc = img.u8(p)
                p += 1
                _, p = img.encoded(p, enc)
            elif c in "SB":
                pass
            else:
                raise ValueError("augmentation " + aug.decode())
    cache[va] = info
    return info


def functions(img):
    hdr_start, _ = img.sections[".eh_frame_hdr"]
    version = img.u8(hdr_start)
    eh_ptr_enc, fde_count_enc, table_enc = (img.u8(hdr_start + 1), img.u8(hdr_start + 2), img.u8(hdr_start + 3))
    p = hdr_start + 4
    _, p = img.encoded(p, eh_ptr_enc)
    count, p = img.encoded(p, fde_count_enc)
    if table_enc != 0x3B:  # datarel | sdata4
        raise ValueError("unexpected table encoding %#x" % table_enc)
    cies = {}
    out = []
    for i in range(count):
        e = p + 8 * i
        loc = (hdr_start + img.s32(e)) & 0xFFFFFFFFFFFFFFFF
        fde = (hdr_start + img.s32(e + 4)) & 0xFFFFFFFFFFFFFFFF
        cie_ptr = fde + 4 - img.u32(fde + 4)
        cie = parse_cie(img, cie_ptr, cies)
        q = fde + 8
        start, q = img.encoded(q, cie["fde_enc"])
        size, q = img.encoded(q, cie["fde_enc"] & 0x0F)
        lsda = None
        if cie["aug_z"]:
            alen, q = img.uleb(q)
            if cie["lsda_enc"] != DW_EH_PE_omit and alen:
                lsda, _ = img.encoded(q, cie["lsda_enc"])
                lsda = lsda or None
        if start != loc:
            raise ValueError("hdr/FDE mismatch at %#x" % loc)
        out.append({"addr": start, "size": size, "lsda": lsda})
    return out


def main():
    path, out_path = sys.argv[1], sys.argv[2]
    img = Image(path)
    funcs = functions(img)
    for f in funcs:
        f["sec"] = next((n for n, (a, b) in img.sections.items()
                         if a <= f["addr"] < b and n in ("il2cpp", ".text", ".plt")), "?")
    from collections import Counter
    c = Counter(f["sec"] for f in funcs)
    lsda = Counter(f["sec"] for f in funcs if f["lsda"])
    print("functions:", len(funcs), dict(c), "with LSDA:", dict(lsda))
    if "il2cpp" not in img.sections:
        print("WARNING: no separate il2cpp section.")
        print("Saving function inventory for analysis only.")
        with open(out_path, "w", encoding="utf-8") as fp:
            json.dump({"sections": img.sections, "functions": funcs,
                       "il2cpp_gaps": None}, fp)
        return
    g0, g1 = img.sections["il2cpp"]
    gen = sorted((f for f in funcs if f["sec"] == "il2cpp"), key=lambda f: f["addr"])
    covered = sum(f["size"] for f in gen)
    gaps = []
    prev = g0
    for f in gen:
        if f["addr"] > prev:
            gaps.append((prev, f["addr"]))
        prev = max(prev, f["addr"] + f["size"])
    if prev < g1:
        gaps.append((prev, g1))
    gap_bytes = sum(b - a for a, b in gaps)
    print("il2cpp section: %d bytes, covered by FDEs: %d, gaps: %d (%d bytes)" % (g1 - g0, covered, len(gaps), gap_bytes))
    json.dump({"sections": img.sections, "functions": funcs, "il2cpp_gaps": gaps}, open(out_path, "w"))


if __name__ == "__main__":
    main()
