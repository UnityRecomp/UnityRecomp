"""What a translated method calls: the bl targets of its guest code, named
through methods.json (managed methods) and runtime_names.json (runtime), in
order, from the disassembly comments of build/GAME/recomp_gen.

usage: python tools/callees.py GAME METHOD_NAME_OR_0xADDR [...]
"""
import bisect, glob, json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    game = sys.argv[1]
    methods = json.load(open(os.path.join(ROOT, "jogos", game, "methods.json"), encoding="utf-8"))
    rows = sorted((m["addr"], m["name"]) for m in methods if m.get("addr"))
    keys = [r[0] for r in rows]
    names = {a: n for a, n in rows}
    rt = {}
    p = os.path.join(ROOT, "jogos", game, "runtime_names.json")
    if os.path.exists(p):
        rt = {int(k, 16): v["name"] for k, v in json.load(open(p, encoding="utf-8")).items()}
    src = sorted(glob.glob(os.path.join(ROOT, "build", game, "recomp_gen", "recomp_*.cpp")))

    def name_of(a):
        if a in names:
            return names[a]
        if a in rt:
            return rt[a]
        i = bisect.bisect_right(keys, a) - 1
        return "%s+0x%x" % (rows[i][1], a - rows[i][0]) if i >= 0 else hex(a)

    for q in sys.argv[2:]:
        if q.startswith("0x"):
            starts = [int(q, 16)]
        else:
            starts = [a for a, n in rows if n == q]
        for start in starts:
            i = bisect.bisect_right(keys, start)
            end = keys[i] if i < len(keys) else start + 0x2000
            print("== %s 0x%x-0x%x" % (names.get(start, hex(start)), start, end))
            rx = re.compile(r"//\s*([0-9a-f]+): (bl|b|blr|br) (#?0x[0-9a-f]+|x\d+)")
            for f in src:
                text = open(f, encoding="utf-8", errors="replace").read()
                if ("%x:" % start) not in text:
                    continue
                for m in rx.finditer(text):
                    a = int(m.group(1), 16)
                    if start <= a < end:
                        t = m.group(3)
                        if t.startswith("x"):
                            print("  %x: %s %s" % (a, m.group(2), t))
                        else:
                            tgt = int(t.lstrip("#"), 16)
                            if m.group(2) == "b" and start <= tgt < end:
                                continue
                            print("  %x: %s %s" % (a, m.group(2), name_of(tgt)))
                break


if __name__ == "__main__":
    main()
