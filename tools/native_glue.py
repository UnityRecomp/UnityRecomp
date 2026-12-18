"""Glue of a native module (dur.bat native GAME LIB): the exported functions, the
entry thunks of translated functions native code may call through a pointer,
the adapters for the host DLL's functions the library calls, the module
description (recomp/native/recomp_native_module.h) and the .def file that also
forwards every export of the host DLL.

usage: python -I native_glue.py analysis.json LIB.so OUT_DIR --dll NAME.dll
          [--host-dll HOST.dll --host-name NAME_host.dll] [--header H ...] [--profile lua]

  --header   C headers that declare the host DLL's functions (their prototypes
             give the adapters' types through decltype)
  --profile  conventions of the host API: "lua" converts luaL_Reg arrays and
             formats the varargs of lua_pushfstring / luaL_error
"""
import argparse
import json
import os
import re
import sys

from elftools.elf.elffile import ELFFile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from native_analyze import pe_exports  # noqa: E402

CRT_STDIO = re.compile(r"(printf|scanf)(_[a-z]+)?$")
TYPEINFO_VTABLES = ["_ZTVN10__cxxabiv117__class_type_infoE", "_ZTVN10__cxxabiv120__si_class_type_infoE",
                    "_ZTVN10__cxxabiv121__vmi_class_type_infoE", "_ZTVN10__cxxabiv119__pointer_type_infoE"]

# variadic functions of a host API, by profile: handler body (C++)
LUA_VARIADIC = {
    "lua_pushfstring": """
    native::Enter(c);
    GuestArgs a = GuestArgs::FromRegisters(c, 2, 0);
    uint64_t va[64];
    LuaFormatArgs(reinterpret_cast<const char*>(c.x[1]), a, va, 64);
    c.x[0] = reinterpret_cast<uint64_t>(p_lua_pushvfstring(reinterpret_cast<lua_State*>(c.x[0]),
        reinterpret_cast<const char*>(c.x[1]), reinterpret_cast<va_list>(va)));""",
    # luaL_error: the message formatted by LuaJIT itself, then raised with the
    # caller's position like luaL_error does (lj_err_callermsg)
    "luaL_error": """
    native::Enter(c);
    GuestArgs a = GuestArgs::FromRegisters(c, 2, 0);
    uint64_t va[64];
    LuaFormatArgs(reinterpret_cast<const char*>(c.x[1]), a, va, 64);
    lua_State* L = reinterpret_cast<lua_State*>(c.x[0]);
    const char* msg = p_lua_pushvfstring(L, reinterpret_cast<const char*>(c.x[1]), reinterpret_cast<va_list>(va));
    c.x[0] = uint64_t(p_luaL_error(L, "%s", msg));""",
}
LUA_EXTRA_BINDINGS = ["lua_pushvfstring", "luaL_error"]

LUA_CONVERSIONS = """
// luaL_Reg arrays: their function pointers are guest addresses; the host gets a
// copy with entry thunks (valid for the call: luaL_register / luaL_setfuncs /
// luaL_openlib read the array before returning)
template <>
struct Conv<const luaL_Reg*>
{
    static const luaL_Reg* From(uint64_t v)
    {
        thread_local std::vector<std::vector<luaL_Reg>> copies;
        thread_local size_t depth = 0;
        if (!v)
            return nullptr;
        if (copies.size() <= depth)
            copies.resize(depth + 1);
        auto& out = copies[depth];
        out.clear();
        for (auto* r = reinterpret_cast<const luaL_Reg*>(v);; r++)
        {
            luaL_Reg e = *r;
            if (e.func)
                e.func = reinterpret_cast<lua_CFunction>(HostCallable(reinterpret_cast<uint64_t>(e.func)));
            out.push_back(e);
            if (!r->name)
                break;
        }
        return out.data();
    }
};
"""


def cls_type(k):
    return {"v": "void", "i": "uint64_t", "p": "uint64_t", "f": "float", "d": "double"}[k]


class Unsupported(Exception):
    pass


def sig_of(sigs, name, default_params=8):
    s = sigs.get(name)
    if not s:
        return {"ret": "i", "params": ["i"] * default_params, "varargs": False, "guessed": True}
    for k in [s["ret"]] + s["params"]:
        if k not in ("v", "i", "p", "f", "d"):
            raise Unsupported("%s: parâmetro/retorno por valor %s" % (name, k))
    return s


