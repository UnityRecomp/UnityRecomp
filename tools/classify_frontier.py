"""Classifies every function of the binding frontier (frontier.json) by evidence
taken from the binary, instead of one crash at a time.

Classes:
  generated_in_frontier  already in the generated set (translated game code):
                         must never be a binding (fixed in runtime_frontier.py)
  generated_helper       non-registered IL2CPP output in the generated part of
                         .text (finally lambdas, inlined invokers, init helpers):
                         calls managed methods / generated code / codegen API
  native_plugin          native code in the generated part of .text reached only
                         from generated code (P/Invoke "__Internal" plugins):
                         plain C over libc, translated like the game code
  runtime_named          runtime function with a name (bound natively)
  runtime_unnamed        runtime function without a name: needs a binding
  review                 anything that does not fit (never promoted)

The generated part of .text is [start of .text, end of the last generated
function in .text]: the linker lays the IL2CPP output objects out before the
libil2cpp runtime objects (checked: no generated function after it, no named
runtime function inside it apart from out-of-line comdat copies). It never
extends past the first internal call implementation or exported il2cpp_* function:
those are the runtime whatever the generated set says, so nothing after them is promoted.

`dur.bat analyze` runs this with --apply and recomputes the frontier until nothing
is left to promote.

usage: python -I classify_frontier.py GAME [--apply [--no-backup]]
  --apply  adds generated_helper/native_plugin to generated.json (backup first)
"""
import argparse
import collections
import datetime
import json
import os
import re
import shutil
import sys

import capstone

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from elf_functions import Image  # noqa: E402

CODEGEN = re.compile(r"il2cpp_codegen|ClassInlines|_Z6IsInst|_Z9Castclass|_Z10SZArrayNew|UnBox|_Z5UnBox|Box|"
                     r"__clang_call_terminate|GenericStore|InitializeRuntimeMetadata|_Z11NullCheck")
