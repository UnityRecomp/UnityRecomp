"""Exception tables of an Android ARM64 shared object, for the recompiler:
the GCC LSDA of every function (located through its FDE, see
elf_functions.py), turned into protected call ranges with landing pads.
Adapted from GoSRecomp's lsda.py (Mach-O compact unwind) for ELF.

usage: python -I lsda_elf.py GAME.so functions.json out.json [--section il2cpp] [--module-rtti] [--null-types]

Output: {"functions": {"<func addr>": [{"start", "end", "landing_pad",
          "catches": [{"selector", "type"}], "cleanup": bool}]},
         "types": {"<typeinfo addr>": count}, "type_names": {...}}
Type entries are typeinfo addresses in the image (0 = catch(...)).
"""
import collections, json, os, struct, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from elf_functions import Image


def main():
    so, table_path, out_path = sys.argv[1:4]
    only = sys.argv[sys.argv.index("--section") + 1] if "--section" in sys.argv else None
    module_rtti = "--module-rtti" in sys.argv
    # --null-types (dur.bat native): decode a zero type entry as catch(...).
    # Without it a pc-relative zero entry reads as the entry's own address
    # (an unknown type that never matches), as the libil2cpp tables of the
    # existing games were generated; see PROGRESSO.md.
    null_types = "--null-types" in sys.argv
    img = Image(so)
    e = img.elf
    # pointer-sized slots filled by relocations (the typeinfo table entries
    # are indirect: they point at GOT slots)
    slot_value, slot_symbol = {}, {}
    dynsym = e.get_section_by_name(".dynsym")
    for s in e.iter_sections():
        if s.name in (".rela.dyn",):
            for r in s.iter_relocations():
                t = r["r_info_type"]
                if t == 1027:
                    slot_value[r["r_offset"]] = r["r_addend"]
                elif t in (257, 1025):
                    sym = dynsym.get_symbol(r["r_info_sym"])
                    slot_symbol[r["r_offset"]] = sym.name
                    if sym["st_shndx"] != "SHN_UNDEF":
                        slot_value[r["r_offset"]] = sym["st_value"] + r["r_addend"]
    names_by_addr = {s["st_value"]: s.name for s in dynsym.iter_symbols() if s["st_value"]}

    def uleb(va):
        return img.uleb(va)

    def sleb(va):
        return img.sleb(va)

    def read_encoded(enc, va):
        if enc == 0xFF:
            return 0, va
        fmt = enc & 0x0F
        if fmt == 0x01:
            v, n = uleb(va)
        elif fmt == 0x0B:
            v, n = img.s32(va), va + 4
        elif fmt == 0x03:
            v, n = img.u32(va), va + 4
        elif fmt in (0x00, 0x04, 0x0C):
            v, n = img.u64(va), va + 8
            if fmt == 0x0C and v >= 1 << 63:
                v -= 1 << 64
        else:
            raise ValueError("encoding %#x" % enc)
        if v == 0 and null_types:
            # a null pointer (catch(...)) is stored as 0 whatever the encoding:
            # unwind-pe.h adds the pc-relative base only to nonzero values
            return 0, n
        if enc & 0x70 == 0x10:
            v = (v + va) & 0xFFFFFFFFFFFFFFFF
        if enc & 0x80:  # indirect: v is the address of a pointer slot
            v = slot_value.get(v, ("sym", slot_symbol.get(v, "?%x" % v)))
        return v, n

    funcs = json.load(open(table_path))["functions"]
    out = {}
    type_counts = collections.Counter()
    type_names = {}
    for f in funcs:
        if not f.get("lsda") or (only and f["sec"] != only):
            continue
        func = f["addr"]
        p = f["lsda"]
        lp_enc = img.u8(p)
        p += 1
        lp_start = func
        if lp_enc != 0xFF:
            lp_start, p = read_encoded(lp_enc, p)
        tt_enc = img.u8(p)
        p += 1
        tt_base = None
        if tt_enc != 0xFF:
            off, q = uleb(p)
            tt_base = q + off
            p = q
        cs_enc = img.u8(p)
        p += 1
        cs_len, p = uleb(p)
        cs_end = p + cs_len
        action_base = cs_end
        sites = []
        while p < cs_end:
            start, p = read_encoded(cs_enc & 0x0F, p)
            length, p = read_encoded(cs_enc & 0x0F, p)
            lp, p = read_encoded(cs_enc & 0x0F, p)
            action, p = uleb(p)
            if not lp:
                continue
            catches, cleanup = [], False
            if action == 0:
                cleanup = True
            else:
                a = action_base + action - 1
                while True:
                    filt, nxt = sleb(a)
                    disp, _ = sleb(nxt)
                    if filt == 0:
                        cleanup = True
                    elif filt > 0:
                        size = {0x03: 4, 0x0B: 4, 0x00: 8, 0x04: 8, 0x0C: 8}[tt_enc & 0x0F]
                        type_entry = tt_base - filt * size
                        tinfo, _ = read_encoded(tt_enc, type_entry)
                        encoded, _ = read_encoded(tt_enc & 0x0f, type_entry)
                        rtti = None
                        if encoded:
                            address, _ = read_encoded(tt_enc & 0x7f, type_entry)
                            rtti = dict(address=address, indirect=bool(tt_enc & 0x80))
                        elif module_rtti:
                            tinfo = 0
                        if isinstance(tinfo, tuple):
                            name = tinfo[1]
                            tinfo = 0xFFFF0000 + (hash(name) & 0xFFFF)  # imported typeinfo: keep distinct
                            type_names[tinfo] = name
                        elif tinfo in names_by_addr:
                            type_names[tinfo] = names_by_addr[tinfo]
                        catches.append({"selector": filt, "type": tinfo, "rtti": rtti})
                        type_counts[tinfo] += 1
                    if disp == 0:
                        break
                    a = nxt + disp
            sites.append({"start": func + start, "end": func + start + length, "landing_pad": lp_start + lp,
                          "catches": catches, "cleanup": cleanup})
        if sites:
            out[str(func)] = sites
    json.dump({"functions": out, "types": {str(k): v for k, v in type_counts.items()},
               "type_names": {str(k): v for k, v in type_names.items()}}, open(out_path, "w"))
    print("functions with landing pads: %d, call sites: %d" % (len(out), sum(len(v) for v in out.values())))
    for t, n in type_counts.most_common(8):
        print("  catches %#x %s: %d" % (t, type_names.get(t, "?"), n))


if __name__ == "__main__":
    main()
