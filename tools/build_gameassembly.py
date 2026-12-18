"""Builds GameAssembly.dll for Windows x64: Unity's libil2cpp (from the
editor's sources, same version as the game), Boehm GC, zlib, the recomp
runtime and glue, and -- when given -- the translated game code.

Run inside the MSVC environment (tools\\vsenv.cmd), e.g. through build.bat.

usage: python -I build_gameassembly.py --unity-il2cpp DIR --game-config FILE.cpp
           --out BUILD_DIR [--recomp DIR ...] [--jobs N] [--clang-cl PATH]

Objects are cached: a source is recompiled only when it or the flags
changed (the flags are hashed into the object directory name).
"""
import argparse, concurrent.futures as cf, glob, hashlib, os, subprocess, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RUNTIME = os.path.join(ROOT, "recomp", "runtime")
WINBUILD = os.path.join(ROOT, "recomp", "winbuild")
XLAT = os.path.join(ROOT, "recomp", "xlat")

EXCLUDED_OS = ("Posix", "WinRT", "Android", "Emscripten", "Lumin", "WindowsGames", "OSX")


def libil2cpp_sources(L):
    out = []
    for p in glob.glob(os.path.join(L, "libil2cpp", "**", "*.cpp"), recursive=True):
        rel = os.path.relpath(p, os.path.join(L, "libil2cpp")).replace("\\", "/")
        parts = rel.split("/")
        if parts[0] in ("debugger", "mono-runtime"):
            continue
        if parts[0] == "os" and len(parts) > 2 and parts[1] in EXCLUDED_OS:
            continue
        if rel.startswith("os/c-api/tests/"):
            continue
        if rel == "metadata/FieldLayout.cpp":
            continue  # replaced by field_layout_clang_abi.cpp
        out.append(p)
    return sorted(out)



def available_memory():
    import ctypes

    class MemoryStatus(ctypes.Structure):
        _fields_ = [
            ("length", ctypes.c_uint32),
            ("load", ctypes.c_uint32),
            ("total", ctypes.c_uint64),
            ("available", ctypes.c_uint64),
            ("page", ctypes.c_uint64),
            ("page_available", ctypes.c_uint64),
            ("virtual", ctypes.c_uint64),
            ("virtual_available", ctypes.c_uint64),
            ("extended", ctypes.c_uint64)
        ]

    state = MemoryStatus()
    state.length = ctypes.sizeof(state)

    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(
        ctypes.byref(state)
    ):
        raise ctypes.WinError()

    return state.available


