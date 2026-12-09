"""Names the runtime functions of a game's stripped Android libil2cpp.so by
matching them against libil2cpp built from the same Unity sources with
symbols (tools/build_ref_arm64.py).

Anchors: exported dynamic symbols and PLT imports (named on both sides) and
functions whose referenced string literals are unique on both sides. Names
then propagate along call lists: when a matched pair calls the same number
of functions between two known anchors, the unknown calls pair up in order.

usage: python -I match_runtime_elf.py GAME.so functions.json REF_OBJ_DIR out.json [--report interface.json]
"""
import glob, json, os, re, struct, sys, collections, difflib
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image

R_CALL26, R_JUMP26 = 283, 282
R_ADR_PAGE, R_ADD_LO12 = 275, 277
MIN_STR = 4
ref_order = {}

md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)

BRANCHES = {"b", "bl", "cbz", "cbnz", "tbz", "tbnz", "adr", "adrp"}


def body(code, addr, limit=24):
    """Normalized instruction text of a small function: branch targets and
    page-relative immediates masked, so the same source compiled by two
    clangs and linked at two addresses compares equal."""
    out, paged = [], set()
    for a, s, mn, op in md.disasm_lite(code, addr):
        ops = [x.strip() for x in op.split(",")]
        if mn in BRANCHES or mn.startswith("b."):
            ops = ["#T" if o.startswith("#") else o for o in ops]
            if mn == "adrp":
                paged.add(ops[0])
        elif paged and any(o.strip("[]!") in paged for o in ops[1:]):
            ops = [re.sub(r"#0x[0-9a-f]+|#\d+", "#L", o) for o in ops]
        out.append(mn + " " + ",".join(ops))
        if len(out) >= limit:
            break
    return tuple(out)


# ---- reference side ------------------------------------------------------------

def load_reference(objdir):
    funcs = {}  # name -> {"calls": [...], "strings": set, "size": n, "obj": file}
    for path in sorted(glob.glob(os.path.join(objdir, "*.o"))):
        with open(path, "rb") as f:
            e = ELFFile(f)
            secs = list(e.iter_sections())
            symtab = e.get_section_by_name(".symtab")
            if not symtab:
                continue
            syms = list(symtab.iter_symbols())
            # string literal content by (section index, offset)
            strdata = {}
            for i, s in enumerate(secs):
                if s.name.startswith(".rodata.str") or s.name.startswith(".rodata"):
                    strdata[i] = s.data() if s["sh_type"] != "SHT_NOBITS" else b""
            by_sec = collections.defaultdict(list)
            for s in syms:
                if s["st_info"]["type"] == "STT_FUNC" and isinstance(s["st_shndx"], int) and s["st_size"]:
                    by_sec[s["st_shndx"]].append(s)
            relocs = collections.defaultdict(list)
            for rs in secs:
                if isinstance(rs, RelocationSection):
                    relocs[rs["sh_info"]].extend(rs.iter_relocations())

            def cstring(sec_index, off):
                d = strdata.get(sec_index)
                if not d or off >= len(d):
                    return None
                end = d.find(b"\0", off)
                if end < 0 or end - off < MIN_STR or end - off > 300:
                    return None
                try:
                    return d[off:end].decode("utf-8")
                except UnicodeDecodeError:
                    return None

            for shndx, fs in by_sec.items():
                rl = sorted(relocs.get(shndx, []), key=lambda r: r["r_offset"])
                for s in fs:
                    lo, hi = s["st_value"], s["st_value"] + s["st_size"]
                    calls, strings = [], set()
                    for r in rl:
                        if not lo <= r["r_offset"] < hi:
                            continue
                        t = r["r_info_type"]
                        tsym = syms[r["r_info_sym"]]
                        if t in (R_CALL26, R_JUMP26):
                            name = tsym.name
                            if tsym["st_info"]["type"] == "STT_SECTION":
                                name = None
                            if name and not (tsym["st_shndx"] == shndx and lo <= tsym["st_value"] < hi):
                                calls.append(name)
                        elif t == R_ADR_PAGE:
                            if tsym["st_info"]["type"] == "STT_SECTION" or tsym.name.startswith(".L"):
                                sidx = tsym["st_shndx"] if isinstance(tsym["st_shndx"], int) else None
                                if sidx is not None:
                                    st = cstring(sidx, tsym["st_value"] + r["r_addend"])
                                    if st:
                                        strings.add(st)
                    if s.name not in funcs:
                        code = secs[shndx].data()[lo:hi] if secs[shndx]["sh_type"] != "SHT_NOBITS" else b""
                        funcs[s.name] = {"calls": calls, "strings": strings, "size": s["st_size"],
                                         "obj": os.path.basename(path), "body": body(code, 0)}
                        ref_order[s.name] = len(ref_order)
    return funcs


