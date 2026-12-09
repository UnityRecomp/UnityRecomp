"""Names unnamed runtime functions of a game's libil2cpp.so by their call
signature: the multiset of named callees (runtime functions already named,
PLT imports) compared with the available reference libil2cpp builds for the
game's Unity version (tools/build_ref_arm64.py objects).

Report only (never writes runtime_names.json): each candidate is printed with
its score, the callees that agree and differ, so a human (or the next step)
decides; nothing is bound from a weak match.

usage: python -I callsig_match.py GAME ADDR [ADDR...]   (hex addresses; "frontier" = all unnamed frontier)
"""
import collections
import glob
import json
import os
import sys

import capstone
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from elf_functions import Image  # noqa: E402

R_CALL26, R_JUMP26 = 283, 282
REFS = ["ref_arm64_2021.3.56f2", "ref_arm64_2021.3.56f2_clang9", "ref_arm64_2021.3.56f2_clang9_Os"]


def ref_functions(d):
    """{name: (object, size, [callee names in order])} of a reference build."""
    out = {}
    for path in sorted(glob.glob(os.path.join(d, "*.o"))):
        elf = ELFFile(open(path, "rb"))
        symtab = elf.get_section_by_name(".symtab")
        if not symtab:
            continue
        syms = list(symtab.iter_symbols())
        funcs = {}
        for s in syms:
            if s["st_info"]["type"] == "STT_FUNC" and s["st_shndx"] not in ("SHN_UNDEF", "SHN_ABS"):
                funcs.setdefault(s["st_shndx"], []).append((s["st_value"], s["st_size"], s.name))
        for sec in elf.iter_sections():
            if not isinstance(sec, RelocationSection) or not sec.name.startswith(".rela.text"):
                continue
            target = sec["sh_info"]
            fl = sorted(funcs.get(target, []))
            if not fl:
                continue
            calls = collections.defaultdict(list)
            for r in sec.iter_relocations():
                if r["r_info_type"] not in (R_CALL26, R_JUMP26):
                    continue
                s = syms[r["r_info_sym"]]
                name = s.name
                if not name and s["st_info"]["type"] == "STT_SECTION":
                    continue
                off = r["r_offset"]
                for v, size, fname in fl:
                    if v <= off < v + size:
                        calls[fname].append((off, name))
                        break
            for v, size, fname in fl:
                out.setdefault(fname, (os.path.basename(path), size, [n for _, n in sorted(calls.get(fname, []))]))
        for shndx, fl in funcs.items():
            for v, size, fname in fl:
                out.setdefault(fname, (os.path.basename(path), size, []))
    return out


def main():
    game = sys.argv[1]
    G = os.path.join(ROOT, "jogos", game)
    J = lambda n: os.path.join(G, n)  # noqa: E731
    cfg = json.load(open(J("pipeline.json")))
    img = Image(cfg["so"])
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    fn = {f["addr"]: f for f in json.load(open(J("functions.json")))["functions"]}
    names = {int(k, 16): v["name"] for k, v in json.load(open(J("runtime_names.json"))).items()}
    S = img.sections
    plt0, _ = S[".plt"]
    dynsym = img.elf.get_section_by_name(".dynsym")
    from elf_plt import plt_names
    plt = plt_names(img.elf)
    if sys.argv[2:] == ["frontier"]:
        addrs = [x["addr"] for x in json.load(open(J("frontier.json")))["frontier"]
                 if not x["name"] and x["addr"] not in names and x["addr"] in fn]
    else:
        addrs = [int(x, 16) for x in sys.argv[2:]]

    def calls(a):
        out = []
        f = fn[a]
        for pc, size, mn, op in md.disasm_lite(img.read(a, f["size"]), a):
            if mn in ("bl", "b") and op.startswith("#0x"):
                t = int(op[1:], 16)
                if not a <= t < a + f["size"]:
                    out.append(plt.get(t) or names.get(t) or "?%x" % t)
        return out

    refs = {}
    with open(J("unity.txt"), encoding="utf-8") as f:
        base = "ref_arm64_" + f.read().strip()
    build = os.path.join(ROOT, "build")
    dirs = [os.path.join(build, base)] + sorted(glob.glob(os.path.join(build, base + "_*")))
    dirs = [d for d in dirs if os.path.isdir(d)]
    if not dirs:
        print("No reference for " + base + ". Comparing against the Unity 2021 fallback.")
        dirs = [os.path.join(build, r) for r in REFS if os.path.isdir(os.path.join(build, r))]
    for d in dirs:
        refs[os.path.basename(d)] = ref_functions(d)
    if not refs:
        raise SystemExit("No ARM64 reference found for " + base)
    known = set(names.values()) | set(plt.values())
    for a in addrs:
        c = calls(a)
        named = collections.Counter(x for x in c if not x.startswith("?"))
        unk = sum(1 for x in c if x.startswith("?"))
        best = []
        for r, funcs in refs.items():
            for fname, (obj, size, rc) in funcs.items():
                rcn = collections.Counter(x for x in rc if x in known)
                runk = sum(1 for x in rc if x not in known)
                inter = sum((named & rcn).values())
                union = sum((named | rcn).values())
                if not union:
                    continue
                score = inter / union - 0.05 * abs(unk - runk) / max(1, unk + runk) - 0.1 * abs(size - fn[a]["size"]) / max(size, fn[a]["size"], 1)
                best.append((score, fname, r, obj, size, inter, union))
        best.sort(reverse=True)
        seen, top = set(), []
        for b in best:
            if b[1] in seen:
                continue
            seen.add(b[1])
            top.append(b)
            if len(top) == 4:
                break
        print("0x%x size %d calls %d named %d" % (a, fn[a]["size"], len(c), sum(named.values())))
        for score, fname, r, obj, size, inter, union in top:
            print("   %.3f %s  [%s %s size %d, %d/%d]" % (score, fname, r, obj, size, inter, union))


if __name__ == "__main__":
    main()
