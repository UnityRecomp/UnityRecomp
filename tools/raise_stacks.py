"""Maps the exception traces of DUR_TRACE_RAISE=1 to the game's methods.

  throw NS.Class host-rva 0x.. < 0x..   (managed exceptions thrown on the host:
                                          Unity icalls, native libil2cpp)
  raise Class at 0x.. < 0x..            (raises from translated code: guest addresses)

Host RVAs go through build/GAME/GameAssembly.map (translated functions are named
f_<guest address>), guest addresses through jogos/GAME/methods.json.

usage: python tools/raise_stacks.py GAME [unityrecomp_recomp.log]   (default: run/GAME/unityrecomp_recomp.log)
"""
import bisect, json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_map(path):
    rows, base = [], 0x180000000
    rx = re.compile(r"^\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s", re.I)
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if "Preferred load address is" in line:
                base = int(line.split()[-1], 16)
                continue
            m = rx.match(line)
            if m:
                rows.append((int(m.group(2), 16) - base, m.group(1)))
    rows.sort()
    return [r[0] for r in rows], rows


def load_methods(path):
    rows = sorted((int(m["addr"]), m["name"]) for m in json.load(open(path, encoding="utf-8")) if m.get("addr"))
    return [r[0] for r in rows], rows


def nearest(keys, rows, a):
    i = bisect.bisect_right(keys, a) - 1
    return rows[i] if i >= 0 else (0, "?")


def main():
    game = sys.argv[1]
    log = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "run", game, "unityrecomp_recomp.log")
    mk, mrows = load_map(os.path.join(ROOT, "build", game, "GameAssembly.map"))
    gk, grows = load_methods(os.path.join(ROOT, "jogos", game, "methods.json"))

    def guest(a):
        start, name = nearest(gk, grows, a)
        return "%s+0x%x" % (name, a - start)

    def host(rva):
        start, sym = nearest(mk, mrows, rva)
        m = re.match(r"\?f_([0-9a-f]+)@recomp@@", sym)
        if m:
            return guest(int(m.group(1), 16))
        return re.sub(r"@.*", "", sym.lstrip("?")) + "+0x%x" % (rva - start)

    for line in open(log, encoding="utf-8", errors="replace"):
        line = line.rstrip()
        m = re.search(r"\bthrow (\S+) host-rva (.*)", line)
        if m:
            print("throw", m.group(1))
            for a in re.findall(r"0x[0-9a-f]+", m.group(2)):
                print("    " + host(int(a, 16)))
            continue
        m = re.search(r"\braise (\S*) ?at (.*)", line)
        if m:
            print("raise", m.group(1) or "?")
            for a in re.findall(r"0x[0-9a-f]+", m.group(2)):
                print("    " + guest(int(a, 16)))


if __name__ == "__main__":
    main()
