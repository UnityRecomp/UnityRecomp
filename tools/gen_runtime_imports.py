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
import toolchain

CXXFILT = toolchain.cxxfilt()

# Runtime functions whose arguments differ between the Android build and the
# native Windows libil2cpp (or that are private there): hand-written adapters
# in recomp/xlat/custom_imports.cpp, chosen by (demangled) name.
CUSTOM = [("_Z28il2cpp_codegen_resolve_icallPKc", "ResolveIcall"),
          ("il2cpp_codegen_resolve_icall(", "ResolveIcall"),
          ("il2cpp_resolve_icall", "ResolveIcallApi"),  # 2018: codegen inlines the raise after this
          ("il2cpp::vm::InternalCalls::Resolve(char const*)", "ResolveIcallApi"),  # ...or calls this directly
          ("il2cpp::vm::PlatformInvoke::Resolve(", "ResolvePInvoke"),
          ("il2cpp_codegen_resolve(PInvokeArguments", "ResolvePInvoke"),
          ("_Z22il2cpp_codegen_resolveRK16PInvokeArguments", "ResolvePInvoke"),
          ("il2cpp::metadata::GenericMethod::GetMethod(Il2CppGenericMethod const*, bool)", "GenericMethodGetMethod")]
CUSTOM += [("il2cpp::icalls::mscorlib::System::CurrentSystemTimeZone::GetTimeZoneData40", "GetTimeZoneData")]
CUSTOM += [("il2cpp::icalls::mscorlib::System::CurrentSystemTimeZone::GetTimeZoneData", "GetTimeZoneData35")]
CUSTOM += [("il2cpp::vm::ScopedThreadAttacher::ScopedThreadAttacher()", "ScopedThreadAttacherCtor"),
           ("il2cpp::vm::ScopedThreadAttacher::~ScopedThreadAttacher()", "ScopedThreadAttacherDtor")]
# file-static in vm/ClassInlines.cpp (no address in the native build): the
# adapter does what its source does, with the public API
CUSTOM += [("il2cpp::vm::RaiseExceptionForNotFoundInterface(", "RaiseExceptionForNotFoundInterface")]
# os::FastMutex members: `this` in x0 (custom_imports.cpp)
CUSTOM += [("_ZN6il2cpp2os9FastMutex4LockEv", "FastMutexLock"), ("_ZN6il2cpp2os9FastMutex6UnlockEv", "FastMutexUnlock"),
           ("_ZN6il2cpp2os9FastMutexD1Ev", "FastMutexDtor"), ("_ZN6il2cpp2os9FastMutexD2Ev", "FastMutexDtor")]
# os::Thread destructor on the handle Thread_internal (native) created: `this` in x0
CUSTOM += [("_ZN6il2cpp2os6ThreadD1Ev", "OsThreadDtor"), ("_ZN6il2cpp2os6ThreadD2Ev", "OsThreadDtor")]
# C++ exception ABI: handled by recomp_eh.cpp; when the image defines them itself
# (static libc++abi, reached through $relative stubs) the glue lists their addresses
EH_ABI = {"_Unwind_Resume", "_ZSt9terminatev", "__cxa_allocate_exception", "__cxa_begin_catch",
          "__cxa_end_catch", "__cxa_free_exception", "__cxa_rethrow", "__cxa_throw"}
# operator new/new[] compiled into the image (reached through $relative PLT stubs)
CUSTOM += [("_Znwm", "OperatorNewInImage"), ("_Znam", "OperatorNewInImage")]
# MonoIO icalls taking paths: host_path.h (Unix path rules of the Android BCL)
CUSTOM += [("il2cpp::icalls::mscorlib::System::IO::MonoIO::" + f, "MonoIO_" + f)
           for f in ("Open", "GetFileAttributes", "SetFileAttributes", "GetFileStat", "CreateDirectory",
                     "RemoveDirectory", "DeleteFile", "CopyFile", "MoveFile", "ReplaceFile", "FindFirstFile",
                     "SetCurrentDirectory", "GetFileSystemEntries")]  # the last one: .NET 3.5 profile only