# ---- game side -------------------------------------------------------------------

def load_game(so, table):
    img = Image(so)
    e = img.elf
    text0, text1 = img.sections[".text"]
    ro0, ro1 = img.sections[".rodata"]
    dynsym = e.get_section_by_name(".dynsym")
    names = {}
    for s in dynsym.iter_symbols():
        if s["st_shndx"] != "SHN_UNDEF" and s["st_value"] and s["st_info"]["type"] == "STT_FUNC":
            names.setdefault(s["st_value"], s.name)
    from elf_plt import plt_names
    plt = plt_names(e)
    funcs = {}
    for f in table:
        if f["sec"] != ".text":
            continue
        a, n = f["addr"], f["size"]
        calls, strings = [], set()
        regs = {}
        for addr, size, mn, op in md.disasm_lite(img.read(a, n), a):
            if mn in ("bl", "b") and op.startswith("#0x"):
                t = int(op[1:], 16)
                if not a <= t < a + n:
                    calls.append(t)
            elif mn == "adrp":
                ops = [x.strip() for x in op.split(",")]
                regs[ops[0]] = int(ops[1][1:], 16)
            elif mn == "add":
                ops = [x.strip() for x in op.split(",")]
                if len(ops) == 3 and ops[1] in regs and ops[2].startswith("#"):
                    va = regs[ops[1]] + int(ops[2][1:], 16)
                    if ro0 <= va < ro1:
                        raw = img.read(va, 300)
                        end = raw.find(b"\0")
                        if end >= MIN_STR:
                            try:
                                strings.add(raw[:end].decode("utf-8"))
                            except UnicodeDecodeError:
                                pass
        funcs[a] = {"calls": calls, "strings": strings, "size": n, "body": body(img.read(a, min(n, 96)), a)}
    return funcs, names, plt


# ---- matching ----------------------------------------------------------------------