def memory_jobs(requested):
    try:
        free = available_memory()
    except (OSError, AttributeError):
        return max(1, min(requested, 4))

    reserve = 2 * (1024 ** 3)
    per_job = 1280 * (1024 ** 2)

    limit = max(1, (free - reserve) // per_job)
    return max(1, min(requested, limit))


def migrate_translated_objs(old_root, compiler, flags, sources, odir, log):
    """After the repository folder moved (DUR_OBJ_MIGRATE_FROM=old root): the
    object cache is keyed by absolute paths, so translated objects (hours of /O1
    for the big games, no source paths inside) are hard-linked under their new
    names instead of recompiled. Only translated groups; everything else rebuilds."""
    new_root = ROOT.rstrip("\\/")
    old_root = os.path.abspath(old_root).rstrip("\\/")
    old = lambda s: s.replace(new_root, old_root)
    old_key = hashlib.sha1((old(compiler) + " " + " ".join(old(f) for f in flags)).encode()).hexdigest()[:10]
    old_dir = os.path.join(os.path.dirname(odir), os.path.basename(odir).rsplit("-", 1)[0] + "-" + old_key)
    if not os.path.isdir(old_dir):
        print(f"  migrate: no cache {os.path.basename(old_dir)} for the old root")
        return
    os.makedirs(odir)
    moved = 0
    for src in sources:
        base = os.path.splitext(os.path.basename(src))[0]
        old_stem = hashlib.sha1(old(os.path.abspath(src)).encode()).hexdigest()[:8] + "_" + base
        new_stem = hashlib.sha1(os.path.abspath(src).encode()).hexdigest()[:8] + "_" + base
        for suffix in (".obj", "_O0.obj"):
            a = os.path.join(old_dir, old_stem + suffix)
            if os.path.exists(a):
                os.link(a, os.path.join(odir, new_stem + suffix))
                moved += 1
    print(f"  migrate: {moved} translated objects from {os.path.basename(old_dir)}")
    log.write(f"migrate: {moved} objects {old_dir} -> {odir}\n")


def compile_group(name, compiler, flags, sources, out_root, jobs, log, fast_missing=False):
    key = hashlib.sha1((compiler + " " + " ".join(flags)).encode()).hexdigest()[:10]
    odir = os.path.join(out_root, "obj", f"{name}-{key}")
    if name.startswith("recomp-") and not os.path.isdir(odir) and os.getenv("DUR_OBJ_MIGRATE_FROM"):
        migrate_translated_objs(os.getenv("DUR_OBJ_MIGRATE_FROM"), compiler, flags, sources, odir, log)
    os.makedirs(odir, exist_ok=True)
    objs, todo = [], []

    def game_requires_no_opt(src):
        return name == 'recomp-recomp_gen' and os.path.basename(os.path.normpath(out_root)).lower() == 'suspects' and os.path.basename(src) == 'recomp_000.cpp'

    # the project's own headers (recomp/*): a change of one (a class layout) must
    # rebuild every glue object, or two translation units disagree on a size
    newest_header = 0.0
    if name == "glue":
        for d in ("runtime", "winbuild", "xlat", "jni", "native"):
            for h in glob.glob(os.path.join(ROOT, "recomp", d, "**", "*.h"), recursive=True):
                newest_header = max(newest_header, os.path.getmtime(h))
    for src in sources:
        stem = hashlib.sha1(os.path.abspath(src).encode()).hexdigest()[:8] + "_" + os.path.splitext(os.path.basename(src))[0]
        optimized = os.path.join(odir, stem + ".obj")
        use_no_opt = game_requires_no_opt(src) or (fast_missing and not (
            os.path.isfile(optimized) and os.path.getmtime(optimized) >= os.path.getmtime(src)
        ))
        obj = os.path.join(odir, stem + ("_O0.obj" if use_no_opt else ".obj"))
        objs.append(obj)
        if not os.path.exists(obj) or os.path.getmtime(obj) < max(os.path.getmtime(src), newest_header):
            todo.append((src, obj, use_no_opt))
    failures = []

    def run(item):
        src, obj, use_no_opt = item
        local_flags = [f for f in flags if f != '/O1'] + ['/Od'] if use_no_opt else flags
        cmd = [compiler] + local_flags + ["/c", src, "/Fo" + obj]
        r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
        if r.returncode != 0:
            if os.path.exists(obj):
                os.remove(obj)
            return src, r.stdout + r.stderr
        return src, None

    t0 = time.time()
    workers = min(memory_jobs(jobs), max(1, len(todo)))
    print(f"  {name}: workers={workers}/{jobs}", flush=True)
    with cf.ThreadPoolExecutor(workers) as ex:
        for i, (src, err) in enumerate(ex.map(run, todo)):
            if err:
                failures.append(src)
                log.write(f"==== FAIL {src}\n{err}\n")
                log.flush()
            if (i + 1) % 50 == 0:
                print(f"  {name}: {i + 1}/{len(todo)}", flush=True)
    print(f"{name}: {len(sources)} sources, {len(todo)} compiled, {len(failures)} failed, {time.time() - t0:.0f}s", flush=True)
    return objs, failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--unity-il2cpp", required=True)
    ap.add_argument("--game-config", required=True, help="per-game glue (addresses of the registration tables)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--recomp", action="append", default=[], help="directory of translated .cpp files")
    ap.add_argument("--extra-function-table", action="store_true", help="use a translated kExtraFunctionTable")
    ap.add_argument("--extra", action="append", default=[], help="additional glue .cpp files")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) - 2))
    ap.add_argument("--recomp-jobs", type=int, default=0)
    ap.add_argument("--clang-cl", default=toolchain.clang_cl())
    # runtime-only builds (dur.bat parcial): the metadata version the Unity sources
    # accept and the scripting profile, given instead of read from the game's files
    ap.add_argument("--metadata-version", type=int, help="metadata version of the runtime (default: the game's file)")
    ap.add_argument("--net-profile", choices=("auto", "net35", "net4"), default="auto")
    a = ap.parse_args()
    L = os.path.abspath(a.unity_il2cpp)
    # Boehm GC: external/bdwgc since 2019, external/boehmgc in 2018 (same layout)
    GC = "bdwgc" if os.path.isdir(os.path.join(L, "external", "bdwgc")) else "boehmgc"
    # zlib: external/zlib since 2019, libil2cpp/external/zlib in 2018
    ZLIB = os.path.join(L, "external", "zlib")
    if not os.path.isdir(ZLIB):
        ZLIB = os.path.join(L, "libil2cpp", "external", "zlib")
    os.makedirs(a.out, exist_ok=True)
    log = open(os.path.join(a.out, "build.log"), "w", encoding="utf-8")

    common = ["/nologo", "/EHsc", "/MT", "/GS-", "/Zi", "/FS", "/W0", "/utf-8",
              "/D_CRT_SECURE_NO_WARNINGS", "/D_WINSOCK_DEPRECATED_NO_WARNINGS", "/DNOMINMAX",
              "/D_WIN32_WINNT=0x0A00", "/DWINVER=0x0A00", "/D_SCL_SECURE_NO_WARNINGS"]
    il2cpp_inc = [f"/I{L}/libil2cpp", f"/I{L}/libil2cpp/pch", f"/I{L}/external/{GC}/include",
                  f"/I{L}/external/xxHash", f"/I{ZLIB}", f"/I{L}/external/mono",
                  f"/I{L}/external/google", f"/I{WINBUILD}/compat"]
    # the game's metadata version selects the glue's code paths
    game_dir = os.path.dirname(os.path.abspath(a.game_config))
    meta = os.path.join(game_dir, "apk", "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    md_version = 24
    if a.metadata_version is not None:
        md_version = a.metadata_version
    elif os.path.exists(meta):
        import struct
        md_version = struct.unpack("<Ii", open(meta, "rb").read(8))[1]
    # Unity 2021+: libil2cpp needs baselib (headers here, the DLL ships with the player)
    baselib = os.path.join(L, "external", "baselib")
    baselib_flags = [f"/I{baselib}/Include", f"/I{baselib}/Platforms/Windows/Include",
                     "/DBASELIB_INLINE_NAMESPACE=il2cpp_baselib"] if os.path.isdir(baselib) else []
    std = "/std:c++17" if os.path.isdir(baselib) else "/std:c++14"
    il2cpp_flags = common + ["/O2", std, "/DNDEBUG", "/DGC_NOT_DLL", "/DRUNTIME_IL2CPP",
                             "/DHAVE_BDWGC_GC", "/DUNICODE", "/D_UNICODE",
                             "/DIL2CPP_ENABLE_PLATFORM_THREAD_STACKSIZE=1", "/bigobj", "/DWINDOWS_SDK_BUILD_VERSION=19041",
                             f"/DDUR_METADATA_VERSION={md_version}"] + il2cpp_inc + baselib_flags
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from il2cpp_versions import gc_defines
    il2cpp_flags += gc_defines(game_dir)  # incremental GC + write barriers, as the game was built
    from il2cpp_versions import net_defines
    if a.net_profile == "auto":
        il2cpp_flags += net_defines(game_dir)  # .NET 4.x, or nothing for the legacy .NET 3.5 runtime
    elif a.net_profile == "net4":
        il2cpp_flags += ["/DNET_4_0=1"]
    gc_flags = common + ["/O2", f"/I{L}/external/{GC}/include", f"/I{L}/external/{GC}/libatomic_ops/src",
                         "/DNDEBUG", "/DGC_NOT_DLL", "/DALL_INTERIOR_POINTERS=1", "/DGC_GCJ_SUPPORT=1",
                         "/DJAVA_FINALIZATION=1", "/DNO_EXECUTE_PERMISSION=1", "/DGC_NO_THREADS_DISCOVERY=1",
                         "/DIGNORE_DYNAMIC_LOADING=1", "/DGC_DONT_REGISTER_MAIN_STATIC_DATA=1",
                         "/DGC_VERSION_MAJOR=7", "/DGC_VERSION_MINOR=7", "/DGC_VERSION_MICRO=0",
                         "/DGC_THREADS=1", "/DUSE_MMAP=1", "/DUSE_MUNMAP=1", "/DWIN32_LEAN_AND_MEAN"]
    zlib_flags = common + ["/O2", "/DNDEBUG", f"/I{ZLIB}", f"/I{WINBUILD}/compat"]
    # glue that includes libil2cpp headers
    glue_flags = [f for f in il2cpp_flags if f not in ("/std:c++14", "/std:c++17")] + ["/std:c++17", f"/I{RUNTIME}", f"/I{WINBUILD}",
                                                                  f"/I{XLAT}", f"/I{L}/libil2cpp/icalls"] +         [f"/I{d}" for d in a.recomp]

    # Android compatibility layer: UnityEngine.AndroidJNI on an in-process JVM
    # (recomp/jni). Built when a JDK is available (tools/jdk.py); the game
    # loads jvm.dll only when its folder has unityrecomp_java.cfg (dur.bat jvm GAME).
    from jdk import find_jdk
    jdk = find_jdk() if a.recomp else None
    JNI_DIR = os.path.join(ROOT, "recomp", "jni")
    jni_sources = []
    if jdk:
        import native_deps
        native_deps.webview2_sdk()  # WebView2.h for android_webview.cpp
        UNICORN = os.path.join(ROOT, "recomp", "thirdparty", "unicorn")
        glue_flags += [f"/I{jdk}/include", f"/I{jdk}/include/win32", f"/I{JNI_DIR}", "/DDUR_HAVE_JNI=1",
                       f"/I{UNICORN}/include"]
        jni_sources = [os.path.join(JNI_DIR, f) for f in ("jvm_host.cpp", "jni_icalls.cpp", "jni_managed_il2cpp.cpp",
                                                         "jni_unity_natives.cpp", "android_natives.cpp", "android_graphics.cpp",
                                                         "android_dialog_window.cpp",
                                                         "android_webview.cpp",
                                                         "firebase_analytics.cpp", "ggp_emu.cpp")]
    else:
        print("aviso: sem JDK 17+ (tools/jdk.py): GameAssembly sem a camada AndroidJNI")

    objs, failed = [], []
    api_cpp = os.path.join(L, "libil2cpp", "il2cpp-api.cpp")
    for name, comp, flags, srcs in [
        ("libil2cpp", "cl.exe", il2cpp_flags, [s for s in libil2cpp_sources(L) if os.path.normcase(s) != os.path.normcase(api_cpp)] +
         [os.path.join(WINBUILD, "field_layout_clang_abi.cpp")]),
        # the API, with a few functions renamed: engine_compat.cpp exports the
        # real ones around them (NULL-method handling)
        ("libil2cpp-api", "cl.exe", il2cpp_flags + ["/Dil2cpp_method_get_param_count=dur_orig_il2cpp_method_get_param_count", "/Dil2cpp_runtime_invoke=dur_orig_il2cpp_runtime_invoke", "/Dil2cpp_runtime_invoke_convert_args=dur_orig_il2cpp_runtime_invoke_convert_args"],
         [api_cpp]),
        ("gc", "cl.exe", gc_flags, [os.path.join(L, "external", GC, "extra", "gc.c")]),
        ("zlib", "cl.exe", zlib_flags, sorted(glob.glob(os.path.join(ZLIB, "*.c")))),
        ("glue", "cl.exe", glue_flags, sorted(glob.glob(os.path.join(RUNTIME, "*.cpp"))) +
         sorted(glob.glob(os.path.join(WINBUILD, "*.cpp"))) + [os.path.abspath(a.game_config)] + a.extra +
         # translation runtime (dispatch, bridges, exceptions, bindings) or the diagnostic stub mode
         (sorted(glob.glob(os.path.join(XLAT, "*.cpp"))) if a.recomp else [os.path.join(ROOT, "recomp", "stub", "stub_mode.cpp")]) +
         jni_sources),
    ]:
        srcs = [s for s in srcs if not s.endswith("field_layout_clang_abi.cpp") or name == "libil2cpp"]
        if a.extra_function_table:
            srcs = [s for s in srcs if s != os.path.join(XLAT, "empty_function_table.cpp")]
        o, f = compile_group(name, comp, flags, srcs, a.out, a.jobs, log)
        objs += o
        failed += f

    recomp_flags = ["--target=x86_64-pc-windows-msvc", "/nologo", "/EHsc", "/MT", "/GS-", "/O1", "/std:c++17",
                    "-Wno-everything", "/DNOMINMAX", f"/I{RUNTIME}", "-mcx16"]
    for d in a.recomp:
        o, f = compile_group("recomp-" + os.path.basename(os.path.normpath(d)), a.clang_cl,
                             recomp_flags + [f"/I{d}"], sorted(glob.glob(os.path.join(d, "*.cpp"))),
                             a.out, a.recomp_jobs or a.jobs, log,
                             fast_missing=os.getenv("DUR_RECOMP_FAST_MISSING") == "1")
        objs += o
        failed += f

    if failed:
        print(f"{len(failed)} sources failed; see {log.name}")
        sys.exit(1)

    baselib_libs = []
    if os.path.isdir(baselib):
        import glob as _g
        libs = _g.glob(os.path.join(os.path.dirname(L), "..", "windowsstandalonesupport", "Variations",
                                    "win64*nondevelopment_il2cpp", "baselib.dll.lib"))
        baselib_libs = libs[:1]
        if not libs:
            print("warning: baselib.dll.lib not found next to the Windows player")
    dll = os.path.join(a.out, "GameAssembly.dll")
    rsp = os.path.join(a.out, "link.rsp")
    with open(rsp, "w") as r:
        r.write("\n".join('"%s"' % o for o in objs))
    cmd = ["link.exe", "/nologo", "/DLL", "/DEBUG", "/OPT:REF", "/OPT:ICF", "/MACHINE:X64",
           "/OUT:" + dll, "/MAP:" + os.path.join(a.out, "GameAssembly.map"), "@" + rsp,
           "kernel32.lib", "user32.lib", "gdi32.lib", "advapi32.lib", "ole32.lib", "oleaut32.lib", "shell32.lib",
           "ws2_32.lib", "iphlpapi.lib", "bcrypt.lib", "crypt32.lib", "dbghelp.lib", "psapi.lib",
           "secur32.lib", "shlwapi.lib", "version.lib", "runtimeobject.lib"] + baselib_libs
    t0 = time.time()
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    log.write("==== link\n" + r.stdout + r.stderr)
    if r.returncode != 0:
        print(r.stdout[-6000:] + r.stderr[-2000:])
        print("link failed")
        sys.exit(1)
    print(f"linked {dll} ({os.path.getsize(dll) / 1e6:.1f} MB, {time.time() - t0:.0f}s)")


if __name__ == "__main__":
    main()