# libc++ std::string results (returned through x8 on ARM64): ndk-layout adapters
CUSTOM += [("_ZN6il2cpp5utils11StringUtils11Utf16ToUtf8EPKDs", "Utf16ToUtf8"),
           ("_ZN6il2cpp5utils11StringUtils11Utf16ToUtf8EPKDsi", "Utf16ToUtf8Bounded"),
           ("_ZN6il2cpp5utils9Exception26FormatInvalidCastExceptionEPK11Il2CppClassS4_", "FormatInvalidCastToNdkString"),
           ("__clang_call_terminate", "ClangCallTerminate")]
# gnustl (NDK <= r17, e.g. Unity 2018 builds): std::string is the GCC copy-on-write
# string, its destructor compiled into the image (manual_names: _ZNSsD1Ev/_ZNSsD2Ev)
CUSTOM += [("_ZNSsD1Ev", "GnuStlStringDtor"), ("_ZNSsD2Ev", "GnuStlStringDtor")]
# file-static in icalls/mscorlib/System.Threading/Thread.cpp (.NET 3.5 profile): no
# address in the native build; the adapter is its source
CUSTOM += [("_ZN6il2cpp6icalls8mscorlib6System9ThreadingL20GetSerializedCultureERPhRj", "GetSerializedCulture"),
           # CultureInfo.cpp (file static, std::string result in the image's layout)
           ("_ZL23get_current_locale_namev", "GetCurrentLocaleName")]
# icalls overloaded under one C++ name (2022+: Interlocked::CompareExchange):
# the icall signature picks the adapter
ICALL_CUSTOM = {
    "System.Threading.Interlocked::CompareExchange(System.Int32&,System.Int32,System.Int32)": "CompareExchangeInt32",
    "System.Threading.Interlocked::CompareExchange(System.Int32&,System.Int32,System.Int32,System.Boolean&)":
        "CompareExchangeInt32WithSuccess",
}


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


