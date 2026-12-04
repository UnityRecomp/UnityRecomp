"""Recomputes only the interface and the binding frontier of a game after the
generated set changed (tools/classify_frontier.py --apply), without the rest
of `dur.py analyze` (which would also redo the function table, the metadata,
the generated set and the runtime names, overwriting manual work).

Same steps as the end of dur.py analyze: elf_interface.py, functions_gen.json,
runtime_frontier.py. Backs up interface.json, functions_gen.json and
frontier.json first and prints what changed in the frontier.

usage: python -I refrontier.py GAME
"""
import datetime
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def main():
    game = sys.argv[1]
    G = os.path.join(ROOT, "jogos", game)
    J = lambda n: os.path.join(G, n)  # noqa: E731
    cfg = json.load(open(J("pipeline.json")))
    so = cfg["so"]
    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    for n in ("interface.json", "functions_gen.json", "frontier.json"):
        if os.path.exists(J(n)):
            shutil.copy2(J(n), J(n) + ".bak_refrontier_" + stamp)
    old = json.load(open(J("frontier.json")))
    py = [sys.executable, "-I"]
    subprocess.run(py + [os.path.join(HERE, "elf_interface.py"), so, J("interface.json"), J("functions.json"),
                         J("generated.json")], check=True)
    gen = set(json.load(open(J("generated.json")))["generated"])
    f = json.load(open(J("functions.json")))
    for x in f["functions"]:
        if x["addr"] in gen and x["sec"] == ".text":
            x["sec"] = "gen.text"
    json.dump(f, open(J("functions_gen.json"), "w"))
    subprocess.run(py + [os.path.join(HERE, "runtime_frontier.py"), so, J("functions_gen.json"), J("interface.json"),
                         J("runtime_names.json"), J("frontier.json"), "--exclude", J("imports_excluded.txt")], check=True)
    new = json.load(open(J("frontier.json")))
    of = {x["addr"] for x in old["frontier"]}
    nf = {x["addr"]: x for x in new["frontier"]}
    print("frontier: %d -> %d (removed %d, added %d); translated runtime: %d -> %d" % (
        len(of), len(nf), len(of - set(nf)), len(set(nf) - of), len(old["translate"]), len(new["translate"])))
    for a in sorted(set(nf) - of):
        print("  added 0x%x %s %s" % (a, nf[a].get("name"), nf[a].get("why")))
    print("backups: *.bak_refrontier_" + stamp)


if __name__ == "__main__":
    main()
