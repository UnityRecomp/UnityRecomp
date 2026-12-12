"""Hybrid architecture, platform test (dur.bat test-hibrido-android): the project's
own Android ARM64 library (tests/hybrid/teste_android.cpp, NDK) run on Windows
through the module pipeline, in three configurations:

  estatico   every function translated ahead of time, hybrid tier off
  dinamico   same DLL, UNITYRECOMP_HYBRID=dyn: all guest code in Unicorn
  misto      DLL built with every internal function untranslated
             (only the exports are static), UNITYRECOMP_HYBRID=fallback

Tests (each in its own process; the guest checks itself and returns 0x600D):
  relocs     ELF relocations: pointer tables, vtables, globals
  tls        thread_local (ELF TLS, API 29) + destructors, per-thread values
  threads    pthread mutex/cond/join, producer-consumer, atomics
  callbacks  guest -> host function pointer, host -> guest (qsort, pthread_once)
  files      mkdir/fopen/fread/fseek/stat/opendir/rename/unlink/rmdir + /data/data
  jni        a real JVM (JDK): JNI_OnLoad + RegisterNatives, guest -> Java, Java -> guest
  gles       EGL pbuffer + GLES 3 shaders/VAO/VBO/draw/readback + glTexImage2D
  audio      AAudio blocking writes (waveOut, muted), frames consumed by the device
  input      a host window's key/mouse messages -> Android key codes/motion actions

Output: build/hibrido/android/resultado.json, reports/hibrido/HIBRIDO_ANDROID.md
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
NDK = os.environ.get("ANDROID_NDK_HOME") or os.environ.get("ANDROID_NDK_ROOT") or os.path.join(ROOT, "deps", "ndk", "android-ndk-r27c")
NDK_BIN = os.path.join(NDK, "toolchains", "llvm", "prebuilt", "windows-x86_64", "bin")
CLANG_CL = os.environ.get("UNITYRECOMP_CLANG_CL", r"C:\msys64\ucrt64\bin\clang-cl.exe")
SRC = os.path.join(ROOT, "tests", "hybrid")
OUT = os.path.join(ROOT, "build", "hibrido", "android")
UNICORN = os.path.join(ROOT, "recomp", "thirdparty", "unicorn", "lib", "unicorn.dll")
TESTS = ["relocs", "tls", "threads", "callbacks", "files", "jni", "gles", "audio", "input"]


def sh(cmd, log=None, env=None, timeout=1800, cwd=None):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", env=env, timeout=timeout, cwd=cwd)
    if log:
        with open(log, "w", encoding="utf-8") as f:
            f.write(r.stdout + r.stderr)
    return r


def jdk():
    javac = shutil.which("javac")
    if not javac:
        raise SystemExit("javac não encontrado (JDK)")
    home = os.path.dirname(os.path.dirname(os.path.realpath(javac)))
    return home


def build_so():
    so = os.path.join(OUT, "libhibrido_teste.so")
    r = sh([os.path.join(NDK_BIN, "clang++.exe"), "--target=aarch64-linux-android29", "-O2", "-g", "-fPIC", "-shared",
            "-static-libstdc++", "-Wl,--build-id", os.path.join(SRC, "teste_android.cpp"), "-o", so,
            "-lEGL", "-lGLESv3", "-laaudio", "-llog"])
    if r.returncode:
        raise SystemExit("NDK falhou:\n" + r.stderr[-3000:])
    nm = sh([os.path.join(NDK_BIN, "llvm-nm.exe"), "-D", "--defined-only", so]).stdout
    roots = sorted(l.split()[-1] for l in nm.splitlines() if l.split() and
                   (l.split()[-1].startswith("ht_") or l.split()[-1] == "JNI_OnLoad"))
    needed = sh([os.path.join(NDK_BIN, "llvm-readelf.exe"), "-d", so]).stdout
    print("1. ARM64: %s, %d exportações; NEEDED: %s" % (os.path.relpath(so, ROOT), len(roots),
          ", ".join(re.findall(r"Shared library: \[([^\]]+)\]", needed))))
    return so, roots


def build_module(name, so, roots, dyn=None):
    d = os.path.join(OUT, name)
    os.makedirs(d, exist_ok=True)
    shutil.copy2(so, d)
    cfg = {"library": "libhibrido_teste.so", "dll": "hibrido_teste.dll", "roots": roots}
    if dyn:
        cfg["dinamico"] = dyn
    json.dump(cfg, open(os.path.join(d, "native.json"), "w"), indent=1)
    for stale in ("functions.json", "analysis.json", "functions_translate.json", "lsda.json"):
        if os.path.exists(os.path.join(d, stale)):
            os.remove(os.path.join(d, stale))
    log = os.path.join(d, "build.log")
    r = sh([sys.executable, "-I", os.path.join(HERE, "native_build.py"), "_teste", "libhibrido_teste.so", "--config",
            os.path.join(d, "native.json"), "--out", os.path.join(d, "out")], log)
    if r.returncode:
        raise SystemExit("build %s falhou (veja %s)" % (name, log))
    out = os.path.join(d, "out")
    os.makedirs(os.path.join(out, "native"), exist_ok=True)
    shutil.copy2(so, os.path.join(out, "native"))
    shutil.copy2(UNICORN, out)
    text = open(log, encoding="utf-8", errors="replace").read()
    m = re.search(r"functions: (\d+)\s+fully translated: (\d+)", text)
    left = json.load(open(os.path.join(d, "dinamico.json"))) if dyn else []
    print("2. módulo %s: %s; sem tradução de propósito: %d" % (name, m.group(0) if m else "?", len(left)))
    return out, len(left)


def build_host(home):
    exe = os.path.join(OUT, "hibrido_android.exe")
    obj = os.path.join(OUT, "host.obj")
    inc = os.path.join(home, "include")
    r = sh([CLANG_CL, "/nologo", "/O2", "/EHsc", "/MT", "/std:c++17", "-Wno-everything", "/I" + inc,
            "/I" + os.path.join(inc, "win32"), "/I" + os.path.join(ROOT, "recomp", "native"), "/c",
            os.path.join(SRC, "teste_android_host.cpp"), "/Fo" + obj])
    if r.returncode:
        raise SystemExit("host falhou:\n" + (r.stdout + r.stderr)[-3000:])
    r = sh(["link.exe", "/nologo", "/OUT:" + exe, obj, "user32.lib", "kernel32.lib"])
    if r.returncode:
        raise SystemExit("link do host falhou:\n" + (r.stdout + r.stderr)[-3000:])
    classes = os.path.join(OUT, "classes")
    os.makedirs(classes, exist_ok=True)
    r = sh([os.path.join(home, "bin", "javac.exe"), "-d", classes, os.path.join(SRC, "java", "dur", "hibrido", "Teste.java")])
    if r.returncode:
        raise SystemExit("javac falhou:\n" + r.stderr[-2000:])
    print("3. host %s; classes Java em %s" % (os.path.relpath(exe, ROOT), os.path.relpath(classes, ROOT)))
    return exe, classes


def run(exe, dll_dir, label, mode, test, classes, jvm):
    env = dict(os.environ)
    env.pop("UNITYRECOMP_HYBRID", None)
    if mode:
        env["UNITYRECOMP_HYBRID"] = mode
    d = os.path.join(OUT, "execucoes", label)
    tmp = os.path.join(d, "tmp_" + test)
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp, exist_ok=True)
    stats = os.path.join(d, "stats_%s.json" % test)
    env["UNITYRECOMP_HYBRID_STATS"] = stats
    log = os.path.join(d, "%s.txt" % test)
    t0 = time.time()
    try:
        r = sh([exe, dll_dir, test, "--tmp", tmp, "--classes", classes, "--jvm", jvm], log, env=env, timeout=300)
        rc, text = r.returncode, r.stdout + r.stderr
    except subprocess.TimeoutExpired:
        rc, text = -1, "TIMEOUT"
    m = re.search(r"RESULT (\S+) (0x[0-9a-f]+) ([\d.]+)", text)
    fatal = re.findall(r"FATAL: (.*)", text)
    res = {"teste": test, "status": "PASS" if rc == 0 and m and m.group(2) == "0x600d" else "FAIL",
           "codigo": m.group(2) if m else None, "ms": float(m.group(3)) if m else None, "rc": rc,
           "segundos_processo": round(time.time() - t0, 2), "fatal": fatal[:1]}
    try:
        res["hibrido"] = json.load(open(stats))
    except (OSError, ValueError):
        res["hibrido"] = None
    if res["status"] == "FAIL" and not fatal:
        res["saida"] = text[-600:]
    return res


def main():
    os.makedirs(OUT, exist_ok=True)
    home = jdk()
    jvm = os.path.join(home, "bin", "server", "jvm.dll")
    so, roots = build_so()
    configs = [("estatico", None, build_module("estatico", so, roots)[0]),
               ("dinamico", "dyn", None),
               ("misto", "fallback", build_module("misto", so, roots, {"aleatorio": 100, "semente": 1})[0])]
    configs[1] = ("dinamico", "dyn", configs[0][2])
    exe, classes = build_host(home)
    only = sys.argv[sys.argv.index("--so") + 1].split(",") if "--so" in sys.argv else TESTS
    results = []
    for label, mode, dll_dir in configs:
        for t in only:
            r = run(exe, dll_dir, label, mode, t, classes, jvm)
            r["config"] = label
            results.append(r)
            print("%-9s %-10s %s %s %s" % (label, t, r["status"], r["codigo"],
                                           ("%.1f ms" % r["ms"]) if r["ms"] is not None else (r["fatal"] or r.get("saida", ""))[:200]))
    doc = {"data": time.strftime("%Y-%m-%d %H:%M"), "exportacoes": roots, "resultados": results}
    json.dump(doc, open(os.path.join(OUT, "resultado.json"), "w"), indent=1, ensure_ascii=False)
    rep = os.path.join(ROOT, "reports", "hibrido")
    os.makedirs(rep, exist_ok=True)
    L = ["# Tier híbrido — biblioteca Android própria", "", "Gerado por `dur.bat test-hibrido-android` em %s." % doc["data"],
         "", "| teste | " + " | ".join(c[0] for c in configs) + " |", "|---|" + "---|" * len(configs)]
    for t in only:
        row = [t]
        for c in configs:
            r = next(x for x in results if x["teste"] == t and x["config"] == c[0])
            row.append("%s%s" % (r["status"], " (%.1f ms)" % r["ms"] if r["ms"] is not None else ""))
        L.append("| " + " | ".join(row) + " |")
    L += ["", "## Falhas", ""]
    for r in results:
        if r["status"] != "PASS":
            L.append("- %s/%s: código %s %s" % (r["config"], r["teste"], r["codigo"], (r["fatal"] or [r.get("saida", "")])[0][:300]))
    open(os.path.join(rep, "HIBRIDO_ANDROID.md"), "w", encoding="utf-8").write("\n".join(L) + "\n")
    print("relatório: reports\\hibrido\\HIBRIDO_ANDROID.md")
    sys.exit(0 if all(r["status"] == "PASS" for r in results) else 1)


if __name__ == "__main__":
    main()
