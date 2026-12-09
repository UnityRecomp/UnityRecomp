"""The game's generated code: every function of the il2cpp section, plus the
functions outside it that the registration tables point at (invokers,
attribute generators, generic method pointers, ...) and the managed methods
whose bodies landed in .text.

usage: python -I generated_set.py GAME.so CODE_REG META_REG functions.json methods.json out.json
"""
import json, os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from il2cpp_metadata import RelocatedImage


def main():
    so, code_reg, meta_reg, funcs_path, methods_path, out_path = sys.argv[1], int(sys.argv[2], 16), \
        int(sys.argv[3], 16), sys.argv[4], sys.argv[5], sys.argv[6]
    img = RelocatedImage(so)
    funcs = {f["addr"]: f for f in json.load(open(funcs_path))["functions"]}
    gen = {a for a, f in funcs.items() if f["sec"] == "il2cpp"}
    extra = {}

    def table(count_off, ptr_off, kind, stride=8, fields=(0,)):
        n, p = img.u32(code_reg + count_off), img.ptr(code_reg + ptr_off)
        for i in range(n):
            for fo in fields:
                t = img.ptr(p + stride * i + fo)
                if t and t in funcs and t not in gen:
                    extra.setdefault(t, kind)

    from il2cpp_versions import layout
    version = int(sys.argv[sys.argv.index("--version") + 1]) if "--version" in sys.argv else 24
    L = layout(version)
    C, MOD = L["code"], L["module"]
    table(*C["reverse"], "reverse_pinvoke")
    table(*C["generic"], "generic_method")
    if C.get("adjustors"):
        table(*C["adjustors"], "generic_adjustor")
    table(*C["invokers"], "invoker")
    if C.get("attributes"):
        table(*C["attributes"], "attribute_generator")
    for ptr_off in C["unresolved"][1]:
        table(C["unresolved"][0], ptr_off, "unresolved_call")
    table(*C["interop"], "interop", 56, (0, 8, 16, 24, 32))
    if C.get("methods"):
        table(*C["methods"], "method")
    if C.get("modules"):
        nmod, mods = img.u32(code_reg + C["modules"][0]), img.ptr(code_reg + C["modules"][1])
        for m in range(nmod):
            mp = img.ptr(mods + 8 * m)
            count, ptrs = img.u32(mp + MOD["count"]), img.ptr(mp + MOD["pointers"])
            for i in range(count):
                t = img.ptr(ptrs + 8 * i)
                if t and t in funcs and t not in gen:
                    extra.setdefault(t, "method")
            if MOD.get("adjustors"):
                na, pa = img.u32(mp + MOD["adjustor_count"]), img.ptr(mp + MOD["adjustors"])
                for i in range(na):
                    t = img.ptr(pa + 16 * i + 8)  # {uint32 token; Il2CppMethodPointer thunk}
                    if t and t in funcs and t not in gen:
                        extra.setdefault(t, "adjustor")
            if MOD.get("initializer"):
                t = img.ptr(mp + MOD["initializer"])
                if t and t in funcs and t not in gen:
                    extra.setdefault(t, "module_initializer")
    for m in json.load(open(methods_path)):
        if m["addr"] in funcs and m["addr"] not in gen:
            extra.setdefault(m["addr"], "method")
    from collections import Counter
    print("il2cpp section functions:", len(gen), " generated functions in .text:", len(extra), dict(Counter(extra.values())))
    json.dump({"generated": sorted(gen | set(extra)), "outside_section": {str(k): v for k, v in extra.items()}},
              open(out_path, "w"))


if __name__ == "__main__":
    main()
