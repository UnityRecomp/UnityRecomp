"""Reads an IL2CPP global-metadata.dat together with the
game's ARM64 libil2cpp.so and lists every managed method that has code:
address, full name and the signature string IL2CPP uses for internal calls
(the same format as libil2cpp.icalls), plus the icall trampolines.

usage: python -I il2cpp_metadata.py GAME.so global-metadata.dat CODE_REG META_REG out.json
       (CODE_REG / META_REG: image offsets, hex)
"""
import json, struct, sys, os
from elftools.elf.elffile import ELFFile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image

HEADER_FIELDS = """stringLiteral stringLiteralData string events properties methods parameterDefaultValues
fieldDefaultValues fieldAndParameterDefaultValueData fieldMarshaledSizes parameters fields genericParameters
genericParameterConstraints genericContainers nestedTypes interfaces vtableMethods interfaceOffsets
typeDefinitions images assemblies metadataUsageLists metadataUsagePairs fieldRefs referencedAssemblies
attributesInfo attributeTypes unresolvedVirtualCallParameterTypes unresolvedVirtualCallParameterRanges
windowsRuntimeTypeNames exportedTypeDefinitions""".split()

PRIM = {0x01: "System.Void", 0x02: "System.Boolean", 0x03: "System.Char", 0x04: "System.SByte", 0x05: "System.Byte",
        0x06: "System.Int16", 0x07: "System.UInt16", 0x08: "System.Int32", 0x09: "System.UInt32",
        0x0a: "System.Int64", 0x0b: "System.UInt64", 0x0c: "System.Single", 0x0d: "System.Double",
        0x0e: "System.String", 0x16: "System.TypedReference", 0x18: "System.IntPtr", 0x19: "System.UIntPtr",
        0x1c: "System.Object"}


class RelocatedImage(Image):
    """Image whose pointer reads see R_AARCH64_RELATIVE values."""

    def __init__(self, path):
        super().__init__(path)
        self.rel = {}
        for s in self.elf.iter_sections():
            if s.name == ".rela.dyn":
                for r in s.iter_relocations():
                    if r["r_info_type"] == 1027:
                        self.rel[r["r_offset"]] = r["r_addend"]

    def ptr(self, va):
        if va in self.rel:
            return self.rel[va]
        try:
            return self.u64(va)
        except ValueError:
            return 0  # .bss: zero until the program runs

    def cstr(self, va):
        raw = self.read(va, 512)
        return raw[:raw.index(b"\0")].decode("utf-8", "replace")


