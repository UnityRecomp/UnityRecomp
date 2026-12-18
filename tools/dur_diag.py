"""dur.bat diag [VERSAO_UNITY]: builds and runs the diagnostic executable
(tests/diag/dur_diag.cpp) and writes reports/diag/dur_diag.{json,md}.

  1. reference vectors with texture2ddecoder (tools/diag_vectors.py, without -I)
  2. dur_diag.exe: the ETC/EAC decoder and its detour (recomp/winbuild/texture_decode_compat.cpp),
     linked with the native x64 build of tests/translator/casos.cpp (reference of the
     translated test DLL)
  3. run against the official Windows player of VERSAO_UNITY (default 2018.4.12f1) and the
     translated test DLL of dur.bat test-tradutor (when built)
  4. the JNI bridge tests (dur.bat test-jni) when a JDK is present, summarised
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain  # noqa: E402

CLANG_CL = toolchain.clang_cl()


def main():
    ver = sys.argv[1] if len(sys.argv) > 1 else "2018.4.12f1"
    out = os.path.join(ROOT, "build", "diag")
    rep = os.path.join(ROOT, "reports", "diag")
    os.makedirs(out, exist_ok=True)
    os.makedirs(rep, exist_ok=True)
    vectors = os.path.join(out, "vetores.bin")
    # texture2ddecoder is a user package of one of the installed interpreters (not
    # necessarily the first python on PATH inside the MSVC environment)
    cands = [sys.executable]
    w = subprocess.run(["where", "python"], capture_output=True, text=True)
    cands += [l.strip() for l in w.stdout.splitlines() if l.strip() and "WindowsApps" not in l]
    py = next((c for c in cands if subprocess.run([c, "-c", "import texture2ddecoder"], capture_output=True).returncode == 0), None)
    if py is None:
        print("aviso: nenhum Python com texture2ddecoder (pip install --user texture2ddecoder): etc_decoder sem referência")
    else:
        if os.path.exists(vectors):
            os.remove(vectors)
        r = subprocess.run([py, os.path.join(HERE, "diag_vectors.py"), vectors], capture_output=True, text=True)
        print(r.stdout.strip() or r.stderr.strip()[-800:])
    exe = os.path.join(out, "dur_diag.exe")
    common = ["/nologo", "/O2", "/EHsc", "/MT", "/std:c++17", "-Wno-everything", "/DNOMINMAX", "/utf-8"]
    objs = []
    for src, extra, obj in ((os.path.join(ROOT, "tests", "diag", "dur_diag.cpp"), ["/I" + os.path.join(ROOT, "recomp", "runtime")], "dur_diag.obj"),
                            (os.path.join(ROOT, "recomp", "runtime", "recomp_log.cpp"), [], "recomp_log.obj"),
                            (os.path.join(ROOT, "tests", "translator", "casos.cpp"), ["/DDT_PREFIX=ref_", "-ffp-contract=off"], "casos_ref.obj")):
        o = os.path.join(out, obj)
        r = subprocess.run([CLANG_CL] + common + extra + ["/c", src, "/Fo" + o], capture_output=True, text=True, errors="replace")
        if r.returncode:
            raise SystemExit("compilação falhou (%s):\n%s" % (src, (r.stdout + r.stderr)[-3000:]))
        objs.append(o)
    r = subprocess.run(["link.exe", "/nologo", "/OUT:" + exe] + objs, capture_output=True, text=True, errors="replace")
    if r.returncode:
        raise SystemExit("link falhou:\n" + (r.stdout + r.stderr)[-3000:])
    player = os.path.join(ROOT, "unity", ver, "windowsstandalonesupport", "Variations", "win64_nondevelopment_il2cpp")
    trad = os.path.join(ROOT, "build", "tradutor_teste", "out")
    js = os.path.join(rep, "dur_diag.json")
    cmd = [exe, vectors, player, "--json", js] + (["--tradutor", trad] if os.path.exists(os.path.join(trad, "durtradutor.dll")) else [])
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", cwd=out)
    print(r.stdout)
    if not os.path.exists(js):
        raise SystemExit("dur_diag.exe não gravou o resultado (código %d): %s" % (r.returncode, r.stderr[-1500:]))
    doc = json.load(open(js, encoding="utf-8", errors="replace"))

    # JNI bridge tests (no game): summary of tools/test_jni.py
    jni = subprocess.run([sys.executable, "-I", os.path.join(HERE, "test_jni.py")], capture_output=True, text=True, errors="replace")
    lines = (jni.stdout + jni.stderr).splitlines()
    ok_n = sum(1 for l in lines if l.strip().startswith("ok "))
    bad = [l.strip() for l in lines if l.strip().startswith(("FAIL", "fail "))]
    doc["testes"].append({"nome": "jni", "status": "PASS" if jni.returncode == 0 and not bad else "FAIL",
                          "detalhe": "dur.bat test-jni: %d verificações ok, %d falhas%s" % (ok_n, len(bad), (": " + "; ".join(bad[:5])) if bad else "")})
    print("%-5s %-12s %s" % (doc["testes"][-1]["status"], "jni", doc["testes"][-1]["detalhe"]))
    doc["unity"] = ver
    doc["gerado"] = time.strftime("%Y-%m-%d %H:%M:%S")
    json.dump(doc, open(js, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    md = ["# Diagnóstico dos componentes (dur.bat diag)\n", "Gerado em %s; player oficial Unity %s.\n" % (doc["gerado"], ver),
          "| Teste | Status | Detalhe |", "|---|---|---|"]
    for t in doc["testes"]:
        md.append("| %s | **%s** | %s |" % (t["nome"], t["status"], t["detalhe"].replace("|", "\\|")))
    open(os.path.join(rep, "dur_diag.md"), "w", encoding="utf-8").write("\n".join(md) + "\n")
    fails = sum(1 for t in doc["testes"] if t["status"] == "FAIL")
    print("relatório: reports/diag/dur_diag.md (%d FAIL)" % fails)
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
