"""Translator self-test (dur.bat test-tradutor): ARM64 -> x86-64 validated with the
project's own test functions, no game involved.

  1. tests/translator/casos.cpp -> libdurtradutor.so (Android NDK, ARM64, -O2 -g)
  2. dur native pipeline (tools/native_build.py --config) -> durtradutor.dll
  3. the same casos.cpp compiled natively for x64 (exports ref_*) + harness.cpp
     -> tradutor_teste.exe
  4. every case run through both builds with the same inputs, compared bit for bit
  5. translator coverage (instructions without translation) from the log

Output: build/tradutor_teste/ (resultado.json, translate.log, the DLL and the .exe).
usage: python -I translator_selftest.py [--random N]   (run through dur.bat: needs the MSVC env)
"""
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
NDK = os.environ.get("ANDROID_NDK_HOME") or os.environ.get("ANDROID_NDK_ROOT") or os.path.join(ROOT, "deps", "ndk", "android-ndk-r27c")
NDK_BIN = os.path.join(NDK, "toolchains", "llvm", "prebuilt", "windows-x86_64", "bin")
CLANG_CL = os.environ.get("UNITYRECOMP_CLANG_CL", r"C:\msys64\ucrt64\bin\clang-cl.exe")
SRC = os.path.join(ROOT, "tests", "translator")
OUT = os.path.join(ROOT, "build", "tradutor_teste")


def sh(cmd, log=None, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", **kw)
    if log:
        with open(log, "w", encoding="utf-8") as f:
            f.write(r.stdout + r.stderr)
    return r


def main():
    randoms = sys.argv[sys.argv.index("--random") + 1] if "--random" in sys.argv else "400"
    os.makedirs(OUT, exist_ok=True)
    so = os.path.join(OUT, "libdurtradutor.so")

    # 1. ARM64 library
    r = sh([os.path.join(NDK_BIN, "clang++.exe"), "--target=aarch64-linux-android24", "-O2", "-g", "-fPIC", "-shared",
            "-ffp-contract=off", "-fno-fast-math", "-static-libstdc++", "-Wl,--build-id",
            os.path.join(SRC, "casos.cpp"), "-o", so])
    if r.returncode:
        raise SystemExit("NDK falhou:\n" + r.stderr[-3000:])
    nm = sh([os.path.join(NDK_BIN, "llvm-nm.exe"), "-D", "--defined-only", so]).stdout
    roots = sorted(l.split()[-1] for l in nm.splitlines() if l.split() and l.split()[-1].startswith("dt_"))
    print("1. ARM64: %s (%d funções exportadas)" % (os.path.relpath(so, ROOT), len(roots)))

    # 2. translation through the dur native pipeline
    json.dump({"library": "libdurtradutor.so", "dll": "durtradutor.dll", "roots": roots},
              open(os.path.join(OUT, "native.json"), "w"), indent=1)
    for stale in ("functions.json", "analysis.json", "functions_translate.json", "lsda.json"):
        if os.path.exists(os.path.join(OUT, stale)):
            os.remove(os.path.join(OUT, stale))      # the library was rebuilt: analyse again
    tlog = os.path.join(OUT, "translate.log")
    r = sh([sys.executable, "-I", os.path.join(HERE, "native_build.py"), "_teste", "libdurtradutor.so",
            "--config", os.path.join(OUT, "native.json"), "--out", os.path.join(OUT, "out")], tlog)
    if r.returncode:
        raise SystemExit("tradução falhou (veja %s)" % tlog)
    text = open(tlog, encoding="utf-8").read()
    m = re.search(r"functions: (\d+)\s+fully translated: (\d+)\s+instructions: (\d+)", text)
    unsupported = {}
    for u in re.finditer(r"unsupported\s+(\d+)\s+(\S+)", text):
        unsupported[u.group(2)] = unsupported.get(u.group(2), 0) + int(u.group(1))
    dll_dir = os.path.join(OUT, "out")
    os.makedirs(os.path.join(dll_dir, "native"), exist_ok=True)
    shutil.copy2(so, os.path.join(dll_dir, "native", "libdurtradutor.so"))
    print("2. tradução: %s funções, %s totalmente traduzidas, %s instruções; sem tradução: %s"
          % (m.group(1), m.group(2), m.group(3), unsupported or "nenhuma") if m else "2. tradução: (sem resumo no log)")

    # 3. native x64 reference + harness
    exe = os.path.join(OUT, "tradutor_teste.exe")
    common = ["/nologo", "/O2", "/EHsc", "/MT", "/std:c++17", "-ffp-contract=off", "-Wno-everything"]
    objs = []
    for src, extra, obj in ((os.path.join(SRC, "casos.cpp"), ["/DDT_PREFIX=ref_"], "casos_ref.obj"),
                            (os.path.join(SRC, "harness.cpp"), [], "harness.obj")):
        o = os.path.join(OUT, obj)
        r = sh([CLANG_CL] + common + extra + ["/c", src, "/Fo" + o])
        if r.returncode:
            raise SystemExit("x64 falhou (%s):\n%s" % (src, (r.stdout + r.stderr)[-3000:]))
        objs.append(o)
    r = sh(["link.exe", "/nologo", "/OUT:" + exe] + objs)
    if r.returncode:
        raise SystemExit("link falhou:\n" + (r.stdout + r.stderr)[-3000:])
    print("3. referência x64 + harness: %s" % os.path.relpath(exe, ROOT))

    # 4. run
    res = os.path.join(OUT, "resultado.json")
    r = subprocess.run([exe, dll_dir, "--json", res, "--random", randoms], capture_output=True, text=True, errors="replace")
    print(r.stdout)
    if not os.path.exists(res):
        raise SystemExit("o harness não gravou resultado (código %d)\n%s" % (r.returncode, r.stderr[-2000:]))
    doc = json.load(open(res))
    doc["traducao"] = {"funcoes": int(m.group(1)) if m else None, "totalmente_traduzidas": int(m.group(2)) if m else None,
                       "instrucoes": int(m.group(3)) if m else None, "sem_traducao": unsupported}
    json.dump(doc, open(res, "w"), indent=1, ensure_ascii=False)
    print("resultado: %s" % os.path.relpath(res, ROOT))
    sys.exit(1 if doc["fail"] else 0)


if __name__ == "__main__":
    main()
