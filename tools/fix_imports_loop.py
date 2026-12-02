"""Generates the runtime import bindings and compiles them; every binding that
does not compile becomes a reporting stub (listed in the exclusion file),
until the file compiles. Run inside the MSVC environment.

usage: python -I fix_imports_loop.py GAME.so runtime_names.json callimport_targets.txt LIBIL2CPP_DIR out.cpp
           exclude.txt -- <cl flags...>
"""
import os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    so, names, targets, L, out_cpp, excl = sys.argv[1:7]
    flags = sys.argv[sys.argv.index("--") + 1:]
    for rnd in range(12):
        r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "gen_runtime_imports.py"), so, names, targets, L,
                            out_cpp, "--exclude", excl], capture_output=True, text=True)
        print(r.stdout.strip())
        src = open(out_cpp, encoding="utf-8").read().split("\n")
        obj = out_cpp + ".test.obj"
        c = subprocess.run(["cl.exe"] + flags + ["/c", out_cpp, "/Fo" + obj], capture_output=True, text=True,
                           errors="replace")
        if c.returncode == 0:
            print("compiles after %d round(s)" % (rnd + 1))
            return
        bad = set()
        base = os.path.basename(out_cpp).lower()
        for line in (c.stdout + c.stderr).splitlines():
            # errors in our file, or notes pointing at the binding that
            # instantiated a failing template
            m = re.match(r"\s*(.+?)\((\d+)\)\s*: (?:fatal )?(?:error|note)", line) or \
                re.search(r"([A-Za-z]:\\[^()]*?" + re.escape(base) + r")\((\d+)\)", line, re.I)
            if m and os.path.basename(m.group(1)).lower() == base:
                ln = int(m.group(2)) - 1
                a = re.search(r"RegisterImport\((0x[0-9a-f]+)", src[ln]) if ln < len(src) else None
                if a:
                    bad.add((a.group(1), src[ln].split("//")[-1].strip()))
        if not bad:
            print("\n".join((c.stdout + c.stderr).splitlines()[:30]))
            raise SystemExit("errors outside binding lines")
        with open(excl, "a") as f:
            for a, why in sorted(bad):
                f.write("%s %s\n" % (a, why))
        print("round %d: %d bindings moved to stubs" % (rnd + 1, len(bad)))
    raise SystemExit("did not converge")


if __name__ == "__main__":
    main()
