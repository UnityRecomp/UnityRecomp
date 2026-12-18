"""Analysis of a generic ARM64 Android shared object for `dur.bat native` (a
native library of the game other than libil2cpp: its call graph, imports and
the set of functions to translate).

usage: python -I native_analyze.py LIB.so OUT_DIR [--roots a,b,...] [--host-exports FILE]
          [--host-dll DLL]

  LIB.so          the ARM64 ELF (lib/arm64-v8a of the APK)
  --roots         exported functions the game needs that the Windows build lacks
                  (default: every exported function absent from --host-dll)
  --host-dll      the Windows x64 build of the same library, when one exists: its
                  exports are the boundary (called natively, not translated)

Writes OUT_DIR/analysis.json:
  symbols      every function symbol (.symtab, else .dynsym): addr, size, name, bind
  plt          PLT entry address -> symbol (aarch64: 32-byte header, 16-byte entries
               in .rela.plt order)
  calls        function -> direct callees (bl/b), PLT calls resolved to the
               library's own definition when it has one
  address_taken functions whose address is stored (adrp/add, GOT, data relocations)
  translate    the closure from the roots that must be translated
  boundary     symbols the closure calls in the host DLL (native bindings)
  imports      undefined symbols the closure calls (libc, libm, libdl, liblog...)
and OUT_DIR/functions_translate.json in arm64_recomp.py's table format.
"""
import argparse
import collections
import json
import os
import re
import struct
import subprocess
import sys

import capstone
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from elf_functions import Image, functions  # noqa: E402
import toolchain  # noqa: E402

OBJDUMP = toolchain.objdump()

# C++ ABI entry points the native-module runtime implements on the host
# (recomp/native/native_runtime.cpp): exceptions are thrown and caught as host
# C++ exceptions carrying the guest object, so the guest's own unwinder
# (_Unwind_RaiseException walking ARM64 frames with DWARF CFI) is never run.
# Their translations are replaced (arm64_recomp --override) and the closure
# stops at them.
HOST_ABI = {
    "__cxa_allocate_exception": "abi_cxa_allocate_exception",
    "__cxa_free_exception": "abi_cxa_free_exception",
    "__cxa_throw": "abi_cxa_throw",
    "__cxa_rethrow": "abi_cxa_rethrow",
    "__cxa_begin_catch": "abi_cxa_begin_catch",
    "__cxa_end_catch": "abi_cxa_end_catch",
    "__cxa_get_exception_ptr": "abi_cxa_get_exception_ptr",
    "__cxa_current_exception_type": "abi_cxa_current_exception_type",
    "__cxa_get_globals": "abi_cxa_get_globals",
    "__cxa_get_globals_fast": "abi_cxa_get_globals",
    "__cxa_call_unexpected": "abi_terminate",
    "__clang_call_terminate": "abi_terminate",
    "_ZSt9terminatev": "abi_terminate",
    "_ZSt10unexpectedv": "abi_terminate",
    "_ZN10__cxxabiv111__terminateEPFvvE": "abi_terminate",
    "_ZN10__cxxabiv112__unexpectedEPFvvE": "abi_terminate",
    "_Unwind_Resume": "abi_unwind_resume",
    "_Unwind_Resume_or_Rethrow": "abi_unwind_resume",
    "_Unwind_DeleteException": "abi_unwind_delete_exception",
    "_Unwind_RaiseException": "abi_unwind_unsupported",
    "_Unwind_ForcedUnwind": "abi_unwind_unsupported",
    "__cxa_guard_acquire": "abi_cxa_guard_acquire",
    "__cxa_guard_release": "abi_cxa_guard_release",
    "__cxa_guard_abort": "abi_cxa_guard_abort",
}