def adr_strings(img, a, n=0x120):
    """C strings addressed by ADRP+ADD pairs in the first n bytes at a."""
    out, page = [], {}
    try:
        code = img.read(a, n)
    except Exception:
        return out
    for i in range(0, len(code) - 3, 4):
        w = int.from_bytes(code[i:i + 4], "little")
        pc = a + i
        if (w & 0x9F000000) == 0x90000000:  # ADRP
            imm = ((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2)
            if imm & (1 << 20):
                imm -= 1 << 21
            page[w & 31] = (pc & ~0xFFF) + (imm << 12)
        elif (w & 0xFFC00000) == 0x91000000 and ((w >> 5) & 31) in page:  # ADD Xd, Xn, #imm
            va = page[(w >> 5) & 31] + ((w >> 10) & 0xFFF)
            try:
                out.append(img.read(va, 64).split(b"\0")[0].decode("latin-1"))
            except Exception:
                pass
    return out


# Unnamed functions recognised by the literals they use (statically linked
# runtime pieces outside libil2cpp, absent from the reference build)
BY_LITERALS = [({"_Unwind_Resume", "libunwind: %s - %s\n"}, "custom:ResumeUnwind")]


_DECL_CACHE = {}


def returns_value(L, q, header=None):
    """True/False when a declaration of free function q (last name component)
    is found in the libil2cpp headers with a non-void / void return type;
    None when it is not found."""
    base = q.split("::")[-1]
    files = [header] if header else []
    files += glob.glob(os.path.join(L, "codegen", "*.h"))
    h = find_header(L, q)
    if h:
        files.append(h)
    rx = re.compile(r"^\s*(?:inline\s+|static\s+|extern\s+|IL2CPP_\w+\s+)*([\w:<>\*\s&]+?)\s*\b%s\s*\(" % re.escape(base), re.M)
    for f in files:
        if not f or not os.path.exists(f):
            continue
        txt = _DECL_CACHE.get(f)
        if txt is None:
            txt = _DECL_CACHE[f] = open(f, encoding="utf-8", errors="replace").read()
        m = rx.search(txt)
        if m:
            return m.group(1).strip() != "void"
    return None


def guest_defaults_slot(img, dynsym):
    """The GOT slot through which the image reads il2cpp_defaults: il2cpp_get_corlib
    (exported) is `return il2cpp_defaults.corlib`, i.e. (after `b` thunks)
    adrp xN, page; ldr xN, [xN, #off]; ldr x0, [xN]; ret. 0 when the code has
    another shape (no GOT indirection): then nothing is redirected."""
    import capstone
    sym = next((s for s in dynsym.iter_symbols() if s.name == "il2cpp_get_corlib"), None)
    if sym is None or not sym["st_value"]:
        return 0
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    a = sym["st_value"]
    for _ in range(4):
        ins = list(md.disasm(img.read(a, 16), a))
        if ins and ins[0].mnemonic == "b" and ins[0].op_str.startswith("#"):
            a = int(ins[0].op_str[1:], 16)
            continue
        m0 = len(ins) >= 4 and re.match(r"(x\d+), #(0x[0-9a-f]+)$", ins[0].op_str)
        if not (m0 and ins[0].mnemonic == "adrp"):
            return 0
        r = m0.group(1)
        m1 = re.match(r"%s, \[%s, #(0x[0-9a-f]+)\]$" % (r, r), ins[1].op_str)
        if not (m1 and ins[1].mnemonic == "ldr" and ins[2].mnemonic == "ldr"
                and ins[2].op_str == "x0, [%s]" % r and ins[3].mnemonic == "ret"):
            return 0
        return int(m0.group(2), 16) + int(m1.group(1), 16)
    return 0


def main():
    so, names_path, targets_path, L, out_path = sys.argv[1:6]
    exclude = set()
    if "--exclude" in sys.argv:
        p = sys.argv[sys.argv.index("--exclude") + 1]
        if os.path.exists(p):
            exclude = {int(l.split()[0], 16) for l in open(p) if l.strip() and not l.startswith("#")}
    img = Image(so)
    dynsym = img.elf.get_section_by_name(".dynsym")
    # the C++ library the image was linked with decides the std::string layout the
    # string-returning adapters write: libc++ names live in std::__ndk1, gnustl's
    # copy-on-write string is std::basic_string<char> (_ZNSs...)
    syms = [x.name for x in dynsym.iter_symbols()]
    gnu_stl = not any("__ndk1" in x for x in syms) and any(x.startswith("_ZNSs") for x in syms)
    print("C++ library of the image:", "gnustl (COW std::string)" if gnu_stl else "libc++")
    defaults_slot = guest_defaults_slot(img, dynsym)
    print("GOT slot of the image's il2cpp_defaults: %s" % (hex(defaults_slot) if defaults_slot else "not found"))
    plt0 = img.sections[".plt"][0]
    from elf_plt import plt_names
    plt = plt_names(img.elf)
    names = {int(k, 16): v for k, v in json.load(open(names_path)).items()}
    # R_AARCH64_RELATIVE PLT entries (Unity 2018) call a local function given
    # by the addend: bind the stub exactly as that function is bound
    from elf_plt import relative_target
    for a, n in list(plt.items()):
        t = relative_target(n)
        if t is None:
            continue
        if t not in names:  # the target's own string literals may identify it
            lits = set(adr_strings(img, t))
            for need, nm in BY_LITERALS:
                if need <= lits:
                    print("by literals: %#x -> %s (PLT RELATIVE %#x)" % (t, nm, a))
                    names[t] = {"name": nm, "why": "literals " + ", ".join(sorted(need))}
        if t in names:
            del plt[a]
            names[a] = dict(names[t], why="PLT RELATIVE -> %#x" % t)
        # otherwise it stays a PLT entry: libc_imports.cpp binds it at run time
        # to the target's translation, or reports it by name
    targets = [int(a, 16) for a in re.findall(r"CallImport\(c, (0x[0-9a-f]+)\)", open(targets_path).read())]

    for a in set(targets):
        if a not in names and a not in plt:
            lits = set(adr_strings(img, a))
            for need, nm in BY_LITERALS:
                if need <= lits:
                    print("by literals: %#x -> %s" % (a, nm))
                    names[a] = {"name": nm, "why": "literals " + ", ".join(sorted(need))}
    mangled = {names[a]["name"] for a in targets if a in names and names[a]["name"].startswith("_Z")}
    mangled |= {t for a in targets if a in names for t in names[a].get("twins", ()) if t.startswith("_Z")}
    dem = demangle(sorted(mangled))

    # Folded twins (match_runtime_elf.py): bind the address to a twin that
    # returns a value when the matched name is declared void -- the game's
    # callers of the folded code may read x0.
    for a in set(targets):
        n = names.get(a)
        if not n or not n.get("twins"):
            continue
        q0 = re.sub(r"\(.*$", "", dem.get(n["name"], n["name"]))
        if returns_value(L, q0) is not False:
            continue
        for t in n["twins"]:
            if returns_value(L, re.sub(r"\(.*$", "", dem.get(t, t))):
                print("folded twin: %#x %s -> %s (returns a value)" % (a, q0, dem.get(t, t)))
                names[a] = {"name": t, "why": "twin of " + n["name"]}
                break

    lines, includes, report = [], set(), {"bound": 0, "stub": 0, "plt": 0}
    need_gc = False
    customs = set()
    abi = []
    stubs = []
    for a in sorted(set(targets)):
        if a in plt:
            report["plt"] += 1
            continue  # libc_imports.cpp binds these by name
        n = names.get(a)
        if n and n["name"] in EH_ABI:
            abi.append((a, n["name"]))  # recomp_eh.cpp handles these (RegisterExceptionImports)
            report["bound"] += 1
            continue
        if n and n.get("adapter"):
            n = dict(n, name="custom:" + n["adapter"])
        elif n and n.get("icall") in ICALL_CUSTOM:
            n = dict(n, name="custom:" + ICALL_CUSTOM[n["icall"]])
        elif n:  # adapters win over the exclusion list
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
            if "return_type" in n:
                ret = win_type(n["return_type"])
                expr = f"static_cast<{ret} (*)({ps})>(&{q})"
            else:
                expr = f"Sel<{ps}>::get(&{q})"
        else:
            q = raw
            expr = f"&{q}"
        h = os.path.join(L, n["header"]) if n.get("header") and os.path.exists(os.path.join(L, n["header"])) else find_header(L, q)
        if not h and re.fullmatch(r"GC_\w+", q):
            need_gc = True  # Boehm GC's public C API (external/bdwgc/include, on the glue include path)
        elif h:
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
        if need_gc:
            o.write('#include "gc.h"\n')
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
        # C++ ABI functions compiled into the image (no PLT import): recomp_eh.cpp
        o.write("    // std::string layout of the image (string-returning adapters)\n")
        o.write("    extern const bool g_gnuStlStrings = %s;\n" % ("true" if gnu_stl else "false"))
        o.write("    // GOT slot holding &il2cpp_defaults (il2cpp_get_corlib), 0 = not found\n")
        o.write("    extern const uint64_t g_guestDefaultsSlot = %#x;\n\n" % defaults_slot)
        o.write("    struct InImageSymbol { const char* name; uint64_t address; };\n")
        o.write("    extern const InImageSymbol g_inImageAbi[] = {\n")
        for addr, sym in sorted(abi):
            o.write(f'        {{ "{sym}", {addr:#x} }},\n')
        o.write("        { nullptr, 0 }\n    };\n\n")
        o.write("    void RegisterRuntimeImportsGenerated()\n    {\n")
        o.write("\n".join(lines) + "\n")
        for a, why in stubs:
            o.write(f"        RegisterImport({a:#x}, &Unbound<{a:#x}>);  // {why}\n")
        o.write("    }\n}\n")
    print(json.dumps(report), "->", out_path)


if __name__ == "__main__":
    main()