def thunk_code(fname, func, sig):
    """native-callable function running translated `func` with the AAPCS64 registers"""
    params, sets, gi, fi = [], [], 0, 0
    for i, k in enumerate(sig["params"]):
        t = cls_type(k)
        params.append("%s a%d" % (t, i))
        if k in ("i", "p"):
            sets.append("c.x[%d] = a%d;" % (gi, i))
            gi += 1
        elif k == "f":
            sets.append("SetS(c.v[%d], a%d);" % (fi, i))
            fi += 1
        else:
            sets.append("SetD(c.v[%d], a%d);" % (fi, i))
            fi += 1
    if gi > 8 or fi > 8:
        raise Unsupported("%s: argumentos na pilha" % fname)
    ret = cls_type(sig["ret"])
    out = {"v": "", "i": " return c.x[0];", "p": " return c.x[0];", "f": " return c.v[0].f32[0];", "d": " return c.v[0].f64[0];"}[sig["ret"]]
    return ret, ", ".join(params), " ".join(sets), out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("analysis")
    ap.add_argument("lib")
    ap.add_argument("out")
    ap.add_argument("--dll", required=True)
    ap.add_argument("--host-dll")
    ap.add_argument("--host-name")
    ap.add_argument("--header", action="append", default=[])
    ap.add_argument("--profile", default="")
    a = ap.parse_args()
    an = json.load(open(a.analysis))
    os.makedirs(a.out, exist_ok=True)
    sigs = an["signatures"]
    lua = a.profile == "lua"

    # vtables of the guest's type_info classes (.symtab)
    e = ELFFile(open(a.lib, "rb"))
    symtab = e.get_section_by_name(".symtab") or e.get_section_by_name(".dynsym")
    syms = {s.name: s["st_value"] for s in symtab.iter_symbols() if s["st_value"]}
    vtables = [syms.get(n, 0) for n in TYPEINFO_VTABLES]

    host_exports = sorted(pe_exports(a.host_dll)) if a.host_dll else []
    boundary = dict(an["boundary_addrs"])
    for n in (LUA_EXTRA_BINDINGS if lua else []):
        boundary.setdefault(n, 0)
    missing = [n for n in boundary if n not in host_exports]
    if missing:
        raise SystemExit("a DLL host não exporta: %s" % ", ".join(missing))
    headers = "".join(open(h, encoding="utf-8", errors="replace").read() for h in a.header)

    L = []
    w = L.append
    w("// Generated by tools/native_glue.py for %s -- do not edit." % os.path.basename(a.lib))
    w("#include <cstdarg>\n#include <cstdint>\n#include <type_traits>\n#include <utility>\n#include <vector>\n")
    w('#include "recomp_native_module.h"\n#include "recomp_bridge.h"\n#include "native_adapter.h"\n#include "recomp_decls.h"\n')
    if a.header:
        w('extern "C"\n{')
        for h in a.header:
            w('#include "%s"' % os.path.basename(h))
        w("}\n")
    w("namespace recomp\n{")
    w("""
namespace
{
// guest register -> host parameter; function pointers become entry thunks
template <typename T>
struct Conv
{
    static T From(uint64_t v)
    {
        if constexpr (std::is_same_v<T, bool>)
            return (v & 0xff) != 0;
        else if constexpr (std::is_pointer_v<T> && std::is_function_v<std::remove_pointer_t<T>>)
            return reinterpret_cast<T>(HostCallable(v));
        else if constexpr (std::is_pointer_v<T>)
            return reinterpret_cast<T>(v);
        else
            return static_cast<T>(v);
    }
};
""")
    if lua:
        w(LUA_CONVERSIONS)
    w("""
template <typename T, size_t I, typename Regs>
T Arg(const Ctx& c)
{
    if constexpr (std::is_same_v<T, float>)
        return c.v[Regs::Index(I)].f32[0];
    else if constexpr (std::is_same_v<T, double>)
        return c.v[Regs::Index(I)].f64[0];
    else
    {
        static_assert(!std::is_class_v<T>, "aggregate parameters need a hand-written adapter");
        return Conv<T>::From(c.x[Regs::Index(I)]);
    }
}

template <typename F>
struct HostCall;

template <typename R, typename... A>
struct HostCall<R (*)(A...)>
{
    using Regs = native::ArgRegs<A...>;
    static_assert(Regs::Fits(), "stack parameters need a hand-written adapter");

    template <size_t... I>
    static void Call(Ctx& c, R (*f)(A...), std::index_sequence<I...>)
    {
        native::Enter(c);
        if constexpr (std::is_void_v<R>)
            f(Arg<A, I, Regs>(c)...);
        else
            native::SetResult<R>(c, f(Arg<A, I, Regs>(c)...));
    }

    static void Call(Ctx& c, R (*f)(A...)) { Call(c, f, std::index_sequence_for<A...>{}); }
};
}
""")
    # host function pointers and adapters
    bindings = []
    declared = {n for n in boundary if re.search(r"\b\(?%s\)?\s*\(" % re.escape(n), headers)}
    dwarf_typed = {}
    for name in sorted(boundary):
        if name in declared:
            w("static decltype(&::%s) p_%s;" % (name, name))
            continue
        # a function of the host DLL no header declares (the same source built
        # into both libraries): typed by the library's own DWARF description
        s = sigs.get(name)
        if not s or s.get("varargs") or any(k not in ("v", "i", "p", "f", "d") for k in [s["ret"]] + s["params"]):
            raise SystemExit("%s: sem protótipo nos headers nem assinatura DWARF utilizável" % name)
        dwarf_typed[name] = s
        w("static %s (*p_%s)(%s);" % (cls_type(s["ret"]), name, ", ".join(cls_type(k) for k in s["params"])))
    for name in sorted(boundary):
        if name in dwarf_typed:
            s = dwarf_typed[name]
            args, gi, fi = [], 0, 0
            for k in s["params"]:
                if k == "i":
                    args.append("c.x[%d]" % gi)
                    gi += 1
                elif k == "p":
                    args.append("HostCallable(c.x[%d])" % gi)
                    gi += 1
                elif k == "f":
                    args.append("c.v[%d].f32[0]" % fi)
                    fi += 1
                else:
                    args.append("c.v[%d].f64[0]" % fi)
                    fi += 1
            if gi > 8 or fi > 8:
                raise SystemExit("%s: argumentos na pilha" % name)
            call = "p_%s(%s)" % (name, ", ".join(args))
            res = {"v": "%s;", "i": "c.x[0] = %s;", "p": "c.x[0] = %s;", "f": "SetS(c.v[0], %s);",
                   "d": "SetD(c.v[0], %s);"}[s["ret"]] % call
            w("static void B_%s(Ctx& c) { native::Enter(c); %s }" % (name, res))
            bindings.append('    { "%s", %#x, B_%s, reinterpret_cast<void**>(&p_%s) },' % (name, boundary[name], name, name))
            continue
        variadic = re.search(r"\(?\b%s\b\)?\s*\([^;]*\.\.\.\s*\)\s*;" % re.escape(name), headers)
        if variadic:
            body = LUA_VARIADIC.get(name) if lua else None
            if body is None:
                raise SystemExit("%s é variádica e o perfil não tem adaptador para ela" % name)
            w("static void B_%s(Ctx& c)\n{%s\n}" % (name, body))
        else:
            w("static void B_%s(Ctx& c) { HostCall<decltype(&::%s)>::Call(c, p_%s); }" % (name, name, name))
        bindings.append('    { "%s", %#x, B_%s, reinterpret_cast<void**>(&p_%s) },' % (name, boundary[name], name, name))
    w("\nstatic const NativeBinding kBindings[] = {\n%s\n};" % "\n".join(bindings))

    # entry thunks of address-taken translated functions
    thunks, no_thunk = [], []
    abi_addrs = {int(k) for k in an["host_abi"]}
    for t in an["address_taken"]:
        if t["addr"] in abi_addrs:
            continue
        try:
            s = sig_of(sigs, t["name"])
            ret, params, sets, out = thunk_code(t["name"], "f_%x" % t["addr"], s)
        except Unsupported as ex:
            # reached only through the guest's own pointers (vtables...): a
            # native caller would need a hand-written thunk; HostCallable stops
            # with the name if the library ever hands it to native code
            no_thunk.append(str(ex))
            continue
        w("static %s T_%x(%s) { Ctx c{}; %s EnterGuest(f_%x, c);%s }" % (ret, t["addr"], params, sets, t["addr"], out))
        thunks.append('    { %#x, reinterpret_cast<void*>(&T_%x), f_%x, "%s" },' % (t["addr"], t["addr"], t["addr"], t["name"]))
    w("\nstatic const NativeThunk kThunks[] = {\n%s\n};" % "\n".join(thunks or ["    { 0, nullptr, nullptr, nullptr },"]))
    init = [i["addr"] for i in an["init_array"]]
    w("static const uint64_t kInit[] = { %s };" % ", ".join("%#x" % i for i in init or [0]))
    host_name = 'L"%s"' % a.host_name if a.host_name else "nullptr"
    w('\nstatic const NativeModule kModule = { L"%s", %s, kBindings, %d, kThunks, %d, kInit, %d, { %s } };'
      % (os.path.basename(a.lib), host_name, len(bindings), len(thunks), len(init), ", ".join("%#x" % v for v in vtables)))

    # exports
    w("""
[[noreturn]] static void Uncaught(const char* where, const GuestException& e)
{
    NativeFatal("%s: a C++ exception of the library left the exported function (std::terminate on Android): %s",
                where, GuestExceptionDescription(e).c_str());
}
""")
    def_lines = ["LIBRARY %s" % os.path.splitext(a.dll)[0], "EXPORTS"]
    for name, addr in sorted(an["exports_roots"].items()):
        # DUR_JNI_ONLOAD_ABI_V1: JNI entry point has a fixed ABI, even without DWARF.
        if name == "JNI_OnLoad":
            w('extern "C" int32_t X_JNI_OnLoad(void* vm, void* reserved)\n{\n'
              '    NativeModuleEnsure(kModule);\n'
              '    Ctx c{};\n'
              '    c.x[0] = reinterpret_cast<uint64_t>(vm);\n'
              '    c.x[1] = reinterpret_cast<uint64_t>(reserved);\n'
              '    try\n    {\n        EnterGuest(f_%x, c);\n    }\n'
              '    catch (const GuestException& e)\n    {\n        Uncaught("JNI_OnLoad", e);\n    }\n'
              '    return static_cast<int32_t>(c.x[0]);\n}\n' % addr)
            def_lines.append("    JNI_OnLoad=X_JNI_OnLoad")
            continue
        s = sig_of(sigs, name)
        if s.get("guessed"):
            print("aviso: %s sem assinatura DWARF: 8 argumentos inteiros" % name)
        ret, params, sets, out = thunk_code(name, "f_%x" % addr, s)
        ints = ["a%d" % i for i, k in enumerate(s["params"]) if k == "i"]
        trace = ('    const uint64_t args_[] = { %s };\n' % ", ".join(ints or ["0"]) +
                 '    NativeTraceCall("%s", %d, args_, c.x[0], %s);\n' % (name, len(ints), "true" if s["ret"] == "i" else "false"))
        w('extern "C" %s X_%s(%s)\n{\n    NativeModuleEnsure(kModule);\n'
          "    Ctx c{};\n    %s\n    try\n    {\n        EnterGuest(f_%x, c);\n    }\n"
          '    catch (const GuestException& e)\n    {\n        Uncaught("%s", e);\n    }\n%s   %s\n}\n'
          % (ret, name, params, sets, addr, name, trace, out or " return;"))
        def_lines.append("    %s=X_%s" % (name, name))
    own = set(an["exports_roots"])
    forwarded = []
    if a.host_name:
        mod = os.path.splitext(a.host_name)[0]
        for n in host_exports:
            # the C runtime's stdio functions a Windows build exports by accident
            # (legacy_stdio_definitions) are not part of its API: not forwarded,
            # so the module never links against another CRT's FILE functions
            if n not in own and not CRT_STDIO.search(n):
                def_lines.append("    %s=%s.%s" % (n, mod, n))
                forwarded.append(n)
        # link.exe writes a forwarder only for a module whose import library it
        # is given: one with exactly the forwarded names
        with open(os.path.join(a.out, "host.def"), "w", encoding="utf-8") as f:
            f.write("LIBRARY %s\nEXPORTS\n%s\n" % (mod, "\n".join("    " + n for n in forwarded)))
    w("}")
    with open(os.path.join(a.out, "module_glue.cpp"), "w", encoding="utf-8") as f:
        f.write("\n".join(L) + "\n")
    with open(os.path.join(a.out, "module.def"), "w", encoding="utf-8") as f:
        f.write("\n".join(def_lines) + "\n")
    if no_thunk:
        print("sem thunk nativo (%d, só chamadas pelo próprio código traduzido): %s" % (len(no_thunk), "; ".join(no_thunk[:6])))
    print("cola: %d exportadas, %d adaptadores para a DLL host, %d thunks, %d construtores estáticos, %d encaminhadas"
          % (len(an["exports_roots"]), len(bindings), len(thunks), len(init), len(forwarded)))


if __name__ == "__main__":
    main()