def dwarf_signatures(path, names):
    """{name: {"ret": cls, "params": [cls], "varargs": bool}} from DWARF, cls one
    of v (void), i (integer, pointer, enum: one x register), f, d, or "s<size>"
    (an aggregate by value)."""
    from elftools.elf.elffile import ELFFile
    e = ELFFile(open(path, "rb"))
    if not e.has_dwarf_info():
        return {}
    want, out = set(names), {}

    def cls(die):
        while die is not None and die.tag in ("DW_TAG_typedef", "DW_TAG_const_type", "DW_TAG_volatile_type",
                                              "DW_TAG_restrict_type"):
            die = die.get_DIE_from_attribute("DW_AT_type") if "DW_AT_type" in die.attributes else None
        if die is None:
            return "v"
        if die.tag == "DW_TAG_base_type":
            enc, size = die.attributes["DW_AT_encoding"].value, die.attributes["DW_AT_byte_size"].value
            if enc == 4:  # DW_ATE_float
                return {4: "f", 8: "d"}.get(size, "s%d" % size)
            return "i" if size <= 8 else "s%d" % size
        if die.tag in ("DW_TAG_structure_type", "DW_TAG_class_type", "DW_TAG_union_type"):
            return "s%d" % die.attributes["DW_AT_byte_size"].value if "DW_AT_byte_size" in die.attributes else "s?"
        if die.tag == "DW_TAG_pointer_type" and "DW_AT_type" in die.attributes:
            t = die.get_DIE_from_attribute("DW_AT_type")
            while t is not None and t.tag in ("DW_TAG_typedef", "DW_TAG_const_type"):
                t = t.get_DIE_from_attribute("DW_AT_type") if "DW_AT_type" in t.attributes else None
            if t is not None and t.tag == "DW_TAG_subroutine_type":
                return "p"  # function pointer: crosses to native code as an entry thunk
        return "i"  # pointer, reference, enumeration

    def attr(die, name):
        """attribute of a definition or of the declaration / abstract instance it completes"""
        for _ in range(4):
            if name in die.attributes:
                return die, die.attributes[name]
            ref = next((r for r in ("DW_AT_specification", "DW_AT_abstract_origin") if r in die.attributes), None)
            if not ref:
                return die, None
            die = die.get_DIE_from_attribute(ref)
        return die, None

    def type_of(die):
        owner, a = attr(die, "DW_AT_type")
        return owner.get_DIE_from_attribute("DW_AT_type") if a is not None else None

    for cu in e.get_dwarf_info().iter_CUs():
        for die in cu.iter_DIEs():
            if die.tag != "DW_TAG_subprogram" or "DW_AT_low_pc" not in die.attributes:
                continue
            _, nm = attr(die, "DW_AT_linkage_name")
            if nm is None:
                _, nm = attr(die, "DW_AT_name")
            if nm is None or nm.value.decode() not in want:
                continue
            t = type_of(die)
            ret = cls(t) if t is not None else "v"
            # parameters: the declaration's list (a concrete instance may omit some)
            decl, _ = attr(die, "DW_AT_external")
            params, var = [], False
            src = die if any(ch.tag == "DW_TAG_formal_parameter" for ch in die.iter_children()) else decl
            for ch in src.iter_children():
                if ch.tag == "DW_TAG_formal_parameter":
                    pt = type_of(ch)
                    params.append(cls(pt) if pt is not None else "i")
                elif ch.tag == "DW_TAG_unspecified_parameters":
                    var = True
            out[nm.value.decode()] = {"ret": ret, "params": params, "varargs": var}
    return out


def pe_exports(dll):
    out = subprocess.run([OBJDUMP, "-p", dll], capture_output=True, text=True).stdout
    names, on = set(), False
    for line in out.splitlines():
        if "[Ordinal/Name Pointer] Table" in line:
            on = True
            continue
        if on:
            m = re.match(r"\s*\[\s*\d+\]\s+\+base\[\s*\d+\]\s+[0-9a-fA-F]+\s+(\S+)", line)
            if m:
                names.add(m.group(1))
            elif line.strip() == "":
                if names:
                    on = False
    return names


