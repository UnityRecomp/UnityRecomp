"""Generates the CallImport handlers that bind the runtime functions called by
translated code to the same functions of the native libil2cpp (Windows x64).

Inputs: runtime_names.json (match_runtime_elf.py + icall_names.py), the list
of CallImport targets in the translated code, the game image (PLT names).
Output: one C++ file with RegisterRuntimeImportsGenerated(), plus a report.
Functions whose binding does not compile are listed in an exclusion file
and get a reporting stub instead (they abort with their address and name if
ever reached; nothing pretends to succeed).

usage: python -I gen_runtime_imports.py GAME.so runtime_names.json callimport_targets.txt
           LIBIL2CPP_DIR out.cpp [--exclude excluded.txt]
"""
import glob, json, os, re, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image

CXXFILT = os.environ.get("UNITYRECOMP_CXXFILT", "c++filt.exe")

# Runtime functions whose arguments differ between the Android build and the
# native Windows libil2cpp (or that are private there): hand-written adapters
# in recomp/xlat/custom_imports.cpp, chosen by (demangled) name.
CUSTOM = [("_Z28il2cpp_codegen_resolve_icallPKc", "ResolveIcall"),
          ("il2cpp_codegen_resolve_icall(", "ResolveIcall"),
          ("il2cpp::vm::PlatformInvoke::Resolve(", "ResolvePInvoke"),
          ("il2cpp_codegen_resolve(PInvokeArguments", "ResolvePInvoke"),
          ("_Z22il2cpp_codegen_resolveRK16PInvokeArguments", "ResolvePInvoke"),
          ("il2cpp::metadata::GenericMethod::GetMethod(Il2CppGenericMethod const*, bool)", "GenericMethodGetMethod")]
CUSTOM += [("il2cpp::icalls::mscorlib::System::CurrentSystemTimeZone::GetTimeZoneData40", "GetTimeZoneData")]
CUSTOM += [("il2cpp::vm::ScopedThreadAttacher::ScopedThreadAttacher()", "ScopedThreadAttacherCtor"),
           ("il2cpp::vm::ScopedThreadAttacher::~ScopedThreadAttacher()", "ScopedThreadAttacherDtor")]
# file-static in vm/ClassInlines.cpp (no address in the native build): the
# adapter does what its source does, with the public API
CUSTOM += [("il2cpp::vm::RaiseExceptionForNotFoundInterface(", "RaiseExceptionForNotFoundInterface")]
# MonoIO icalls taking paths: host_path.h (Unix path rules of the Android BCL)
CUSTOM += [("il2cpp::icalls::mscorlib::System::IO::MonoIO::" + f, "MonoIO_" + f)
           for f in ("Open", "GetFileAttributes", "SetFileAttributes", "GetFileStat", "CreateDirectory",
                     "RemoveDirectory", "DeleteFile", "CopyFile", "MoveFile", "ReplaceFile", "FindFirstFile",
                     "SetCurrentDirectory")]


def demangle(names):
    if not names:
        return {}
    r = subprocess.run([CXXFILT], input="\n".join(names), capture_output=True, text=True)
    return dict(zip(names, r.stdout.splitlines()))


