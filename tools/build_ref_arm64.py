"""Compiles Unity's libil2cpp (and Boehm GC) for Android ARM64 with symbols,
as a reference for naming the runtime functions in the game's stripped
libil2cpp.so (tools/match_runtime_elf.py). The objects are never linked or
run.

usage: python -I build_ref_arm64.py --unity-il2cpp DIR --out DIR [--ndk DIR] [--opt -O2]
"""
import argparse, concurrent.futures as cf, glob, os, subprocess, sys

EXCLUDED_OS = ("Win32", "WinRT", "Emscripten", "Lumin", "WindowsGames", "OSX")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--unity-il2cpp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--ndk", default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                                  "deps", "ndk", "android-ndk-r27c"))
    ap.add_argument("--opt", default="-O2")
    ap.add_argument("--net35", action="store_true", help="legacy .NET 3.5 scripting runtime (no NET_4_0)")
    ap.add_argument("--clang", default=r"C:\msys64\ucrt64\bin\clang")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) - 2))
    a = ap.parse_args()
    L = os.path.abspath(a.unity_il2cpp)
    # Boehm GC: external/bdwgc since 2019, external/boehmgc in 2018 (same layout)
    GC = "bdwgc" if os.path.isdir(os.path.join(L, "external", "bdwgc")) else "boehmgc"
    # MSYS2's clang (any recent clang with the AArch64 target) over the NDK sysroot
    cxx, cc = a.clang + "++.exe", a.clang + ".exe"
    sysroot = os.path.join(a.ndk, "toolchains", "llvm", "prebuilt", "linux-x86_64", "sysroot")
    if not os.path.isfile(os.path.join(sysroot, "usr", "include", "string.h")):
        raise SystemExit("sysroot do NDK não encontrado em %s (use --ndk)" % sysroot)
    common = ["--target=aarch64-linux-android21", "--sysroot=" + sysroot, a.opt, "-g0", "-fPIC", "-ffunction-sections", "-fdata-sections",
              "-fstack-protector-strong", "-w", "-DNDEBUG", "-DRUNTIME_IL2CPP", "-DHAVE_BDWGC_GC",
              "-DGC_NOT_DLL", "-DIL2CPP_ENABLE_PLATFORM_THREAD_STACKSIZE=1",
              f"-I{L}/libil2cpp", f"-I{L}/libil2cpp/pch", f"-I{L}/external/{GC}/include",
              f"-I{L}/external/xxHash", f"-I{L}/external/zlib", f"-I{L}/external/mono", f"-I{L}/external/google"]
    if not a.net35:
        common.append("-DNET_4_0=1")
    if not os.path.isdir(os.path.join(L, "external", "zlib")):  # 2018: libil2cpp/external/zlib
        common.append(f"-I{L}/libil2cpp/external/zlib")
    baselib = os.path.join(L, "external", "baselib")
    if os.path.isdir(baselib):  # Unity 2021+
        common += [f"-I{baselib}/Include", f"-I{baselib}/Platforms/Android/Include",
                   "-DBASELIB_INLINE_NAMESPACE=il2cpp_baselib", "-DWINDOWS_SDK_BUILD_VERSION=19041"]
    cxx_std = "-std=c++17" if os.path.isdir(baselib) else "-std=c++11"
    jobs = []
    for p in glob.glob(os.path.join(L, "libil2cpp", "**", "*.cpp"), recursive=True):
        rel = os.path.relpath(p, os.path.join(L, "libil2cpp")).replace("\\", "/")
        parts = rel.split("/")
        if parts[0] in ("debugger", "mono-runtime") or rel.startswith("os/c-api/tests/"):
            continue
        if parts[0] == "os" and len(parts) > 2 and parts[1] in EXCLUDED_OS:
            continue
        jobs.append((cxx, common + [cxx_std, "-fexceptions", "-frtti"], p, rel))
    gc_flags = common + [f"-I{L}/external/{GC}/libatomic_ops/src", "-DALL_INTERIOR_POINTERS=1",
                         "-DGC_GCJ_SUPPORT=1", "-DJAVA_FINALIZATION=1", "-DNO_EXECUTE_PERMISSION=1",
                         "-DGC_NO_THREADS_DISCOVERY=1", "-DIGNORE_DYNAMIC_LOADING=1",
                         "-DGC_DONT_REGISTER_MAIN_STATIC_DATA=1", "-DGC_VERSION_MAJOR=7", "-DGC_VERSION_MINOR=7",
                         "-DGC_VERSION_MICRO=0", "-DGC_THREADS=1", "-DUSE_MMAP=1", "-DUSE_MUNMAP=1"]
    jobs.append((cc, gc_flags, os.path.join(L, "external", GC, "extra", "gc.c"), "bdwgc/gc.c"))
    os.makedirs(a.out, exist_ok=True)

    def run(job):
        comp, flags, src, rel = job
        obj = os.path.join(a.out, rel.replace("/", "__").rsplit(".", 1)[0] + ".o")
        if os.path.exists(obj) and os.path.getmtime(obj) >= os.path.getmtime(src):
            return rel, None
        r = subprocess.run([comp] + flags + ["-c", src, "-o", obj], capture_output=True, text=True, errors="replace")
        return rel, (r.stderr[-1500:] if r.returncode else None)

    failed = 0
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for rel, err in ex.map(run, jobs):
            if err:
                failed += 1
                print("FAIL", rel, "\n", err)
    print(f"{len(jobs)} sources, {failed} failed")


if __name__ == "__main__":
    main()