class Library:
    def __init__(self, path):
        self.path = path
        self.img = Image(path)
        e = self.elf = self.img.elf
        self.symbols = {}      # addr -> (name, size, bind)
        self.by_name = {}
        tab = e.get_section_by_name(".symtab") or e.get_section_by_name(".dynsym")
        for s in tab.iter_symbols():
            if s["st_info"]["type"] == "STT_FUNC" and s["st_shndx"] != "SHN_UNDEF" and s["st_value"]:
                a = s["st_value"]
                # prefer global names for aliases
                if a not in self.symbols or s["st_info"]["bind"] == "STB_GLOBAL":
                    self.symbols[a] = (s.name, s["st_size"], s["st_info"]["bind"])
                self.by_name.setdefault(s.name, a)
        self.exports = {}
        self.undefined = set()
        for s in e.get_section_by_name(".dynsym").iter_symbols():
            if not s.name:
                continue
            if s["st_shndx"] == "SHN_UNDEF":
                self.undefined.add(s.name)
            elif s["st_info"]["type"] == "STT_FUNC":
                self.exports[s.name] = s["st_value"]
        # PLT entries
        self.plt = {}
        plt = e.get_section_by_name(".plt")
        rplt = e.get_section_by_name(".rela.plt")
        if plt and rplt:
            from elf_plt import plt_names
            self.plt = plt_names(e)
        self.plt_range = (plt["sh_addr"], plt["sh_addr"] + plt["sh_size"]) if plt else (0, 0)
        # GOT slots and data words that hold a symbol's / function's address
        self.got = {}           # slot address -> symbol name
        self.data_refs = set()  # function addresses stored in data
        self.slot_target = {}   # pointer slot -> address it holds after relocation (defined targets)
        # data objects (.symtab STT_OBJECT): vtables, typeinfo, tables of pointers
        self.objects = []
        for s_ in tab.iter_symbols():
            if s_["st_info"]["type"] == "STT_OBJECT" and s_["st_shndx"] != "SHN_UNDEF" and s_["st_value"]:
                self.objects.append((s_["st_value"], max(1, s_["st_size"]), s_.name))
        self.objects.sort()
        self._obj_starts = [o[0] for o in self.objects]
        for sec in e.iter_sections():
            if not isinstance(sec, RelocationSection) or sec.name == ".rela.plt":
                continue
            syms = e.get_section(sec["sh_link"])
            for r in sec.iter_relocations():
                t = r["r_info_type"]
                if t == 1027:  # R_AARCH64_RELATIVE
                    self.slot_target[r["r_offset"]] = r["r_addend"]
                    if r["r_addend"] in self.symbols:
                        self.data_refs.add(r["r_addend"])
                    continue
                sym = syms.get_symbol(r["r_info_sym"])
                name = sym.name
                if t in (1025, 257):  # GLOB_DAT, ABS64
                    self.got[r["r_offset"]] = name
                    if sym["st_shndx"] != "SHN_UNDEF" and sym["st_value"]:
                        self.slot_target[r["r_offset"]] = sym["st_value"] + r["r_addend"]
                    if name in self.by_name and self.by_name[name] in self.symbols:
                        self.data_refs.add(self.by_name[name])

    def object_at(self, a):
        """(start, size, name) of the data object containing a. An address in no
        named object (a compiler's anonymous constant, such as the template a
        local luaL_Reg array is copied from) gives the region up to the next
        named object, at most 4 KB, inside its section."""
        import bisect
        i = bisect.bisect_right(self._obj_starts, a) - 1
        if i >= 0:
            o = self.objects[i]
            if o[0] <= a < o[0] + o[1]:
                return o
        sec = next((x for x in self.elf.iter_sections()
                    if x["sh_addr"] and x["sh_addr"] <= a < x["sh_addr"] + x["sh_size"] and x["sh_type"] != "SHT_NOBITS"), None)
        if sec is None or sec["sh_flags"] & 4:  # SHF_EXECINSTR: code, not data
            return None
        end = min(sec["sh_addr"] + sec["sh_size"], a + 4096)
        if i + 1 < len(self.objects):
            end = min(end, self.objects[i + 1][0])
        return (a, end - a, "anon_%x" % a)

    def pointers_in(self, start, size):
        """addresses held by the relocated pointer slots of [start, start+size)"""
        return [v for k, v in self.slot_target.items() if start <= k < start + size]

    def name(self, a):
        s = self.symbols.get(a)
        return s[0] if s else "sub_%x" % a


