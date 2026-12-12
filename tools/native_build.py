"""dur.bat native GAME LIB [--install DIR] [--jobs N]

Recompiles a generic ARM64 Android library of the game (lib/arm64-v8a/LIB of the
APK, any .so other than libil2cpp) into a Windows x64 DLL:

  1. analysis   tools/native_analyze.py: functions (FDE + symbols), PLT/GOT,
                relocations, static constructors, the call graph from the roots,
                the boundary with the Windows build of the same library (when
                there is one), libc imports, DWARF signatures
  2. LSDA       tools/recomp/lsda_elf.py --null-types (C++ exception tables)
  3. translate  tools/recomp/arm64_recomp.py --guest-eh (ARM64 -> C++)
  4. glue       tools/native_glue.py (exports, thunks, host adapters, .def)
  5. build      clang-cl + link.exe -> build/GAME/native/<lib>/<dll>
  6. validate   the DLL's export table: every root exported, every host
                export forwarded
  7. install    (--install DIR) the DLL, the host DLL under its new name and the
                .so (read as data at run time) into DIR\\native, keeping a backup
                of what it replaces

Configuration: jogos/GAME/native/<lib without .so>/native.json
  library    path of the .so inside jogos/GAME/apk
  dll        name of the DLL the game loads (P/Invoke module)
  host_dll   Windows build of the same library whose exports the DLL forwards
             (optional; relative to the repository root)
  host_name  file name the host DLL gets next to the new DLL
  headers    C headers declaring the host DLL's functions; include: their folders
  profile    API conventions for varargs and function tables ("lua")
  roots      "pinvoke": the game's P/Invoke entry points the .so exports and the
             host DLL lacks (jogos/GAME/methods.json); or a list of names
  dinamico   (hybrid tier, tests) functions left untranslated on purpose: a list
             of names, or {"aleatorio": PERCENT, "semente": N}. Exported roots and
             host-ABI functions are always translated. At run time
             UNITYRECOMP_HYBRID=fallback runs them with the dynamic tier
             (recomp/native/hybrid_tier.cpp, unicorn.dll next to the DLL).
"""
import concurrent.futures
import glob
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = [sys.executable, "-I"]
sys.path.insert(0, HERE)
CLANG = os.environ.get("UNITYRECOMP_CLANG_CL", r"C:\msys64\ucrt64\bin\clang-cl.exe")
OBJDUMP = os.environ.get("UNITYRECOMP_OBJDUMP", r"C:\msys64\ucrt64\bin\objdump.exe")


def run(*args):
    print(">", " ".join(os.path.basename(str(a)) if i < 2 else str(a) for i, a in enumerate(args[:6])), flush=True)
    r = subprocess.run(PY + [str(a) for a in args])
    if r.returncode:
        raise SystemExit("falhou: %s" % args[0])


def pinvoke_roots(game_dir, lib, host_dll):
    from native_analyze import Library, pe_exports
    methods = json.load(open(os.path.join(game_dir, "methods.json")))
    entry = {m["name"].split("::")[-1] for m in methods if m.get("flags", 0) & 0x2000}  # PinvokeImpl
    exports = Library(lib).exports
    host = pe_exports(host_dll) if host_dll else set()
    return sorted(n for n in entry if n in exports and n not in host)


def leave_untranslated(nd, an, spec):
    """Removes functions from functions_translate.json (hybrid tier tests): their
    callers then reach them through CallImport, which hands them to the dynamic tier."""
    import random
    ftp = os.path.join(nd, "functions_translate.json")
    ft = json.load(open(ftp))
    keep = set(an["exports_roots"].values()) | {int(a) for a in an["host_abi"]}
    cands = [f for f in ft["functions"] if f["addr"] not in keep]
    if isinstance(spec, dict):
        rnd = random.Random(spec.get("semente", 1))
        out = {f["addr"] for f in cands if rnd.random() * 100 < float(spec.get("aleatorio", 50))}
    else:
        out = {f["addr"] for f in cands if f["name"] in set(spec)}
    ft["functions"] = [f for f in ft["functions"] if f["addr"] not in out]
    json.dump(ft, open(ftp, "w"), indent=1)
    an["address_taken"] = [t for t in an["address_taken"] if t["addr"] not in out]
    json.dump(an, open(os.path.join(nd, "analysis.json"), "w"), indent=1)
    names = sorted(f["name"] for f in cands if f["addr"] in out)
    json.dump(names, open(os.path.join(nd, "dinamico.json"), "w"), indent=1)
    print("tier dinâmico: %d funções deixadas sem tradução: %s" % (len(names), ", ".join(names[:12])))
    return an


