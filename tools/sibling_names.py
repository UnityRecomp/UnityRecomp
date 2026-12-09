"""Names runtime functions of a game from another game already resolved with
the same Unity version (same libil2cpp sources and toolchain): a function of
this game takes the name of the sibling's function whose whole normalized body
is identical (masked branch targets and page offsets, same size), when that
body is unique in both images and the name is not used yet. Second rule, for
functions whose code changed between patch versions: the same ordered list of
named callees (at least 3), unique in both images, size within 15%. Names the sibling
got by hand (manual_names.json) carry over the same way, with their evidence.

usage: python -I sibling_names.py GAME_DIR SIBLING_DIR [SIBLING_DIR...] out.json
"""
import collections, json, os, sys
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image
from match_runtime_elf import body

MIN_INSNS = 6


def load(gdir):
    cfg = json.load(open(os.path.join(gdir, "pipeline.json")))
    img = Image(cfg["so"])
    funcs = [f for f in json.load(open(os.path.join(gdir, "functions.json")))["functions"] if f.get("sec", ".text") == ".text"]
    gen = set(json.load(open(os.path.join(gdir, "generated.json")))["generated"]) if os.path.exists(os.path.join(gdir, "generated.json")) else set()
    names = {}
    for fn in ("runtime_names.json", "manual_names.json"):
        p = os.path.join(gdir, fn)
        if os.path.exists(p):
            for k, v in json.load(open(p)).items():
                names[int(k, 16)] = v
    sigs, sizes = {}, {}
    for f in funcs:
        sizes[f["addr"]] = f["size"]
        a, size = f["addr"], f["size"]
        if a in gen or size < 4 * MIN_INSNS or size > 64 * 1024:
            continue
        sigs[a] = (size, body(img.read(a, size), a, limit=size // 4))
    return sigs, names, img, sizes


MD = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)


def callee_names(img, a, size, names):
    out = []
    for _, _, mn, op in MD.disasm_lite(img.read(a, size), a):
        if mn in ("bl", "b") and op.startswith("#0x"):
            t = int(op[1:], 16)
            if t in names and not a <= t < a + size:
                out.append(names[t]["name"])
    return tuple(out)


def main():
    gdir, sibs, out = sys.argv[1], sys.argv[2:-1], sys.argv[-1]
    sigs, names, img, sizes = load(gdir)
    count_here = collections.Counter(sigs.values())
    used = {v["name"] for v in names.values()}
    found = {}
    for sdir in sibs:
        ssigs, snames, simg, ssizes = load(sdir)
        count_sib = collections.Counter(ssigs.values())
        by_sig = {s: a for a, s in ssigs.items() if count_sib[s] == 1}
        for a, s in sigs.items():
            if a in names or a in found or count_here[s] != 1 or s not in by_sig:
                continue
            sa = by_sig[s]
            n = snames.get(sa)
            if not n or n["name"] in used:
                continue
            entry = dict(n)
            entry["evidence"] = "same body as %s %#x (Unity %s)%s" % (
                os.path.basename(sdir), sa, open(os.path.join(sdir, "unity.txt")).read().strip(),
                ("; there: " + n["evidence"]) if n.get("evidence") else "")
            found[a] = entry
            used.add(n["name"])
        # rule 2: same ordered named callees (names of both sides, incl. the ones just found)
        here_names = {**names, **found}
        # uniqueness is counted over every function, named or not
        cs_here = {a: callee_names(img, a, sizes[a], here_names) for a in sigs}
        cs_sib = {a: callee_names(simg, a, ssizes[a], snames) for a in ssigs}
        count_h = collections.Counter(v for v in cs_here.values() if len(v) >= 3)
        count_s = collections.Counter(v for v in cs_sib.values() if len(v) >= 3)
        by_calls = {v: a for a, v in cs_sib.items() if count_s.get(v) == 1}
        for a, v in cs_here.items():
            if a in here_names or count_h.get(v) != 1 or v not in by_calls:
                continue
            sa = by_calls[v]
            n = snames.get(sa)
            if not n or n["name"] in used or not 0.85 <= sizes[a] / ssizes[sa] <= 1.15:
                continue
            entry = dict(n)
            entry["evidence"] = "same %d named callees in order as %s %#x (Unity %s), size %d vs %d" % (
                len(v), os.path.basename(sdir), sa, open(os.path.join(sdir, "unity.txt")).read().strip(), sizes[a], ssizes[sa])
            found[a] = entry
            used.add(n["name"])
    json.dump({"%#x" % a: v for a, v in sorted(found.items())}, open(out, "w"), indent=1)
    print("names from sibling games (%s): %d" % (", ".join(os.path.basename(s) for s in sibs), len(found)))


if __name__ == "__main__":
    main()