def main():
    so, table_path, objdir, out_path = sys.argv[1:5]
    report = sys.argv[sys.argv.index("--report") + 1] if "--report" in sys.argv else None
    table = json.load(open(table_path))["functions"]
    ref = load_reference(objdir)
    game, exports, plt = load_game(so, table)
    print("reference functions:", len(ref), " game .text functions:", len(game))

    g2r, r2g = {}, {}

    def consistent(g, r):
        """Callees known on both sides must agree, and the call counts be close."""
        cg, cr = game[g]["calls"], ref[r]["calls"]
        if abs(len(cg) - len(cr)) > max(1, len(cr) // 4):
            return False
        known = [label_g(t) for t in cg if label_g(t)]
        rs = set(cr)
        return all(k in rs for k in known)

    def pair(g, r, why):
        if g in g2r or r in r2g or r not in ref:
            return False
        if why.split(":")[0] in ("gap", "order", "calls") and not consistent(g, r):
            return False
        g2r[g] = (r, why)
        r2g[r] = g
        return True

    for a, n in exports.items():
        if a in game:
            pair(a, n, "export")
    print("anchored by exports:", len(g2r))

    # unique string sets
    def key(sset):
        return tuple(sorted(sset))
    rk = collections.defaultdict(list)
    for n, f in ref.items():
        if f["strings"]:
            rk[key(f["strings"])].append(n)
    gk = collections.defaultdict(list)
    for a, f in game.items():
        if f["strings"]:
            gk[key(f["strings"])].append(a)
    for k, ns in rk.items():
        if len(ns) == 1 and len(gk.get(k, [])) == 1:
            pair(gk[k][0], ns[0], "strings")
    print("after unique strings:", len(g2r))

    def label_g(t):
        if t in plt:
            return plt[t]
        if t in g2r:
            return g2r[t][0]
        return None

    game_sorted = sorted(game)
    game_index = {a: i for i, a in enumerate(game_sorted)}

    def align_all_objects():
        """Pairs the unknown functions between anchors of the same object when
        both gaps have the same length (objects are contiguous in link order,
        functions in source order)."""
        by_obj = collections.defaultdict(list)
        for g, (r, _) in g2r.items():
            by_obj[ref[r]["obj"]].append(g)
        added = 0
        for obj, gs in by_obj.items():
            rnames = sorted((n for n, f in ref.items() if f["obj"] == obj), key=lambda n: ref_order[n])
            rpos = {n: i for i, n in enumerate(rnames)}
            anchors = sorted((game_index[g], rpos[g2r[g][0]]) for g in gs if g2r[g][0] in rpos)
            # keep anchors monotonic in both sequences
            mono, last_r = [], -1
            for gi, ri in anchors:
                if ri > last_r:
                    mono.append((gi, ri))
                    last_r = ri
            for (g0, r0), (g1, r1) in zip(mono, mono[1:]):
                if g1 - g0 == r1 - r0 and g1 - g0 > 1:
                    for k in range(1, g1 - g0):
                        if pair(game_sorted[g0 + k], rnames[r0 + k], "gap:" + obj):
                            added += 1
                elif g1 - g0 > 1 and r1 - r0 > 1 and (g1 - g0) <= 64 and (r1 - r0) <= 96:
                    # unequal gaps (the linker dropped unused functions):
                    # align by normalized instruction bodies
                    ga = [game_sorted[i] for i in range(g0 + 1, g1)]
                    ra = [rnames[i] for i in range(r0 + 1, r1)]
                    sm = difflib.SequenceMatcher(None, [game[a]["body"] for a in ga],
                                                 [ref[n]["body"] for n in ra], autojunk=False)
                    gcount = collections.Counter(game[a]["body"] for a in ga)
                    rcount = collections.Counter(ref[n]["body"] for n in ra)
                    for tag, i1, i2, j1, j2 in sm.get_opcodes():
                        if tag == "equal":
                            for k in range(i2 - i1):
                                b = game[ga[i1 + k]]["body"]
                                # only bodies that identify the function in both gaps
                                # (lone `b` thunks are all alike)
                                if gcount[b] == 1 and rcount[b] == 1 and pair(ga[i1 + k], ra[j1 + k], "body:" + obj):
                                    added += 1
                    if len(ga) <= len(ra):
                        added += align_subsequence(ga, ra, obj)
        return added

    def similarity(g, r):
        """How well game function g fits reference function r (bodies must be
        equal); for lone forwarding thunks, compare what they forward to."""
        if game[g]["body"] != ref[r]["body"]:
            return None
        gc, rc = game[g]["calls"], ref[r]["calls"]
        if len(gc) == 1 and len(rc) == 1 and len(game[g]["body"]) <= 3:
            t, c = gc[0], rc[0]
            if t in plt or c not in ref or t not in game:
                return 0.5 if (t in plt) == (c not in ref) else None
            known = label_g(t)
            if known:
                return 3.0 if known == c else None
            # what the two thunks forward to must look alike: same call count,
            # close size and, above all, similar instructions
            a, b = game[t]["size"], ref[c]["size"]
            ratio = min(a, b) / max(a, b, 1)
            same = difflib.SequenceMatcher(None, game[t]["body"], ref[c]["body"], autojunk=False).ratio()
            if ratio < 0.5 or same < 0.6 or abs(len(game[t]["calls"]) - len(ref[c]["calls"])) > 2:
                return None
            return same + ratio
        return 1.0

    def align_subsequence(ga, ra, obj):
        """Game functions are a subsequence of the reference ones (the linker
        only drops): best monotonic assignment by similarity, paired only
        when every game function finds a place."""
        m, n = len(ga), len(ra)
        NEG = float("-inf")
        best = [[NEG] * (n + 1) for _ in range(m + 1)]
        for j in range(n + 1):
            best[0][j] = 0.0
        for i in range(1, m + 1):
            for j in range(i, n + 1):
                skip = best[i][j - 1]
                s = similarity(ga[i - 1], ra[j - 1])
                take = best[i - 1][j - 1] + s if s is not None and best[i - 1][j - 1] != NEG else NEG
                best[i][j] = max(skip, take)
        if best[m][n] == NEG:
            return 0
        pairs, i, j = [], m, n
        while i > 0:
            s = similarity(ga[i - 1], ra[j - 1])
            if s is not None and best[i - 1][j - 1] != NEG and abs(best[i][j] - (best[i - 1][j - 1] + s)) < 1e-9:
                pairs.append((ga[i - 1], ra[j - 1]))
                i, j = i - 1, j - 1
            else:
                j -= 1
        added = 0
        for g, r in pairs:
            if pair(g, r, "subseq:" + obj):
                added += 1
        return added

    def global_bodies():
        """Functions of 6+ instructions whose normalized body is unique on both sides."""
        rb = collections.defaultdict(list)
        for n, f in ref.items():
            if len(f["body"]) >= 6:
                rb[f["body"]].append(n)
        gb = collections.defaultdict(list)
        for a, f in game.items():
            if len(f["body"]) >= 6:
                gb[f["body"]].append(a)
        added = 0
        for b, gs in gb.items():
            if len(gs) == 1 and len(rb.get(b, [])) == 1 and pair(gs[0], rb[b][0], "body"):
                added += 1
        return added

    def partial_callees():
        """An unnamed function whose callees, where known, sit at the same
        positions in exactly one unnamed reference function of the same
        call count and similar size."""
        by_len = collections.defaultdict(list)
        for n, f in ref.items():
            if n not in r2g and len(f["calls"]) >= 3:
                by_len[len(f["calls"])].append(n)
        added = 0
        for g, f in game.items():
            if g in g2r or len(f["calls"]) < 3:
                continue
            labels = [label_g(t) for t in f["calls"]]
            known = [(i, l) for i, l in enumerate(labels) if l]
            if len(known) < 1 or len(known) == len(labels):
                continue
            cands = [n for n in by_len.get(len(labels), [])
                     if all(ref[n]["calls"][i] == l for i, l in known)
                     and 0.5 <= f["size"] / max(ref[n]["size"], 1) <= 2.0]
            if len(cands) == 1 and pair(g, cands[0], "partial"):
                added += 1
        return added

    # Objects keep their functions in source order and the linker keeps object
    # order, so a run of game functions lines up with one object's functions
    # (minus those the linker dropped). Align by size class and call labels.
    def align_object(obj, start, end):
        rnames = [n for n, f in ref.items() if f["obj"] == obj]
        rnames.sort(key=lambda n: ref_order.get(n, 0))
        gaddrs = sorted(a for a in game if start <= a < end)

        def sig_r(n):
            f = ref[n]
            return (min(f["size"] // 4, 40), tuple(f["calls"][:2]))

        def sig_g(a):
            f = game[a]
            return (min(f["size"] // 4, 40), tuple(label_g(t) or "?" for t in f["calls"][:2]))
        sm = difflib.SequenceMatcher(None, [sig_g(a) for a in gaddrs], [sig_r(n) for n in rnames], autojunk=False)
        n0 = len(g2r)
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal" or (tag == "replace" and i2 - i1 == j2 - j1):
                for k in range(i2 - i1):
                    pair(gaddrs[i1 + k], rnames[j1 + k], "order:" + obj)
        return len(g2r) - n0

    changed = True
    rounds = 0
    while changed:
        changed = False
        rounds += 1
        # reverse: an unmatched function whose callees are all named, with a
        # call list found in exactly one unmatched reference function
        by_calls = collections.defaultdict(list)
        for n, f in ref.items():
            if n not in r2g and f["calls"]:
                by_calls[tuple(f["calls"])].append(n)
        for g, f in game.items():
            if g in g2r or not f["calls"]:
                continue
            labels = [label_g(t) for t in f["calls"]]
            if None in labels:
                continue
            cands = by_calls.get(tuple(labels), [])
            if len(cands) == 1 and 0.5 <= f["size"] / max(ref[cands[0]]["size"], 1) <= 2.0:
                if pair(g, cands[0], "callees"):
                    changed = True
        # thunk rule: a matched function that only forwards (one call on both
        # sides, small) names its target
        for g, (r, _) in list(g2r.items()):
            cg, cr = game[g]["calls"], ref[r]["calls"]
            if len(cg) == 1 and len(cr) == 1 and game[g]["size"] <= 24 and ref[r]["size"] <= 24:
                t, n = cg[0], cr[0]
                if t in game and t not in g2r and n in ref and n not in r2g:
                    g2r[t] = (n, "thunk")
                    r2g[n] = t
                    changed = True
        for g, (r, _) in list(g2r.items()):
            cg = game[g]["calls"]
            cr = ref[r]["calls"]
            a = [label_g(t) or ("?g%d" % i) for i, t in enumerate(cg)]
            b = list(cr)
            sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
            ops = sm.get_opcodes()
            for tag, i1, i2, j1, j2 in ops:
                if tag == "replace" and (i2 - i1) == (j2 - j1):
                    for k in range(i2 - i1):
                        t, n = cg[i1 + k], cr[j1 + k]
                        if t in plt or label_g(t):
                            continue
                        if t in game and n in ref and pair(t, n, "calls"):
                            changed = True
        n_gap = align_all_objects()
        if not n_gap and not changed:
            n_gap = global_bodies() + partial_callees()
        if n_gap:
            changed = True
        print("round %d: %d matched (%d by object gaps)" % (rounds, len(g2r), n_gap))
        if rounds > 30:
            break
        if not changed and "--blocks" in sys.argv and not getattr(main, "blocks_done", False):
            main.blocks_done = True
            for spec in sys.argv[sys.argv.index("--blocks") + 1].split(";"):
                obj, rng = spec.split("@")
                s, e = (int(x, 16) for x in rng.split("-"))
                print("  aligned %s: %d" % (obj, align_object(obj, s, e)))
            changed = True

    out = {"%#x" % g: {"name": r, "why": why} for g, (r, why) in sorted(g2r.items())}
    # Identical code folding: the game's linker may merge reference functions
    # with the same machine code into one address (il2cpp 2022's void
    # il2cpp_codegen_initialize_runtime_metadata and its void*-returning
    # _inline twin are both "b InitializeRuntimeMetadata"). Callers of the
    # folded address may use the return value, so a void binding leaves x0
    # holding the argument. Record the twins: gen_runtime_imports picks the
    # one whose declaration returns a value.
    shape = collections.defaultdict(list)
    for n, f in ref.items():
        # whole body compared, same object file, and forwarding to the same
        # callees (an empty "ret" body says nothing about the host's version)
        if f.get("body") and f["calls"] and f["size"] <= 4 * len(f["body"]):
            shape[(f.get("obj"), f["size"], tuple(f["body"]), tuple(f["calls"]))].append(n)
    for g, (r, why) in g2r.items():
        f = ref[r]
        if not f.get("body") or not f["calls"] or f["size"] > 4 * len(f["body"]):
            continue
        tw = [n for n in shape[(f.get("obj"), f["size"], tuple(f["body"]), tuple(f["calls"]))] if n != r and n not in r2g]
        if tw:
            out["%#x" % g]["twins"] = sorted(tw)
    json.dump(out, open(out_path, "w"), indent=1)
    if report:
        iface = json.load(open(report))
        tx = [t for t in iface["targets"] if t["where"] == "text"]
        named = [t for t in tx if t["addr"] in g2r]
        print("interface targets named: %d / %d (calls covered: %d / %d)" % (
            len(named), len(tx), sum(t["calls"] + t["tail"] for t in named),
            sum(t["calls"] + t["tail"] for t in tx)))


if __name__ == "__main__":
    main()
