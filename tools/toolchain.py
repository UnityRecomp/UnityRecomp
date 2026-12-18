"""Where the native tools of the pipeline are: clang-cl, clang, objdump, c++filt and the NDK.

Each tool is looked for, in order, in its own variable (UNITYRECOMP_CLANG_CL,
UNITYRECOMP_CLANG, UNITYRECOMP_OBJDUMP, UNITYRECOMP_CXXFILT), in UNITYRECOMP_MSYS2_BIN,
in the default MSYS2 UCRT64 folder and on PATH. The NDK comes from ANDROID_NDK_HOME or
ANDROID_NDK_ROOT, then from deps/ndk of this project.

usage: python -I toolchain.py      (shows what was found)
"""
import glob, os, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MSYS2_DEFAULT = r"C:\msys64\ucrt64\bin"


def tool(name, variable):
    """Path of NAME.exe. When it is nowhere, the bare name, so running it names what is missing."""
    chosen = os.environ.get(variable)
    if chosen:
        return chosen
    for folder in (os.environ.get("UNITYRECOMP_MSYS2_BIN"), MSYS2_DEFAULT):
        if folder and os.path.isfile(os.path.join(folder, name + ".exe")):
            return os.path.join(folder, name + ".exe")
    return shutil.which(name) or name + ".exe"


def clang_cl():
    return tool("clang-cl", "UNITYRECOMP_CLANG_CL")


def clang():
    """clang without its extension: the callers add ".exe" or "++.exe"."""
    path = tool("clang", "UNITYRECOMP_CLANG")
    return path[:-4] if path.lower().endswith(".exe") else path


def objdump():
    return tool("objdump", "UNITYRECOMP_OBJDUMP")


def cxxfilt():
    return tool("c++filt", "UNITYRECOMP_CXXFILT")


def ndk():
    for variable in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT"):
        if os.environ.get(variable):
            return os.environ[variable]
    local = sorted(glob.glob(os.path.join(ROOT, "deps", "ndk", "android-ndk-*")), reverse=True)
    return local[0] if local else os.path.join(ROOT, "deps", "ndk", "android-ndk-r27c")


def ndk_prebuilt(ndk_dir, *parts):
    """A path inside toolchains/llvm/prebuilt/HOST, for the host package that has it (or None)."""
    for host in ("windows-x86_64", "linux-x86_64"):
        path = os.path.join(ndk_dir, "toolchains", "llvm", "prebuilt", host, *parts)
        if os.path.exists(path):
            return path
    return None


if __name__ == "__main__":
    for label, path in (("clang-cl", clang_cl()), ("clang", clang() + ".exe"), ("objdump", objdump()),
                        ("c++filt", cxxfilt()), ("NDK", ndk())):
        print("%-9s %s%s" % (label, path, "" if os.path.exists(path) else "   (não encontrado)"))
