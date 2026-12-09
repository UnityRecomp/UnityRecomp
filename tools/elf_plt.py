"""PLT stub -> imported symbol name, for an AArch64 ELF (pyelftools ELFFile).

lld emits a 32-byte header and 16-byte stubs (ADRP x16; LDR x17, [x16, #off];
ADD; BR x17). Usually stub i belongs to .rela.plt entry i, but not always:
some Unity 2018 libil2cpp builds have R_AARCH64_RELATIVE entries in .rela.plt
(calls to local functions resolved at link time) and JUMP_SLOT entries whose
GOT slot lies outside .got.plt, without a stub. The reliable link is the GOT
slot each stub loads, decoded here from its ADRP+LDR; the index is only the
fallback for stubs that do not decode.

RELATIVE entries have no symbol: they are named "$relative:0x<target>".
"""
import struct


def _stub_slot(code, addr):
    adrp, ldr = struct.unpack_from("<II", code, 0)
    if (adrp & 0x9F000000) != 0x90000000 or (ldr & 0xFFC00000) != 0xF9400000:
        return None
    imm = ((adrp >> 29) & 3) | (((adrp >> 5) & 0x7FFFF) << 2)
    if imm & (1 << 20):
        imm -= 1 << 21
    return (addr & ~0xFFF) + (imm << 12) + ((ldr >> 10) & 0xFFF) * 8


def relative_target(name):
    """Target address of a "$relative:0x..." PLT entry, else None."""
    return int(name[10:], 16) if name and name.startswith("$relative:0x") else None


def plt_names(elf):
    """{stub address: symbol name} of the ELF's .plt."""
    plt = elf.get_section_by_name(".plt")
    rplt = elf.get_section_by_name(".rela.plt")
    if not plt or not rplt:
        return {}
    syms = elf.get_section(rplt["sh_link"])
    names, by_slot = [], {}
    for r in rplt.iter_relocations():
        if r["r_info_type"] == 1027:  # R_AARCH64_RELATIVE
            n = "$relative:0x%x" % r["r_addend"]
        else:
            n = syms.get_symbol(r["r_info_sym"]).name
        names.append(n)
        by_slot[r["r_offset"]] = n
    data = plt.data()
    base = plt["sh_addr"]
    out = {}
    for i in range((plt["sh_size"] - 32) // 16):
        addr = base + 32 + 16 * i
        slot = _stub_slot(data[32 + 16 * i: 32 + 16 * i + 8], addr)
        if slot is not None and slot in by_slot:
            out[addr] = by_slot[slot]
        elif i < len(names):
            out[addr] = names[i]
    return out