EH = {"__cxa_begin_catch", "__cxa_end_catch", "_Unwind_Resume", "__cxa_allocate_exception", "__cxa_throw",
      "__cxa_rethrow", "__cxa_free_exception"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("game")
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--no-backup", action="store_true")
    args = ap.parse_args()
    G = os.path.join(ROOT, "jogos", args.game)
    J = lambda n: os.path.join(G, n)  # noqa: E731
    load = lambda n: json.load(open(J(n), encoding="utf-8-sig"))  # noqa: E731
    cfg = load("pipeline.json")
    img = Image(cfg["so"])
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    funcs = {f["addr"]: f for f in load("functions.json")["functions"]}
    gdoc = load("generated.json")
    gen = set(gdoc["generated"])
    named = load("runtime_names.json")
    names = {int(k, 16): v["name"] for k, v in named.items()}
    frontier = load("frontier.json")["frontier"]
    methods = {m["addr"]: m["name"] for m in load("methods.json") if m["addr"]}
    S = img.sections
    text0, text1 = S[".text"]
    gen_text_end = max((a + funcs[a]["size"] for a in gen if a in funcs and funcs[a]["sec"] == ".text"),
                       default=text0)
    dynsym = img.elf.get_section_by_name(".dynsym")
    # tiny bodies are skipped: the linker folds them with identical generated ones
    runtime = [int(k, 16) for k, v in named.items()
               if v.get("why") == "icall" and funcs.get(int(k, 16), {}).get("size", 0) >= 32]
    runtime += [s["st_value"] for s in dynsym.iter_symbols() if s.name.startswith("il2cpp_") and s["st_value"]]
    if runtime and min(runtime) < gen_text_end:
        print("generated part of .text clipped at the runtime: 0x%x -> 0x%x" % (gen_text_end, max(text0, min(runtime))))
        gen_text_end = max(text0, min(runtime))
    from elf_plt import plt_names
    plt = plt_names(img.elf)
    bindings = set()
    gl = os.path.join(ROOT, "build", args.game, "glue", "runtime_imports_gen.cpp")
    unbound = set()
    if os.path.exists(gl):
        src = open(gl, encoding="utf-8", errors="replace").read()
        bindings = {int(x, 16) for x in re.findall(r"RegisterImport\((0x[0-9a-f]+), (?!&Unbound)", src)}
        unbound = {int(x, 16) for x in re.findall(r"&Unbound<(0x[0-9a-f]+)>", src)}
    excluded = set()
    if os.path.exists(J("imports_excluded.txt")):
        excluded = {int(l.split()[0], 16) for l in open(J("imports_excluded.txt")) if l.strip()}

    # callers inside the generated code (for native_plugin evidence)
    def scan(a):
        f = funcs[a]
        calls, flags = [], set()
        for pc, size, mn, op in md.disasm_lite(img.read(a, f["size"]), a):
            if mn in ("bl", "b") and op.startswith("#0x"):
                t = int(op[1:], 16)
                if not a <= t < a + f["size"]:
                    calls.append(t)
            elif mn == "svc":
                flags.add("svc")
            elif mn in ("mrs", "msr"):
                flags.add("tpidr_el0" if "tpidr_el0" in op else "sysreg " + op)
        return calls, flags

    rows, counts = [], collections.Counter()
    for fr in frontier:
        a = fr["addr"]
        row = {"addr": hex(a), "size": fr.get("size"), "why": fr.get("why")}
        if a in gen:
            cls = "generated_in_frontier"
            row["method"] = methods.get(a, "")
        elif a in names or fr.get("name"):
            cls = "runtime_named"
            row["name"] = names.get(a) or fr.get("name")
            row["binding"] = "bound" if a in bindings else ("excluded" if a in excluded else
                                                            ("unbound" if a in unbound else "none"))
        elif text0 <= a < gen_text_end and a in funcs:
            calls, flags = scan(a)
            kinds = collections.Counter()
            for t in calls:
                if t in plt:
                    kinds["eh" if plt[t] in EH else "libc"] += 1
                elif t in gen:
                    kinds["generated"] += 1
                elif t in names and CODEGEN.search(names[t]):
                    kinds["codegen_api"] += 1
                elif t in names:
                    kinds["runtime_named"] += 1
                elif t < gen_text_end:
                    kinds["generated_region"] += 1
                else:
                    kinds["runtime_unnamed"] += 1
            row["calls"] = dict(kinds)
            row["flags"] = sorted(flags)
            bad = flags - {"tpidr_el0"}
            if bad:
                cls = "review"
            elif kinds["generated"] or kinds["codegen_api"] or kinds["eh"] and not kinds["libc"]:
                cls = "generated_helper"
            elif kinds["libc"] and not kinds["runtime_named"] and not kinds["runtime_unnamed"]:
                cls = "native_plugin"
            elif not calls or set(kinds) <= {"generated_region", "runtime_unnamed"}:
                # only other generated-region code and unnamed runtime helpers that
                # the frontier analysis translates (pure): generated code layout
                cls = "generated_helper"
            else:
                cls = "review"
        else:
            cls = "runtime_unnamed"
        row["class"] = cls
        counts[cls] += 1
        rows.append(row)

    out = J("frontier_classes.json")
    json.dump({"generated_text_end": hex(gen_text_end), "counts": dict(counts), "functions": rows},
              open(out, "w", encoding="utf-8"), indent=1)
    print("generated part of .text: 0x%x-0x%x" % (text0, gen_text_end))
    print("frontier functions:", len(frontier), dict(counts))
    for r in rows:
        if r["class"] in ("review", "runtime_unnamed", "native_plugin"):
            print("  %-16s %s %s %s %s" % (r["class"], r["addr"], r.get("size"), r.get("why"), r.get("calls", "")))
    by_binding = collections.Counter(r["binding"] for r in rows if r["class"] == "runtime_named")
    print("named runtime bindings:", dict(by_binding))
    print("report:", out)
    promote = {int(r["addr"], 16): r["class"] for r in rows if r["class"] in ("generated_helper", "native_plugin")}
    if not args.apply:
        print("dry run: %d functions would join the generated set" % len(promote))
        return 0
    if not promote:
        print("nothing to promote")
        return 0
    if not args.no_backup:
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        bak = J("generated.json") + ".bak_classify_" + stamp
        shutil.copy2(J("generated.json"), bak)
        print("backup:", bak)
    gdoc["generated"] = sorted(gen | set(promote))
    gdoc.setdefault("outside_section", {}).update({str(a): c for a, c in promote.items()})
    tmp = J("generated.json") + ".tmp"
    json.dump(gdoc, open(tmp, "w"))
    os.replace(tmp, J("generated.json"))
    print("promoted %d functions to the generated set:" % len(promote), dict(collections.Counter(promote.values())))
    if not args.no_backup:
        print("next: elf_interface.py + runtime_frontier.py (tools/refrontier.py), then dur.bat translate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
