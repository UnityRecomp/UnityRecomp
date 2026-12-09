"""Measures the interface between IL2CPP generated code and the runtime in an
Android libil2cpp.so: direct calls (bl / b) from generated functions to
functions outside the generated set, grouped by target, with PLT names.

usage: python -I elf_interface.py libil2cpp.so out.json [functions.json generated.json]
  Without the last two arguments the generated set is the `il2cpp` section.
"""
import collections, json, os, sys
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image

path, out = sys.argv[1], sys.argv[2]
img = Image(path)
S = img.sections
g0, g1 = S["il2cpp"]
t0, t1 = S[".text"]
plt0 = S[".plt"][0]
dynsym = img.elf.get_section_by_name(".dynsym")
plt_names = {plt0 + 32 + 16 * i: dynsym.get_symbol(r["r_info_sym"]).name
             for i, r in enumerate(img.elf.get_section_by_name(".rela.plt").iter_relocations())}
exports = {s["st_value"]: s.name for s in dynsym.iter_symbols() if s["st_shndx"] != "SHN_UNDEF" and s["st_value"]}

if len(sys.argv) > 4:
    funcs = {f["addr"]: f for f in json.load(open(sys.argv[3]))["functions"]}
    gen = set(json.load(open(sys.argv[4]))["generated"])
    ranges = [(a, a + funcs[a]["size"]) for a in sorted(gen) if a in funcs]
else:
    gen = None
    ranges = [(g0, g1)]

md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
calls, tails = collections.Counter(), collections.Counter()
n = 0
starts = set(funcs) if len(sys.argv) > 4 else set()
taken = collections.Counter()  # runtime functions whose address the generated code takes
for a0, a1 in ranges:
    pages = {}
    for addr, size, mn, op in md.disasm_lite(img.read(a0, a1 - a0), a0):
        n += 1
        if mn in ("bl", "b") and op.startswith("#0x"):
            t = int(op[1:], 16)
            if a0 <= t < a1:
                continue
            inside = (t in gen) if gen is not None else False
            if not inside and not (g0 <= t < g1):
                (calls if mn == "bl" else tails)[t] += 1
        elif mn == "adrp":
            ops = [x.strip() for x in op.split(",")]
            pages[ops[0]] = int(ops[1][1:], 16)
        elif mn in ("add", "adr"):
            ops = [x.strip() for x in op.split(",")]
            if mn == "adr":
                t = int(ops[1][1:], 16)
            elif len(ops) == 3 and ops[1] in pages and ops[2].startswith("#"):
                t = pages[ops[1]] + int(ops[2][1:], 16)
            else:
                continue
            if t in starts and t not in gen and t0 <= t < t1:
                taken[t] += 1
print("instructions in generated code:", n, " runtime functions whose address is taken:", len(taken))


def where(t):
    if t in plt_names:
        return "plt:" + plt_names[t]
    if t in exports:
        return "export:" + exports[t]
    if t0 <= t < t1:
        return "text"
    return "other"


targets = set(calls) | set(tails) | set(taken)
kinds = collections.Counter(where(t).split(":")[0] for t in targets)
print("distinct targets outside the generated code:", len(targets), dict(kinds))
res = [{"addr": t, "where": where(t), "calls": calls[t], "tail": tails[t], "taken": taken[t]} for t in sorted(targets)]
json.dump({"il2cpp_section": [g0, g1], "text": [t0, t1], "instructions": n, "targets": res}, open(out, "w"), indent=1)