def scan(lib, funcs):
    """Direct callees and address references of every function."""
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    md.detail = True
    calls = collections.defaultdict(set)    # addr -> callee addrs or "plt:name"
    taken = set()
    bounds = {f["addr"]: f["addr"] + f["size"] for f in funcs}
    starts = set(bounds)
    for f in funcs:
        a, end = f["addr"], f["addr"] + f["size"]
        code = lib.img.read(a, f["size"])
        pages = {}
        for ins in md.disasm(code, a):
            m = ins.mnemonic
            ops = ins.operands
            if m in ("bl", "b") and ops and ops[0].type == capstone.arm64.ARM64_OP_IMM:
                t = ops[0].imm
                if lib.plt_range[0] <= t < lib.plt_range[1]:
                    n = lib.plt.get(t)
                    if n:
                        calls[a].add(("plt", n))
                elif m == "bl" or not (a <= t < end):
                    if t in starts:
                        calls[a].add(("fn", t))
            elif m == "adrp":
                pages[ops[0].reg] = ops[1].imm
            elif m == "add" and len(ops) == 3 and ops[1].reg in pages and ops[2].type == capstone.arm64.ARM64_OP_IMM:
                t = pages[ops[1].reg] + ops[2].imm
                if t in starts:
                    taken.add(t)
                    calls[a].add(("ref", t))
                else:
                    calls[a].add(("data", t))
            elif m == "ldr" and len(ops) == 2 and ops[1].type == capstone.arm64.ARM64_OP_MEM and ops[1].mem.base in pages:
                slot = pages[ops[1].mem.base] + ops[1].mem.disp
                n = lib.got.get(slot)
                if n:
                    calls[a].add(("got", n))
                tgt = lib.slot_target.get(slot)
                if tgt is not None:
                    if tgt in starts:
                        taken.add(tgt)
                        calls[a].add(("ref", tgt))
                    else:
                        calls[a].add(("data", tgt))
                elif not n:
                    calls[a].add(("data", slot))
            elif m == "adr" and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                if ops[1].imm in starts:
                    taken.add(ops[1].imm)
                    calls[a].add(("ref", ops[1].imm))
                else:
                    # the linker relaxes adrp+add into nop+adr when the target is
                    # within 1 MB: a table of function pointers reached this way
                    # (tests/translator `indirect`) must be followed like adrp+add
                    calls[a].add(("data", ops[1].imm))
    return calls, taken | lib.data_refs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("lib")
    ap.add_argument("out")
    ap.add_argument("--roots", default="")
    ap.add_argument("--host-dll")
    ap.add_argument("--also", default="", help="extra functions to translate (names), comma separated")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    lib = Library(a.lib)
    funcs = functions(lib.img)
    # functions without unwind info (LuaJIT builds part of its C code without it): the symbol table
    have = {f["addr"] for f in funcs}
    for addr, (name, size, bind) in lib.symbols.items():
        if addr not in have and size:
            funcs.append({"addr": addr, "size": size, "lsda": 0, "sec": ".text"})
    funcs.sort(key=lambda f: f["addr"])
    by_addr = {f["addr"]: f for f in funcs}
    host = pe_exports(a.host_dll) if a.host_dll else set()
    if a.roots:
        roots = [r for r in a.roots.split(",") if r]
    else:
        roots = sorted(n for n in lib.exports if n not in host)
    calls, taken = scan(lib, funcs)

    # static constructors run when the module loads, as the Android linker does
    init_roots = []
    for sec in (".preinit_array", ".init_array"):
        sh = lib.elf.get_section_by_name(sec)
        if not sh:
            continue
        for r in lib.elf.get_section_by_name(".rela.dyn").iter_relocations():
            if sh["sh_addr"] <= r["r_offset"] < sh["sh_addr"] + sh["sh_size"] and r["r_info_type"] == 1027:
                init_roots.append((r["r_offset"], r["r_addend"]))
    init_roots.sort()

    def resolve(kind, v):
        """('fn', addr) | ('native', name) | ('import', name)

        A function the library defines and the host DLL exports runs natively
        (the boundary); a symbol it does not define is an import (libc...),
        even when the host DLL happens to export one of that name."""
        if kind in ("fn", "ref"):
            n = lib.name(v)
            return ("native", n) if n in host else ("fn", v)
        n = v
        defined = n in lib.by_name and lib.by_name[n] in by_addr
        if n in host and defined:
            return ("native", n)
        if defined:
            return ("fn", lib.by_name[n])
        return ("import", n)

    translate, boundary, imports, data_syms = set(), collections.Counter(), collections.Counter(), collections.Counter()
    work = []
    for r in roots + [x for x in a.also.split(",") if x]:
        if r not in lib.by_name or lib.by_name[r] not in by_addr:
            print("root sem FDE/símbolo:", r)
            continue
        work.append(lib.by_name[r])
    work += [f for _, f in init_roots if f in by_addr]
    host_abi = {}
    parent = {}
    seen_objects, data_taken = set(), set()
    while work:
        f = work.pop()
        if f in translate:
            continue
        translate.add(f)
        if lib.name(f) in HOST_ABI:
            host_abi[f] = HOST_ABI[lib.name(f)]
            continue
        for kind, v in calls.get(f, ()):
            if kind == "data":
                # a data object the function uses (vtable, typeinfo, table): the
                # functions it points to may be called through it (virtual calls)
                stack_ = [v]
                while stack_:
                    d = stack_.pop()
                    o = lib.object_at(d)
                    if o is None or o[0] in seen_objects:
                        continue
                    seen_objects.add(o[0])
                    for p_ in lib.pointers_in(o[0], o[1]):
                        if p_ in by_addr:
                            if lib.name(p_) in host:
                                boundary[lib.name(p_)] += 1
                            elif p_ not in translate:
                                parent.setdefault(p_, f)
                                data_taken.add(p_)
                                work.append(p_)
                        else:
                            stack_.append(p_)
                continue
            k, x = resolve(kind, v)
            if k == "fn":
                if x not in translate:
                    parent.setdefault(x, f)
                    work.append(x)
            elif k == "native":
                boundary[x] += 1
            elif kind == "got":
                data_syms[x] += 1
            else:
                imports[x] += 1

    fam = collections.Counter()
    for f in translate:
        n = lib.name(f)
        fam[re.match(r"_*([A-Za-z]+)", n).group(1) if re.match(r"_*([A-Za-z]+)", n) else n] += 1
    lj = sorted(lib.name(f) for f in translate if lib.name(f).startswith(("lj_", "lua_", "luaL_", "luaJIT")))
    taken_in = sorted(f for f in translate if (f in taken or f in data_taken) and f not in host_abi)
    sigs = dwarf_signatures(a.lib, set(roots) | {lib.name(f) for f in taken_in} | set(boundary))
    report = {
        "library": os.path.basename(a.lib),
        "roots": roots,
        "functions": len(funcs),
        "symbols": len(lib.symbols),
        "exports": len(lib.exports),
        "plt_entries": len(lib.plt),
        "undefined": sorted(lib.undefined),
        "translate": [{"addr": f, "size": by_addr[f]["size"], "name": lib.name(f),
                       "lsda": by_addr[f]["lsda"], "via": lib.name(parent[f]) if f in parent else None}
                      for f in sorted(translate)],
        "boundary": dict(boundary.most_common()),
        "imports": dict(imports.most_common()),
        "got_data": dict(data_syms.most_common()),
        "luajit_internal_in_closure": lj,
        "address_taken_in_closure": sorted(lib.name(f) for f in translate if f in taken),
        "address_taken": [{"addr": f, "name": lib.name(f)} for f in taken_in],
        "init_array": [{"slot": s_, "addr": f, "name": lib.name(f)} for s_, f in init_roots],
        "host_abi": {str(f): h for f, h in sorted(host_abi.items())},
        "boundary_addrs": {n: lib.by_name[n] for n in boundary if n in lib.by_name},
        "exports_roots": {r: lib.by_name[r] for r in roots if r in lib.by_name},
        "signatures": sigs,
    }
    json.dump(report, open(os.path.join(a.out, "analysis.json"), "w"), indent=1)
    json.dump({"functions": [{"addr": t["addr"], "size": t["size"], "name": t["name"]} for t in report["translate"]]},
              open(os.path.join(a.out, "functions_translate.json"), "w"), indent=1)
    print("%s: %d funções (FDE), %d símbolos, %d exportadas, %d entradas PLT, %d símbolos indefinidos"
          % (report["library"], len(funcs), len(lib.symbols), len(lib.exports), len(lib.plt), len(lib.undefined)))
    print("raízes: %d; a traduzir: %d funções (%d com LSDA); fronteira nativa: %d; imports: %d"
          % (len(roots), len(translate), sum(1 for t in report["translate"] if t["lsda"]), len(boundary), len(imports)))
    print("famílias:", fam.most_common(25))
    print("internas do LuaJIT no fecho:", len(lj), lj[:40])
    print("imports:", sorted(imports))
    print("dados via GOT:", sorted(data_syms))
    print("init_array: %d; ABI C++ no host: %d; endereço tomado: %d; assinaturas DWARF: %d de %d; objetos de dados seguidos: %d"
          % (len(init_roots), len(host_abi), len(taken_in), len(sigs), len(set(roots) | {lib.name(f) for f in taken_in}),
             len(seen_objects)))


if __name__ == "__main__":
    main()