class Metadata:
    def __init__(self, path):
        self.d = open(path, "rb").read()
        sanity, self.version = struct.unpack_from("<Ii", self.d, 0)
        if sanity != 0xFAB11BAF:
            raise SystemExit("bad metadata sanity")
        from il2cpp_versions import layout
        self.L = layout(self.version)
        if self.L.get("unity") == "2018.4.12f1":
            header_size = 8 + 8 * len(self.L["header"])
            if len(self.d) < header_size or struct.unpack_from("<i", self.d, 8)[0] != header_size:
                raise SystemExit("not a conventional Unity 2018.4.12f1 metadata header")
            for i, name in enumerate(self.L["header"]):
                off, size = struct.unpack_from("<ii", self.d, 8 + 8 * i)
                if off < 0 or size < 0 or off + size > len(self.d) or (size and off < header_size):
                    raise SystemExit("invalid metadata table: " + name)
            rows = {"typeDefinitions": self.L["typedef"][0], "methods": self.L["method"][0],
                    "parameters": "<iIi", "fields": "<iiI", "images": "<10i", "rgctxEntries": "<ii"}
            for name, fmt in rows.items():
                i = self.L["header"].index(name)
                if struct.unpack_from("<i", self.d, 12 + 8 * i)[0] % struct.calcsize(fmt):
                    raise SystemExit("invalid metadata row size: " + name)
        self.h = {}
        for i, n in enumerate(self.L["header"]):
            self.h[n] = struct.unpack_from("<ii", self.d, 8 + 8 * i)

    def table(self, name, fmt):
        off, size = self.h[name]
        sz = struct.calcsize(fmt)
        return [struct.unpack_from(fmt, self.d, off + i * sz) for i in range(size // sz)]

    def string(self, idx):
        off = self.h["string"][0] + idx
        return self.d[off:self.d.index(b"\0", off)].decode("utf-8", "replace")


def main():
    so, meta_path, code_reg, meta_reg, out_path = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), int(sys.argv[4], 16), sys.argv[5]
    img = RelocatedImage(so)
    md = Metadata(meta_path)
    print("metadata v%d" % md.version)
    L = md.L
    tfmt, TD = L["typedef"]
    mfmt, MD = L["method"]
    BYREF = L["byref_bit"]
    typedefs = md.table("typeDefinitions", tfmt)
    methods = md.table("methods", mfmt)
    params = md.table("parameters", "<iIi")
    images = md.table("images", "<10i")

    # metadata registration: types
    types_count = struct.unpack_from("<i", img.read(meta_reg + 6 * 8, 4))[0]
    types_ptr = img.ptr(meta_reg + 7 * 8)

    def il2cpp_type(index):
        p = img.ptr(types_ptr + 8 * index)
        data = img.ptr(p)
        bits = img.u32(p + 8)
        return p, data, (bits >> 16) & 0xFF, (bits >> BYREF) & 1

    def generic_def_index(gc):
        """Typedef index of an Il2CppGenericClass's definition."""
        if md.version >= 27:  # const Il2CppType* type
            return img.ptr(img.ptr(gc)) & 0xFFFFFFFF
        return img.u32(gc)

    def typedef_name(ti):
        t = typedefs[ti]
        name = md.string(t[TD["name"]])
        ns = md.string(t[TD["ns"]])
        decl = t[TD["declaring"]]
        if decl >= 0:
            # declaringTypeIndex is a TypeIndex: resolve to its typedef
            _, ddata, dkind, _ = il2cpp_type(decl)
            return type_name_from_ptr(ddata, dkind, None) + "/" + name
        return (ns + "." if ns else "") + name

    def type_name_from_ptr(data, kind, p):
        if kind in PRIM:
            return PRIM[kind]
        if kind in (0x11, 0x12):  # VALUETYPE, CLASS: data is a typedef index
            return typedef_name(data & 0xFFFFFFFF if data < 0x80000000 else data - (1 << 32))
        if kind in (0x0f, 0x1d):  # PTR, SZARRAY: data points to the element Il2CppType
            bits = img.u32(data + 8)
            ek = (bits >> 16) & 0xFF
            en = type_name_from_ptr(img.ptr(data), ek, data)
            return en + ("*" if kind == 0x0f else "[]")
        if kind == 0x14:  # ARRAY: Il2CppArrayType {etype, rank, ...}
            et = img.ptr(data)
            bits = img.u32(et + 8)
            rank = img.read(data + 8, 1)[0]
            return type_name_from_ptr(img.ptr(et), (bits >> 16) & 0xFF, et) + "[" + "," * (rank - 1) + "]"
        if kind == 0x15:  # GENERICINST: Il2CppGenericClass {typeDefinitionIndex, context{class_inst, method_inst}}
            tdi = generic_def_index(data)
            inst = img.ptr(data + 8)
            n = img.u32(inst)
            argv = img.ptr(inst + 8)
            args = []
            for k in range(n):
                ap = img.ptr(argv + 8 * k)
                bits = img.u32(ap + 8)
                args.append(type_name_from_ptr(img.ptr(ap), (bits >> 16) & 0xFF, ap))
            return typedef_name(tdi) + "<" + ",".join(args) + ">"
        if kind in (0x13, 0x1e):
            return "T" if kind == 0x13 else "M"
        return "?%x" % kind

    def type_name(index):
        p, data, kind, byref = il2cpp_type(index)
        return type_name_from_ptr(data, kind, p) + ("&" if byref else "")

    # ---- ABI keys (tools/recomp/abi.py): P, ints, float/double, void, S<size>_<align>_<class>
    fields = md.table("fields", "<iiI")
    sizes_ptr = img.ptr(meta_reg + 13 * 8)
    PRIM_KEY = {0x01: "void", 0x02: "bool", 0x03: "Il2CppChar", 0x04: "int8_t", 0x05: "uint8_t", 0x06: "int16_t",
                0x07: "uint16_t", 0x08: "int32_t", 0x09: "uint32_t", 0x0a: "int64_t", 0x0b: "uint64_t",
                0x0c: "float", 0x0d: "double", 0x18: "intptr_t", 0x19: "uintptr_t"}
    LEAF_SIZE = {"bool": 1, "Il2CppChar": 2, "int8_t": 1, "uint8_t": 1, "int16_t": 2, "uint16_t": 2, "int32_t": 4,
                 "uint32_t": 4, "int64_t": 8, "uint64_t": 8, "float": 4, "double": 8, "intptr_t": 8,
                 "uintptr_t": 8, "P": 8}
    vt_cache = {}

    def leaves(ti, depth=0):
        """Flattened instance field kinds of value type ti: list of ('f'|'d'|'i', size) or None."""
        if depth > 8:
            return None
        t = typedefs[ti]
        out = []
        for fi in range(t[TD["fieldStart"]], t[TD["fieldStart"]] + t[TD["field_count"]]):
            p, data, kind, byref = il2cpp_type(fields[fi][1])
            attrs = img.u32(p + 8) & 0xFFFF
            if attrs & 0x10:  # static
                continue
            k = key_of(data, kind, byref, depth + 1)
            if k is None:
                return None
            if k.startswith("S"):
                sub = leaves(int(k.split("_")[-1][1:]), depth + 1) if k.endswith(tuple("0123456789")) else None
                if sub is None:
                    return None
                out += sub
            else:
                out.append(("f" if k == "float" else "d" if k == "double" else "i", LEAF_SIZE.get(k, 8)))
        return out

    def vt_key(ti, depth=0):
        if ti in vt_cache:
            return vt_cache[ti]
        vt_cache[ti] = None
        t = typedefs[ti]
        if t[TD["bitfield"]] & 2:  # enum: its underlying type
            p, data, kind, byref = il2cpp_type(t[TD["element"]])
            vt_cache[ti] = PRIM_KEY.get(kind, "int32_t")
            return vt_cache[ti]
        sp = img.ptr(sizes_ptr + 8 * ti)
        size = img.u32(sp) - 16 if sp else 0
        lv = leaves(ti, depth)
        if lv is None or size <= 0:
            return None
        align = max([s for _, s in lv] + [1])
        kinds = {k for k, _ in lv}
        if lv and len(lv) <= 4 and kinds in ({"f"}, {"d"}):
            cls = "hfa%d%s" % (len(lv), "f" if kinds == {"f"} else "d")
        elif size <= 16:
            cls = "int%d" % ((size + 7) // 8)
        else:
            cls = "indirect"
        vt_cache[ti] = "S%d_%d_%s_T%d" % (size, align, cls, ti)
        return vt_cache[ti]

    def key_of(data, kind, byref, depth=0):
        if byref:
            return "P"
        if kind in PRIM_KEY:
            return PRIM_KEY[kind]
        if kind == 0x11:
            return vt_key(data, depth)
        if kind in (0x0e, 0x0f, 0x12, 0x14, 0x1c, 0x1d):
            return "P"
        if kind == 0x15:  # generic instance: class -> P, struct -> unknown
            tdi = generic_def_index(data)
            return None if typedefs[tdi][TD["bitfield"]] & 1 else "P"
        return None  # VAR/MVAR and the rest: unknown here

    def type_key(index):
        p, data, kind, byref = il2cpp_type(index)
        k = key_of(data, kind, byref)
        return k.rsplit("_T", 1)[0] if k and k.startswith("S") else k

    # Stock 2018 has one global method pointer table, not modules.
    old_global = bool(L["code"].get("methods"))
    if old_global:
        co, po = L["code"]["methods"]
        global_count, global_ptrs = img.u32(code_reg + co), img.ptr(code_reg + po)
        if global_count > 10_000_000 or (global_count and not global_ptrs):
            raise SystemExit("invalid global method table")
    else:
        # code registration: codeGenModules
        n_modules = img.u32(code_reg + L["code"]["modules"][0])
        modules_ptr = img.ptr(code_reg + L["code"]["modules"][1])
        modules = {}
        reverse_tokens = {}
        for m in range(n_modules):
            mp = img.ptr(modules_ptr + 8 * m)
            name = img.cstr(img.ptr(mp))
            count = img.u32(mp + 8)
            ptrs = img.ptr(mp + 16)
            modules[name] = (count, ptrs)
            # reverse P/Invoke wrappers: (method token, index in CodeRegistration.reversePInvokeWrappers)
            MODL = L["module"]
            rn, rp = img.u32(mp + MODL["reverse_count"]), img.ptr(mp + MODL["reverse"])
            for i in range(rn if rp else 0):
                reverse_tokens[(name, img.u32(rp + 24 * i))] = struct.unpack("<i", img.read(rp + 24 * i + 4, 4))[0]

    out = []
    reverse = []
    for im in images:
        iname = md.string(im[0])
        if old_global:
            count, ptrs = global_count, global_ptrs
        else:
            if iname not in modules:
                continue
            count, ptrs = modules[iname]
        for ti in range(im[2], im[2] + im[3]):
            t = typedefs[ti]
            cls = typedef_name(ti)
            mstart, mcount = t[TD["methodStart"]], t[TD["method_count"]]
            for mi in range(mstart, mstart + mcount):
                m = methods[mi]
                if old_global:
                    rindex = m[MD["reverseIndex"]]
                    if rindex < 0:
                        rindex = None
                else:
                    rindex = reverse_tokens.get((iname, m[MD["token"]]))
                if rindex is not None:
                    try:
                        rkeys = [type_key(params[pi][2]) for pi in range(m[MD["paramStart"]], m[MD["paramStart"]] + m[MD["paramCount"]])]
                        rret = type_key(m[MD["ret"]])
                    except Exception:
                        rkeys, rret = None, None
                    reverse.append({"index": rindex, "name": cls + "::" + md.string(m[MD["name"]]),
                                    "ret": rret, "params": rkeys})
                if old_global:
                    index = m[MD["methodIndex"]]
                else:
                    index = (m[MD["token"]] & 0xFFFFFF) - 1
                if not 0 <= index < count:
                    continue
                addr = img.ptr(ptrs + 8 * index)
                if not addr:
                    continue
                pnames = []
                for pi in range(m[MD["paramStart"]], m[MD["paramStart"]] + m[MD["paramCount"]]):
                    try:
                        pnames.append(type_name(params[pi][2]))
                    except Exception:
                        pnames.append("?")
                mname = md.string(m[MD["name"]])
                try:
                    keys = [type_key(params[pi][2]) for pi in range(m[MD["paramStart"]], m[MD["paramStart"]] + m[MD["paramCount"]])]
                    ret = type_key(m[MD["ret"]])
                except Exception:
                    keys, ret = [None], None
                if not m[MD["flags"]] & 0x10:  # instance method: `this` first
                    keys = ["P"] + keys
                out.append({"addr": addr, "name": cls + "::" + mname,
                            "sig": cls + "::" + mname + "(" + ",".join(pnames) + ")",
                            "ret": ret, "params": keys if None not in keys and ret else None,
                            "flags": m[MD["flags"]], "iflags": m[MD["iflags"]], "image": iname})
    out.sort(key=lambda x: x["addr"])
    print("methods with code:", len(out))
    json.dump(out, open(out_path, "w"), indent=0)
    reverse.sort(key=lambda r: r["index"])
    json.dump(reverse, open(os.path.join(os.path.dirname(os.path.abspath(out_path)), "reverse_wrappers.json"), "w"), indent=0)
    print("reverse P/Invoke wrappers:", len(reverse))


if __name__ == "__main__":
    main()
