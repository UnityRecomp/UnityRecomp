"""Hybrid tier self-test (dur.bat test-hibrido): static translation + dynamic
translation (Unicorn) in the same module, validated with the translator's own
test library (tests/translator/casos.cpp, the project's code, no game).

Configurations (each one runs the differential harness, bit for bit against
native x64, and the benchmark tests/hybrid/bench.cpp):

  estatico     every function translated, hybrid tier off (reference)
  dinamico     the same DLL, UNITYRECOMP_HYBRID=dyn: every function runs in Unicorn
  misto50      DLL built with ~50% of the internal functions left untranslated,
               UNITYRECOMP_HYBRID=fallback (static <-> dynamic calls both ways)
  misto100     every internal function untranslated (only the exported roots and
               the host C++ ABI are static), UNITYRECOMP_HYBRID=fallback
  sem_hibrido  misto50 without the hybrid tier: must stop with the old fatal
               message (proves the fallback is what runs the missing code)

Output: build/hibrido/resultado.json and reports/hibrido/HIBRIDO_RESULTADO.md
usage: python -I hybrid_selftest.py [--so-medir] [--ms N]   (via dur.bat: needs the MSVC env)
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain  # noqa: E402

CLANG_CL = toolchain.clang_cl()
BASE = os.path.join(ROOT, "build", "tradutor_teste")
OUT = os.path.join(ROOT, "build", "hibrido")
UNICORN = os.path.join(ROOT, "recomp", "thirdparty", "unicorn", "lib", "unicorn.dll")


def sh(cmd, log=None, env=None, timeout=1800):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", env=env, timeout=timeout)
    if log:
        with open(log, "w", encoding="utf-8") as f:
            f.write(r.stdout + r.stderr)
    return r


def build_variant(name, spec):
    d = os.path.join(OUT, name)
    os.makedirs(d, exist_ok=True)
    shutil.copy2(os.path.join(BASE, "libdurtradutor.so"), d)
    cfg = json.load(open(os.path.join(BASE, "native.json")))
    cfg["dinamico"] = spec
    json.dump(cfg, open(os.path.join(d, "native.json"), "w"), indent=1)
    for stale in ("functions.json", "analysis.json", "functions_translate.json", "lsda.json"):
        p = os.path.join(d, stale)
        if os.path.exists(p):
            os.remove(p)
    log = os.path.join(d, "build.log")
    r = sh([sys.executable, "-I", os.path.join(HERE, "native_build.py"), "_teste", "libdurtradutor.so", "--config",
            os.path.join(d, "native.json"), "--out", os.path.join(d, "out")], log)
    if r.returncode:
        raise SystemExit("build %s falhou (veja %s)" % (name, log))
    os.makedirs(os.path.join(d, "out", "native"), exist_ok=True)
    shutil.copy2(os.path.join(BASE, "libdurtradutor.so"), os.path.join(d, "out", "native"))
    shutil.copy2(UNICORN, os.path.join(d, "out"))
    names = json.load(open(os.path.join(d, "dinamico.json")))
    total = len(json.load(open(os.path.join(BASE, "functions_translate.json")))["functions"])
    return os.path.join(d, "out"), names, total


def build_bench():
    exe = os.path.join(OUT, "hibrido_bench.exe")
    obj = os.path.join(OUT, "bench.obj")
    r = sh([CLANG_CL, "/nologo", "/O2", "/EHsc", "/MT", "/std:c++17", "-Wno-everything", "/c",
            os.path.join(ROOT, "tests", "hybrid", "bench.cpp"), "/Fo" + obj])
    if r.returncode:
        raise SystemExit("bench.cpp falhou:\n" + (r.stdout + r.stderr)[-3000:])
    r = sh(["link.exe", "/nologo", "/OUT:" + exe, obj, os.path.join(BASE, "casos_ref.obj")])
    if r.returncode:
        raise SystemExit("link do bench falhou:\n" + (r.stdout + r.stderr)[-3000:])
    return exe


def load(p):
    try:
        return json.load(open(p))
    except (OSError, ValueError):
        return {}


def run_config(label, dll_dir, mode, bench, ms, randoms):
    env = dict(os.environ)
    env.pop("UNITYRECOMP_HYBRID", None)
    if mode:
        env["UNITYRECOMP_HYBRID"] = mode
    d = os.path.join(OUT, "execucoes", label)
    os.makedirs(d, exist_ok=True)
    stats = os.path.join(d, "hibrido_stats.json")
    if os.path.exists(stats):
        os.remove(stats)
    env["UNITYRECOMP_HYBRID_STATS"] = stats
    res = os.path.join(d, "harness.json")
    t0 = time.time()
    r = sh([os.path.join(BASE, "tradutor_teste.exe"), dll_dir, "--json", res, "--random", str(randoms)],
           os.path.join(d, "harness.txt"), env=env)
    wall = time.time() - t0
    h = load(res)
    br = os.path.join(d, "bench.json")
    sh([bench, dll_dir, "--ms", str(ms), "--json", br], os.path.join(d, "bench.txt"), env=env)
    b = load(br)
    st = load(stats) or None
    out = {"config": label, "modo": mode or "desligado", "harness": {"pass": h.get("pass"), "fail": h.get("fail"), "execucoes": h.get("execucoes")},
           "falhas": [c["caso"] + ": " + (c.get("primeira") or "") for c in h.get("resultados", []) if c.get("status") == "FAIL"],
           "segundos_harness": round(wall, 2), "bench": b.get("casos", []), "bench_diferentes": b.get("diferentes"),
           "contadores_ultimo_processo": st}
    print("%-12s harness %s PASS / %s FAIL (%.1fs); bench: %s casos, %s diferentes"
          % (label, out["harness"]["pass"], out["harness"]["fail"], wall, len(out["bench"]), out["bench_diferentes"]))
    return out


def main():
    ms = int(sys.argv[sys.argv.index("--ms") + 1]) if "--ms" in sys.argv else 300
    os.makedirs(OUT, exist_ok=True)
    if not os.path.exists(os.path.join(BASE, "out", "durtradutor.dll")):
        raise SystemExit("rode antes: dur.bat test-tradutor")
    shutil.copy2(UNICORN, os.path.join(BASE, "out"))
    bench = build_bench()
    variants = {}
    if "--so-medir" not in sys.argv:
        for name, spec in (("misto50", {"aleatorio": 50, "semente": 7}), ("misto100", {"aleatorio": 100, "semente": 1})):
            t0 = time.time()
            variants[name] = build_variant(name, spec)
            print("build %s: %d de %d funções sem tradução (%.0fs)" % (name, len(variants[name][1]), variants[name][2],
                                                                     time.time() - t0))
    else:
        for name in ("misto50", "misto100"):
            d = os.path.join(OUT, name)
            variants[name] = (os.path.join(d, "out"), json.load(open(os.path.join(d, "dinamico.json"))),
                              len(json.load(open(os.path.join(BASE, "functions_translate.json")))["functions"]))
    runs = [run_config("estatico", os.path.join(BASE, "out"), None, bench, ms, 400),
            run_config("dinamico", os.path.join(BASE, "out"), "dyn", bench, ms, 400),
            run_config("misto50", variants["misto50"][0], "fallback", bench, ms, 400),
            run_config("misto100", variants["misto100"][0], "fallback", bench, ms, 400),
            run_config("sem_hibrido", variants["misto50"][0], None, bench, max(50, ms // 6), 20)]
    doc = {"data": time.strftime("%Y-%m-%d %H:%M"), "variantes": {k: {"sem_traducao": v[1], "funcoes": v[2]}
                                                                  for k, v in variants.items()}, "execucoes": runs}
    json.dump(doc, open(os.path.join(OUT, "resultado.json"), "w"), indent=1, ensure_ascii=False)
    write_report(doc)
    ok = all(r["harness"]["fail"] == 0 for r in runs if r["config"] != "sem_hibrido")
    sys.exit(0 if ok else 1)


def write_report(doc):
    rep = os.path.join(ROOT, "reports", "hibrido")
    os.makedirs(rep, exist_ok=True)
    L = ["# Tier híbrido — resultado do autoteste", "", "Gerado por `dur.bat test-hibrido` em %s." % doc["data"], "",
         "| configuração | modo | harness (PASS/FAIL) | casos do bench iguais ao x64 |", "|---|---|---|---|"]
    for r in doc["execucoes"]:
        n = len(r["bench"])
        eq = sum(1 for c in r["bench"] if c.get("igual"))
        L.append("| %s | %s | %s / %s | %d/%d |" % (r["config"], r["modo"], r["harness"]["pass"], r["harness"]["fail"], eq, n))
    L += ["", "## Tempo por chamada (ns; razão sobre o x64 nativo)", ""]
    names = [c["caso"] for c in doc["execucoes"][0]["bench"]]
    cfgs = [r for r in doc["execucoes"] if r["bench"]]
    L.append("| caso | x64 | " + " | ".join(r["config"] for r in cfgs) + " |")
    L.append("|---|---|" + "---|" * len(cfgs))
    for nme in names:
        row = [nme]
        base = next((c["ns_x64"] for c in cfgs[0]["bench"] if c["caso"] == nme), 0)
        row.append("%.0f" % base)
        for r in cfgs:
            c = next((c for c in r["bench"] if c["caso"] == nme), None)
            row.append("%.0f (%.1fx)" % (c["ns_modulo"], c["razao"]) if c else "-")
        L.append("| " + " | ".join(row) + " |")
    L += ["", "## Falhas", ""]
    for r in doc["execucoes"]:
        for f in r["falhas"]:
            L.append("- %s: %s" % (r["config"], f[:300]))
    L += ["", "## Funções deixadas sem tradução nos builds mistos", ""]
    for k, v in doc["variantes"].items():
        L.append("- %s: %d de %d (%s)" % (k, len(v["sem_traducao"]), v["funcoes"], ", ".join(v["sem_traducao"][:10]) + " ..."))
    open(os.path.join(rep, "HIBRIDO_RESULTADO.md"), "w", encoding="utf-8").write("\n".join(L) + "\n")


if __name__ == "__main__":
    main()