def compile_one(src, obj, flags):
    if os.path.exists(obj) and os.path.getmtime(obj) >= os.path.getmtime(src):
        deps_newer = False
        for h in flags[-1]:
            if os.path.getmtime(h) > os.path.getmtime(obj):
                deps_newer = True
                break
        if not deps_newer:
            return src, 0, ""
    r = subprocess.run([CLANG] + flags[:-1] + ["/c", src, "/Fo" + obj], capture_output=True, text=True, errors="replace")
    return src, r.returncode, r.stdout + r.stderr


def main():
    args = sys.argv[1:]
    if len(args) < 2:
        raise SystemExit(__doc__)
    game, libname = args[0], args[1]
    install = args[args.index("--install") + 1] if "--install" in args else None
    jobs = int(args[args.index("--jobs") + 1]) if "--jobs" in args else max(1, (os.cpu_count() or 4) - 2)
    base = libname[:-3] if libname.endswith(".so") else libname
    g = os.path.join(ROOT, "jogos", game)
    nd = os.path.join(g, "native", base)
    # --config FILE: a library outside jogos/ (tests/translator: the translator's own
    # test library). Analysis files go next to FILE, "library" is relative to it and
    # the build goes to --out (default: FILE's folder/out)
    if "--config" in args:
        cfg_path = os.path.abspath(args[args.index("--config") + 1])
        nd = os.path.dirname(cfg_path)
    else:
        cfg_path = os.path.join(nd, "native.json")
    if not os.path.exists(cfg_path):
        raise SystemExit("falta %s (veja tools/native_build.py)" % cfg_path)
    cfg = json.load(open(cfg_path))
    if "--config" in args:
        lib = os.path.join(nd, cfg["library"])
        out = os.path.abspath(args[args.index("--out") + 1]) if "--out" in args else os.path.join(nd, "out")
    else:
        lib = os.path.join(g, "apk", cfg["library"])
        out = os.path.join(ROOT, "build", game, "native", base)
    host_dll = os.path.join(ROOT, cfg["host_dll"]) if cfg.get("host_dll") else None
    rec = os.path.join(out, "recomp")
    glue = os.path.join(out, "glue")
    objs_dir = os.path.join(out, "obj")
    os.makedirs(objs_dir, exist_ok=True)
    t0 = time.time()

    # 1. analysis
    if not os.path.exists(os.path.join(nd, "functions.json")):
        run(os.path.join(HERE, "elf_functions.py"), lib, os.path.join(nd, "functions.json"))
    roots = cfg.get("roots", "pinvoke")
    if roots == "pinvoke":
        roots = pinvoke_roots(g, lib, host_dll)
    print("raízes (%d): %s" % (len(roots), ", ".join(roots)))
    cmd = [os.path.join(HERE, "native_analyze.py"), lib, nd, "--roots", ",".join(roots)]
    if host_dll:
        cmd += ["--host-dll", host_dll]
    run(*cmd)
    an = json.load(open(os.path.join(nd, "analysis.json")))
    dyn = cfg.get("dinamico")
    if dyn:
        an = leave_untranslated(nd, an, dyn)

    # 2. exception tables, 3. translation
    run(os.path.join(HERE, "recomp", "lsda_elf.py"), lib, os.path.join(nd, "functions.json"), os.path.join(nd, "lsda.json"),
        "--null-types")
    overrides = []
    for addr, sym in an["host_abi"].items():
        overrides += ["--override", "%x=%s" % (int(addr), sym)]
    split = max(4, len(an["translate"]) // 120)
    for old in glob.glob(os.path.join(rec, "recomp_[0-9][0-9][0-9].cpp")):
        n = int(os.path.basename(old)[7:10])
        if n >= split:  # a part of an earlier, larger split
            os.remove(old)
            stale = os.path.join(objs_dir, os.path.basename(old)[:-4] + ".obj")
            if os.path.exists(stale):
                os.remove(stale)
    run(os.path.join(HERE, "recomp", "arm64_recomp.py"), lib, os.path.join(nd, "functions_translate.json"), rec,
        "--all-functions", os.path.join(nd, "functions.json"), "--lsda", os.path.join(nd, "lsda.json"),
        "--guest-eh", "--split", str(split), *overrides)

    # 4. glue
    headers = [os.path.join(ROOT, h) for h in cfg.get("headers", [])]
    cmd = [os.path.join(HERE, "native_glue.py"), os.path.join(nd, "analysis.json"), lib, glue, "--dll", cfg["dll"]]
    if host_dll:
        cmd += ["--host-dll", host_dll, "--host-name", cfg["host_name"]]
    for h in headers:
        cmd += ["--header", h]
    if cfg.get("profile"):
        cmd += ["--profile", cfg["profile"]]
    run(*cmd)

    # 5. build
    runtime = os.path.join(ROOT, "recomp", "runtime")
    native = os.path.join(ROOT, "recomp", "native")
    includes = [runtime, native, os.path.join(ROOT, "recomp", "winbuild"), os.path.join(ROOT, "recomp", "xlat"), rec, glue,
                os.path.join(ROOT, "recomp", "thirdparty", "unicorn", "include")] + \
               [os.path.join(ROOT, i) for i in cfg.get("include", [])]
    flags = ["--target=x86_64-pc-windows-msvc", "/nologo", "/EHsc", "/MT", "/GS-", "/O1", "/std:c++17", "/Zi",
             "-Wno-everything", "/DNOMINMAX", "/D_CRT_SECURE_NO_WARNINGS", "-mcx16"] + ["/I" + i for i in includes]
    common_headers = glob.glob(os.path.join(runtime, "*.h")) + glob.glob(os.path.join(native, "*.h")) + \
        [os.path.join(rec, "recomp_decls.h")]
    sources = sorted(glob.glob(os.path.join(rec, "*.cpp"))) + [os.path.join(glue, "module_glue.cpp"),
        os.path.join(runtime, "elf_image.cpp"), os.path.join(native, "native_runtime.cpp"), os.path.join(native, "native_libc.cpp"),
        os.path.join(native, "hybrid_tier.cpp"), os.path.join(native, "native_android_api.cpp")]
    objs, failed = [], []
    t1 = time.time()
    with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
        futs = []
        for s in sources:
            o = os.path.join(objs_dir, os.path.splitext(os.path.basename(s))[0] + ".obj")
            objs.append(o)
            futs.append(ex.submit(compile_one, s, o, flags + [common_headers]))
        for f in concurrent.futures.as_completed(futs):
            src, rc, text = f.result()
            if rc:
                failed.append(src)
                print("==== FAIL", src, "\n", text[-4000:])
    if failed:
        raise SystemExit("%d fontes falharam" % len(failed))
    print("compilado: %d fontes (%.0fs)" % (len(sources), time.time() - t1))
    dll = os.path.join(out, cfg["dll"])
    libs = ["kernel32.lib", "user32.lib", "gdi32.lib", "opengl32.lib", "winmm.lib"]
    if host_dll:
        host_lib = os.path.join(objs_dir, os.path.splitext(cfg["host_name"])[0] + ".lib")
        r = subprocess.run(["lib.exe", "/nologo", "/def:" + os.path.join(glue, "host.def"), "/machine:x64", "/out:" + host_lib],
                           capture_output=True, text=True, errors="replace")
        if r.returncode:
            print(r.stdout, r.stderr)
            raise SystemExit("lib.exe falhou")
        libs.append(host_lib)
    r = subprocess.run(["link.exe", "/nologo", "/DLL", "/DEBUG", "/OPT:REF", "/MACHINE:X64", "/OUT:" + dll,
                        "/DEF:" + os.path.join(glue, "module.def"), "/MAP:" + dll + ".map"] + objs + libs,
                       capture_output=True, text=True, errors="replace")
    if r.returncode:
        print(r.stdout[-6000:], r.stderr[-2000:])
        raise SystemExit("link falhou")
    print("linkado %s (%.1f MB)" % (dll, os.path.getsize(dll) / 1e6))

    # 6. validate the export table
    from native_analyze import pe_exports
    exported = pe_exports(dll)
    missing = [n for n in an["exports_roots"] if n not in exported]
    host_n = len(pe_exports(host_dll)) if host_dll else 0
    if missing:
        raise SystemExit("exportações faltando: %s" % missing)
    print("validação: %d funções próprias exportadas; %d exportações no total (DLL host: %d)"
          % (len(an["exports_roots"]), len(exported), host_n))

    # 7. install
    if install:
        dst_native = os.path.join(install, "native")
        os.makedirs(dst_native, exist_ok=True)
        backup = os.path.join(install, "logs", "backup_native_" + time.strftime("%Y%m%d_%H%M%S"))
        target = os.path.join(install, cfg["dll"])
        if os.path.exists(target):
            os.makedirs(backup, exist_ok=True)
            shutil.copy2(target, backup)
            print("cópia de segurança:", os.path.join(backup, cfg["dll"]))
        if host_dll:
            shutil.copy2(host_dll, os.path.join(install, cfg["host_name"]))
        shutil.copy2(dll, target)
        shutil.copy2(lib, os.path.join(dst_native, os.path.basename(lib)))
        if cfg.get("dinamico") or cfg.get("hibrido"):
            shutil.copy2(os.path.join(ROOT, "recomp", "thirdparty", "unicorn", "lib", "unicorn.dll"), install)
        print("instalado em", install)
    print("dur native %s %s: %.0fs" % (game, libname, time.time() - t0))


if __name__ == "__main__":
    main()