def split_params(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "<(":
            depth += 1
        elif ch in ">)":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def win_type(t):
    t = re.sub(r"\bunsigned long long\b", "uint64_t", t)
    t = re.sub(r"\bunsigned long\b", "uint64_t", t)
    t = re.sub(r"\blong long\b", "int64_t", t)
    t = re.sub(r"\blong\b", "int64_t", t)
    t = t.replace("char16_t", "Il2CppChar")
    t = t.replace("std::__ndk1::", "std::")
    return t


def find_header(L, qualified):
    """Header declaring the class (or namespace function) of a qualified name."""
    parts = qualified.split("::")
    if parts[0] != "il2cpp" or len(parts) < 3:
        return None
    area = parts[1]
    cls = parts[-2]
    if area == "icalls":
        # il2cpp::icalls::mscorlib::System::IO::MonoIO::Open -> icalls/mscorlib/System.IO/MonoIO.h
        lib = parts[2]
        ns = ".".join(parts[3:-2])
        cand = os.path.join(L, "icalls", lib, ns, cls + ".h")
        return cand if os.path.exists(cand) else None
    # namespace il2cpp::utils is split between utils/ and vm-utils/ (Debugger, MethodDefinitionKey...)
    hits = [h for d in (area, "vm-" + area) for h in glob.glob(os.path.join(L, d, "**", cls + ".h"), recursive=True)]
    hits = [h for h in hits if os.sep + "c-api" + os.sep not in h]
    return hits[0] if hits else None


def main():
    so, names_path, targets_path, L, out_path = sys.argv[1:6]
    exclude = set()
    if "--exclude" in sys.argv:
        p = sys.argv[sys.argv.index("--exclude") + 1]
        if os.path.exists(p):
            exclude = {int(l.split()[0], 16) for l in open(p) if l.strip() and not l.startswith("#")}
    img = Image(so)
    dynsym = img.elf.get_section_by_name(".dynsym")
    plt0 = img.sections[".plt"][0]
    plt = {plt0 + 32 + 16 * i: dynsym.get_symbol(r["r_info_sym"]).name
           for i, r in enumerate(img.elf.get_section_by_name(".rela.plt").iter_relocations())}
    names = {int(k, 16): v for k, v in json.load(open(names_path)).items()}
    targets = [int(a, 16) for a in re.findall(r"CallImport\(c, (0x[0-9a-f]+)\)", open(targets_path).read())]

    mangled = sorted({names[a]["name"] for a in targets if a in names and names[a]["name"].startswith("_Z")})
    dem = demangle(mangled)

    lines, includes, report = [], set(), {"bound": 0, "stub": 0, "plt": 0}
    customs = set()
    stubs = []
    for a in sorted(set(targets)):
        if a in plt:
            report["plt"] += 1
            continue  # libc_imports.cpp binds these by name
        n = names.get(a)
        if n:  # adapters win over the exclusion list
            d0 = dem.get(n["name"], n["name"])
            for prefix, adapter in CUSTOM:
                if n["name"] == prefix or (not prefix.startswith("il2cpp::icalls::") and d0.startswith(prefix)):
                    n = dict(n, name="custom:" + adapter)
                    break
        if not n or (a in exclude and not n["name"].startswith("custom:")):
            stubs.append((a, n["name"] if n else "?"))
            continue
        raw = n["name"]
        if raw.startswith("custom:"):
            # hand-written adapter in recomp/xlat/custom_imports.cpp
            fn = raw.split(":", 1)[1]
            customs.add(fn)
            lines.append(f"        RegisterImport({a:#x}, &recomp::custom::{fn});  // custom adapter")
            report["bound"] += 1
            continue
        full = dem.get(raw, raw)
        m = re.match(r"^(.*?)\((.*)\)( const)?$", full)
        if m and m.group(3):
            stubs.append((a, full + " [member]"))
            continue
        if raw.startswith("il2cpp::icalls::"):
            q = raw
            expr = f"&{q}"
        elif m:
            q, params = m.group(1), split_params(m.group(2))
            if params == ["void"]:
                params = []
            if "<" in q or "{" in q or "(anonymous" in q or "operator" in q:
                stubs.append((a, full + " [template/operator]"))
                continue
            ps = ", ".join(win_type(p) for p in params)
            expr = f"Sel<{ps}>::get(&{q})"
        else:
            q = raw
            expr = f"&{q}"
        h = os.path.join(L, n["header"]) if n.get("header") and os.path.exists(os.path.join(L, n["header"])) else find_header(L, q)
        if h:
            includes.add(os.path.relpath(h, L).replace("\\", "/"))
        elif q.startswith("il2cpp::"):
            stubs.append((a, full + " [no header]"))
            continue
        if "raise" in full.lower():  # DUR_TRACE_RAISE: who raises (runtime_glue.cpp)
            lines.append(f"        RegisterImport({a:#x}, &recomp::Raising<N<{expr}>>);  // {full}")
        else:
            lines.append(f"        RegisterImport({a:#x}, N<{expr}>);  // {full}")
        report["bound"] += 1
    report["stub"] = len(stubs)

    with open(out_path, "w", encoding="utf-8") as o:
        o.write("// Generated by tools/gen_runtime_imports.py -- do not edit.\n")
        o.write("// Runtime functions called by translated code, bound to the native libil2cpp.\n")
        o.write('#include "il2cpp-config.h"\n#include "codegen/il2cpp-codegen.h"\n#include "il2cpp-api.h"\n'
                '#include "il2cpp-class-internals.h"\n#include "il2cpp-object-internals.h"\n'
                '#include "mono/ThreadPool/threadpool-ms.h"\n#include "mono/ThreadPool/threadpool-ms-io.h"\n')
        for inc in sorted(includes):
            o.write(f'#include "{inc}"\n')
        o.write('#include "native_adapter.h"\n#include "recomp_log.h"\n\n')
        o.write("namespace\n{\n    template <class... A> struct Sel\n    {\n"
                "        template <class R> static constexpr auto get(R (*f)(A...)) { return f; }\n    };\n")
        o.write("    template <uint64_t Addr>\n    void Unbound(recomp::Ctx& c)\n    {\n"
                "        recomp::Log(\"FATAL: translated code called runtime function 0x%llx (%s), which has no native "
                "binding yet; guest lr 0x%llx\", (unsigned long long)Addr, recomp::UnboundNameImpl(Addr), "
                "(unsigned long long)(c.x[30] - recomp::g_imageBase));\n        abort();\n    }\n}\n\n")
        o.write("namespace recomp\n{\n    extern bool g_traceRaise;\n    void TraceRaise(Ctx& c);\n"
                "    template <Function H>\n    void Raising(Ctx& c)\n    {\n        if (g_traceRaise)\n"
                "            TraceRaise(c);\n        H(c);\n    }\n}\n\n")
        o.write("namespace recomp::custom\n{\n" + "".join("    void %s(recomp::Ctx& c);\n" % f for f in sorted(customs)) + "}\n\n")
        o.write("namespace recomp\n{\n    using namespace recomp::native;\n")
        o.write("    const char* UnboundNameImpl(uint64_t a)\n    {\n        switch (a)\n        {\n")
        for a, why in stubs:
            o.write(f'        case {a:#x}: return "{why.replace(chr(34), "")}";\n')
        o.write('        default: return "?";\n        }\n    }\n\n')
        o.write("    void RegisterRuntimeImportsGenerated()\n    {\n")
        o.write("\n".join(lines) + "\n")
        for a, why in stubs:
            o.write(f"        RegisterImport({a:#x}, &Unbound<{a:#x}>);  // {why}\n")
        o.write("    }\n}\n")
    print(json.dumps(report), "->", out_path)


if __name__ == "__main__":
    main()
