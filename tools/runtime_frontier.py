"""Splits the runtime functions that generated code reaches into
  - pure ones, translated together with the game code: neither they nor
    anything they call touch the runtime's writable globals (.data/.bss/.got
    of the image) or libc with side effects;
  - the binding frontier: the first impure function on every path, which
    must be bound to the same function of the native libil2cpp (and so
    needs a name).

usage: python -I runtime_frontier.py GAME.so functions.json interface.json runtime_names.json out.json
"""
import json, sys, os, collections
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image

PURE_LIBC = {"memcpy", "memmove", "memset", "memcmp", "strlen", "strcmp", "strncmp", "strchr", "strrchr",
             "sqrt", "sqrtf", "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sinf", "cosf", "tanf",
             "atanf", "atan2f", "exp", "expf", "exp2f", "log", "log10", "log10f", "logb", "pow", "powf", "fmod",
             "fmodf", "floor", "ceil", "round", "trunc", "modf", "hypot", "scalbn", "__stack_chk_fail",
             "wmemcpy", "wmemmove", "wmemset", "wmemcmp", "wcslen", "wmemchr", "memchr", "abort"}


def main():
    so, table_path, iface_path, names_path, out_path = sys.argv[1:6]
    img = Image(so)
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    all_funcs = json.load(open(table_path))["functions"]
    funcs = {f["addr"]: f for f in all_funcs if f["sec"] == ".text"}
    # the game's generated code in every section (gen.text: generated functions
    # in .text; il2cpp: the il2cpp section): translated, so never part of the
    # runtime frontier. Without this, generated callees of translated runtime
    # helpers ended in the frontier as "no FDE" and their Unbound handler
    # shadowed the translated function in CallImport.
    generated = {f["addr"] for f in all_funcs if f["sec"] in ("gen.text", "il2cpp")}
    names = {int(k, 16): v["name"] for k, v in json.load(open(names_path)).items()}
    # names over the Android NDK's libc++ types (std::__ndk1::string...) can never
    # bind to the native Windows libil2cpp (other layout): treated as unnamed, so
    # pure ones are translated together with their callers
    names = {a: n for a, n in names.items() if "__ndk1" not in n}
    # bindings that do not compile natively (gen_runtime_imports exclusions):
    # treated as unnamed, so pure ones are translated instead
    if "--exclude" in sys.argv:
        xp = sys.argv[sys.argv.index("--exclude") + 1]
        if os.path.exists(xp):
            for l in open(xp):
                if l.strip():
                    names.pop(int(l.split()[0], 16), None)
    iface = json.load(open(iface_path))
    S = img.sections
    writable = [S[n] for n in (".data", ".bss", ".got", ".got.plt", ".tbss", ".tdata") if n in S]  # .data.rel.ro is read-only after relocation (typeinfo, vtables)
    plt0, plt1 = S[".plt"]
    dynsym = img.elf.get_section_by_name(".dynsym")
    from elf_plt import plt_names as _plt_names
    plt_names = _plt_names(img.elf)
    # PLT entries for symbols the image defines itself (statically linked libc++
    # with default visibility, the ClassLibraryPAL...): the Android linker
    # resolves them to the image's own definition, so they are calls to that
    # local function (the runtime binds the PLT entry to its translation)
    defined = {s.name: s["st_value"] for s in dynsym.iter_symbols()
               if s["st_shndx"] != "SHN_UNDEF" and s["st_value"] and s["st_info"]["type"] == "STT_FUNC"}
    plt_local = {a: defined[n] for a, n in plt_names.items() if n in defined and defined[n] in funcs}
    # R_AARCH64_RELATIVE entries in .rela.plt (Unity 2018): the linker already
    # resolved them to a local function, given by the addend (tools/elf_plt.py)
    from elf_plt import relative_target
    for a, n in list(plt_names.items()):
        t = relative_target(n)
        if t is not None and t in funcs:
            plt_local[a] = t
            del plt_names[a]  # not an import: a call to the local function
    print("PLT entries resolving to the image's own functions: %d" % len(plt_local))

    info, raw = {}, {}

    def scan(a):
        """Callees, first impurity, exact writable-global addresses referenced, and
        whether it initialises a function-local static under __cxa_guard."""
        if a in raw:
            return raw[a]
        f = funcs.get(a)
        if not f:
            raw[a] = {"callees": [], "why": "no FDE", "grefs": {None}, "guarded": False}
            return raw[a]
        regs, exact, callees, why = {}, {}, [], None
        grefs, guarded = set(), False
        for addr, size, mn, op in md.disasm_lite(img.read(a, f["size"]), a):
            ops = [x.strip() for x in op.split(",")]
            if mn in ("bl", "b") and op.startswith("#0x"):
                t = int(op[1:], 16)
                if not a <= t < a + f["size"]:
                    callees.append(plt_local.get(t, t))
                    guarded = guarded or plt_names.get(t) == "__cxa_guard_acquire"
            elif mn == "blr":
                why = why or "indirect call"
            elif mn == "adrp":
                regs[ops[0]] = exact[ops[0]] = int(ops[1][1:], 16)
            elif mn in ("svc", "mrs", "msr") and "tpidr" in op or mn == "svc":
                why = why or mn
            elif mn.startswith(("ld", "st")) or mn == "add":
                for k, o in enumerate(ops[1:], 1):
                    base = o.strip("[]!").split(",")[0] if o.startswith("[") else (o if mn == "add" else None)
                    if base not in regs:
                        continue
                    page = regs[base]
                    if any(lo <= page + 0xFFF and page < hi for lo, hi in writable):
                        why = why or "global %#x" % page
                        # exact address: base register value + immediate offset
                        nxt = ops[k + 1] if k + 1 < len(ops) else ""
                        if mn == "add":
                            imm = int(nxt[1:], 16) if nxt.startswith("#") else None
                        else:
                            imm = int(nxt.strip("#]!"), 16) if nxt.startswith("#") else 0
                        if base in exact and imm is not None:
                            grefs.add(exact[base] + imm)
                            if mn == "add":
                                regs[ops[0]], exact[ops[0]] = regs[base], exact[base] + imm
                        else:
                            grefs.add(None)  # not resolvable: never private
                    break
        raw[a] = {"callees": callees, "why": why, "grefs": grefs, "guarded": guarded}
        return raw[a]

    gindex = {}

    def private(a, grefs):
        """True when no other function of .text references these global addresses."""
        if not gindex:
            for b in funcs:
                for g in scan(b)["grefs"]:
                    gindex.setdefault(g, set()).add(b)
        return all(gindex.get(g, set()) <= {a} for g in grefs)

    def analyse(a):
        if a in info:
            return info[a]
        r = scan(a)
        why = r["why"]
        info[a] = {"pure_local": why is None, "callees": r["callees"], "why": why}
        if why and why.startswith("global") and r["guarded"] and None not in r["grefs"] and private(a, r["grefs"]):
            # its only global state is function-local statics initialised once under
            # __cxa_guard (constants, caches) that no other code references: the
            # translation keeps its own copy, as the native libil2cpp keeps its own
            info[a].update(pure_local=True, why=None, statics=sorted(r["grefs"]))
            statics_ok.append(a)
        return info[a]

    statics_ok = []

    # A function is pure if it is locally pure and all its callees are pure
    # (PLT calls only to pure libc).
    memo = {}

    def pure(a, stack=()):
        if a in plt_names:
            return plt_names[a] in PURE_LIBC
        if a in generated:
            return True  # translated game code: its own effects are translated with it
        if a in memo:
            return memo[a]
        if a in stack:
            return True  # recursion: decided by the rest of the cycle
        i = analyse(a)
        r = i["pure_local"] and all(pure(c, stack + (a,)) for c in i["callees"])
        memo[a] = r
        return r

    sys.setrecursionlimit(10000)
    translate, frontier = set(), set()
    work = [t["addr"] for t in iface["targets"] if t["where"] == "text"]
    calls = {t["addr"]: t["calls"] + t["tail"] for t in iface["targets"]}
    seen = set()
    while work:
        a = work.pop()
        if a in seen:
            continue
        seen.add(a)
        if a in plt_names or a in generated:
            continue
        if a in names and not names[a].startswith("_Z") or a in names and "il2cpp" in names[a]:
            frontier.add(a)  # named: bind natively, never look inside
        elif pure(a) or (a not in names and analyse(a)["pure_local"]):
            translate.add(a)
            work.extend(analyse(a)["callees"])
        else:
            frontier.add(a)
    plt_used = sorted({plt_names[c] for a in translate for c in analyse(a)["callees"] if c in plt_names})
    fr = sorted(frontier)
    named = [a for a in fr if a in names]
    print("translated runtime functions: %d (%d with private guarded statics)" % (len(translate), len(statics_ok)))
    print("binding frontier: %d functions, %d named, %d unnamed" % (len(fr), len(named), len(fr) - len(named)))
    print("libc used by translated runtime code:", " ".join(plt_used))
    json.dump({"translate": sorted(translate), "frontier": [{"addr": a, "name": names.get(a), "why": info.get(a, {}).get("why"),
                                                              "size": funcs.get(a, {}).get("size")} for a in fr]},
              open(out_path, "w"), indent=1)


if __name__ == "__main__":
    main()
