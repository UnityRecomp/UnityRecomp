"""IL2CPP metadata layout derived from a Unity editor's libil2cpp sources.

from_sources(IL2CPP_DIR) -> {
    version: the metadata version the runtime accepts (asserted in the sources),
    header: table names in header order, header_entry_size: 8 (offset,size) or
            12 (offset,size,count, Unity 6000.3+),
    structs: {struct: {"fields": [(type, name)], "format": struct fmt, "size": n}},
    row_sizes: {header table: row size} (from the comment after each header field),
    source_files: [...] }

The header and the row structures are read from the C declarations
(il2cpp-metadata.h, vm/GlobalMetadataFileInternals.h); index typedefs from
il2cpp-metadata.h. Nothing is assumed per Unity version: the layout of a game's
metadata is the one of the editor that built it.

usage: python -I il2cpp_layouts.py UNITY_DIR_OR_IL2CPP_DIR [--json]
"""
import json, os, re, struct, sys

CTYPES = {"int32_t": "i", "uint32_t": "I", "int16_t": "h", "uint16_t": "H", "int8_t": "b", "uint8_t": "B",
          "int64_t": "q", "uint64_t": "Q", "int": "i", "char": "b"}

ROW_STRUCTS = ["Il2CppTypeDefinition", "Il2CppMethodDefinition", "Il2CppParameterDefinition", "Il2CppFieldDefinition",
               "Il2CppImageDefinition", "Il2CppAssemblyDefinition", "Il2CppPropertyDefinition", "Il2CppEventDefinition",
               "Il2CppGenericContainer", "Il2CppGenericParameter", "Il2CppFieldDefaultValue",
               "Il2CppParameterDefaultValue", "Il2CppFieldMarshaledSize", "Il2CppFieldRef", "Il2CppInterfaceOffsetPair",
               "Il2CppStringLiteral", "Il2CppMetadataUsageList", "Il2CppMetadataUsagePair", "Il2CppRGCTXDefinition",
               "Il2CppCustomAttributeTypeRange", "Il2CppCustomAttributeDataRange", "Il2CppWindowsRuntimeTypeNamePair",
               "Il2CppAssemblyNameDefinition", "Il2CppTypeDefinitionSizes"]


def _read_sources(il2cpp):
    lib = os.path.join(il2cpp, "libil2cpp")
    files = []
    for rel in ("il2cpp-metadata.h", "vm/GlobalMetadataFileInternals.h", "il2cpp-class-internals.h",
                "il2cpp-runtime-metadata.h", "vm/MetadataCache.cpp", "vm/GlobalMetadata.cpp"):
        p = os.path.join(lib, *rel.split("/"))
        if os.path.exists(p):
            files.append(p)
    if not files:
        raise SystemExit("fontes libil2cpp não encontradas em " + il2cpp)
    text = {p: open(p, encoding="utf-8", errors="replace").read() for p in files}
    return text


def _strip_comments(s):
    s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    return s


def _typedefs(all_text):
    td = {}
    for m in re.finditer(r"typedef\s+(u?int(?:8|16|32|64)_t)\s+(\w+)\s*;", all_text):
        td[m.group(2)] = m.group(1)
    return td


def _struct_body(text, name):
    m = re.search(r"typedef\s+struct\s+%s\s*\{(.*?)\}\s*%s\s*;" % (name, name), text, re.S)
    if not m:
        m = re.search(r"struct\s+%s\s*\{(.*?)\}\s*;" % name, text, re.S)
    return m.group(1) if m else None


def _fields(body, td, keep_comments=False):
    out = []
    body_nc = body if keep_comments else body
    # drop preprocessor branches that are not taken in a 64-bit release runtime: keep
    # the #if branch, drop #else (the sources use few of them in these structs)
    lines, skip = [], [False]
    for line in body_nc.splitlines():
        s = line.strip()
        if s.startswith("#if"):
            skip.append(skip[-1])
            continue
        if s.startswith("#else") or s.startswith("#elif"):
            skip[-1] = True
            continue
        if s.startswith("#endif"):
            skip.pop()
            continue
        if not skip[-1]:
            lines.append(line)
    for line in lines:
        code, _, comment = line.partition("//")
        code = _strip_comments(code).strip()
        m = re.match(r"(?:const\s+)?([A-Za-z_]\w*)\s+([A-Za-z_]\w*)\s*(?::\s*\d+)?\s*;", code)
        if not m:
            continue
        t, n = m.group(1), m.group(2)
        base = td.get(t, t)
        out.append((t, n, base, comment.strip()))
    return out


def _fmt(fields):
    f = "<"
    for t, n, base, _ in fields:
        c = CTYPES.get(base)
        if c is None:
            return None  # pointer or nested struct: not a flat file row
        f += c
    return f


def serialized_rows(il2cpp, td):
    """Unity 6000.5+ (metadata v107+): rows are serialized with variable-width
    indices (vm/MetadataDeserialization.cpp): Read<T> is a fixed field and
    ReadIndex<T>(ptr, sizes.X) takes 1, 2 or 4 bytes, GetIndexSize of the count
    of the table X indexes (vm/GlobalMetadata.cpp, SerializedIndexSizes).
    Returns ({struct: [(kind, value)]}, {sizes field: header table or
    "typesCount"}), or (None, None) for runtimes with fixed rows."""
    lib = os.path.join(il2cpp, "libil2cpp")
    p = os.path.join(lib, "vm", "MetadataDeserialization.cpp")
    g = os.path.join(lib, "vm", "GlobalMetadata.cpp")
    h = os.path.join(lib, "vm", "MetadataDeserialization.h")
    if not (os.path.exists(p) and os.path.exists(g) and os.path.exists(h)):
        return None, None
    src = open(p, encoding="utf-8", errors="replace").read()
    rows = {}
    for m in re.finditer(r"\n(Il2Cpp\w+)\s+Deserialize\w+\([^)]*\)\s*\{(.*?)\n\}", src, re.S):
        name, body = m.group(1), m.group(2)
        local = dict(re.findall(r"const auto (\w+)\s*=\s*sizes\.(\w+);", body))
        fields = []
        for r in re.finditer(r"ReadIndex<(\w+)>\(ptr,\s*([\w.]+)\)|Read<(\w+)>\(ptr\)", body):
            if r.group(1):
                v = r.group(2)
                v = v.split(".", 1)[1] if v.startswith("sizes.") else local.get(v, v)
                fields.append(("index", v))
            else:
                t = td.get(r.group(3), r.group(3))
                if t not in CTYPES:
                    raise SystemExit("MetadataDeserialization: tipo %s desconhecido em %s" % (r.group(3), name))
                fields.append(("fixed", struct.calcsize("<" + CTYPES[t])))
        if fields:
            rows[name] = fields
    order = re.findall(r"int (\w+) = 0;", open(h, encoding="utf-8", errors="replace").read())
    gsrc = open(g, encoding="utf-8", errors="replace").read()
    m = re.search(r"SerializedIndexSizes\s*\{(.*?)\};", gsrc, re.S)
    calls = []
    for arg in re.findall(r"GetIndexSize\(([^()]*)\)", m.group(1)) if m else []:
        terms = []
        for t in arg.split("+"):
            tm = re.fullmatch(r"\s*s_(GlobalMetadataHeader|Il2CppMetadataRegistration|GlobalMetadata_CodeRegistration)->(\w+)(\.count)?\s*", t)
            if not tm:
                raise SystemExit("SerializedIndexSizes: termo não reconhecido: %s" % t.strip())
            src_, fld = tm.group(1), tm.group(2)
            terms.append(fld if src_ == "GlobalMetadataHeader" else
                         ("meta:" if src_ == "Il2CppMetadataRegistration" else "code:") + fld)
        calls.append("+".join(terms))
    if len(calls) != len(order):
        raise SystemExit("SerializedIndexSizes: %d campos, %d inicializadores" % (len(order), len(calls)))
    tables = dict(zip(order, calls))
    # v108+: arrays whose stride is read from the header (T.size / T.count)
    for t in re.findall(r"(?:->|\.)(\w+)\.size\s*/\s*[\w>.-]*?(?:->|\.)\1\.count", gsrc):
        rows["@" + t] = [("stride", t)]
    # plain index arrays read with a serialized width: a function that takes
    # "x = s_SerializedIndexSizes.F;" and addresses s_GlobalMetadataHeader->T
    # directly (not through MetadataOffset<Row*>) reads T with the width of F
    for fm in re.finditer(r"\n[^\n]*\)\s*\n\{(.*?)\n\}", gsrc, re.S):
        body = fm.group(1)
        used = re.findall(r"=\s*s_SerializedIndexSizes\.(\w+);", body)
        if len(set(used)) != 1 or used[0] not in tables:
            continue
        for line in body.split("\n"):
            if "MetadataOffset" in line:
                continue
            for t in re.findall(r"s_GlobalMetadataHeader->(\w+)\.(?:offset|size)", line):
                rows["@" + t] = [("index", used[0])]
    return rows, tables


def index_size(n):
    """GetIndexSize (vm/MetadataDeserialization.cpp)."""
    return 1 if n <= 0xFF else 2 if n <= 0xFFFF else 4


def from_sources(il2cpp):
    if os.path.isdir(os.path.join(il2cpp, "editor_data", "il2cpp")):
        il2cpp = os.path.join(il2cpp, "editor_data", "il2cpp")
    text = _read_sources(il2cpp)
    alltext = "\n".join(text.values())
    td = _typedefs(alltext)
    hdr_body = None
    for p, t in text.items():
        hdr_body = _struct_body(t, "Il2CppGlobalMetadataHeader")
        if hdr_body:
            break
    if not hdr_body:
        raise SystemExit("Il2CppGlobalMetadataHeader não encontrado nas fontes")
    hf = _fields(hdr_body, td)
    names, row_comment, entry_size = [], {}, 8
    # Unity 6000.3+: Il2CppSectionMetadata { offset; size; count } members
    if any(base == "Il2CppSectionMetadata" or t == "Il2CppSectionMetadata" for t, n, base, c in hf):
        entry_size = 12
        for t, n, base, c in hf:
            if t == "Il2CppSectionMetadata":
                names.append(n)
                row_comment[n] = c
    else:
        for t, n, base, c in hf[2:]:
            if n.endswith("Offset"):
                k = n[:-len("Offset")]
                names.append(k)
                row_comment[k] = c
    structs = {}
    for s in ROW_STRUCTS:
        body = None
        for t in text.values():
            body = _struct_body(t, s)
            if body:
                break
        if not body:
            continue
        fl = _fields(body, td)
        fmt = _fmt(fl)
        structs[s] = {"fields": [(t, n) for t, n, _, _ in fl], "format": fmt,
                      "size": struct.calcsize(fmt) if fmt else None}
    row_sizes = {}
    for k, c in row_comment.items():
        m = re.search(r"(Il2Cpp\w+)", c or "")
        if m and m.group(1) in structs and structs[m.group(1)]["size"]:
            row_sizes[k] = structs[m.group(1)]["size"]
        elif c and re.search(r"\b(u?int(?:8|16|32)_t|TypeIndex|MethodIndex|\w+Index)\b", c):
            base = td.get(re.search(r"\b(u?int(?:8|16|32)_t|\w+Index)\b", c).group(1),
                          re.search(r"\b(u?int(?:8|16|32)_t|\w+Index)\b", c).group(1))
            if base in CTYPES:
                row_sizes[k] = struct.calcsize("<" + CTYPES[base])
    version = None
    for p, t in text.items():
        m = re.search(r"version\s*==\s*(\d+)", t) or re.search(r"kRequiredMetadataVersion\s*=\s*(\d+)", t) \
            or re.search(r"IL2CPP_METADATA_VERSION\s+(\d+)", t)
        if m:
            version = int(m.group(1))
            break
    serialized, index_tables = serialized_rows(il2cpp, td)
    row_structs = {}
    for k, c in row_comment.items():
        m = re.search(r"(Il2Cpp\w+)", c or "")
        if m:
            row_structs[k] = m.group(1)
    if serialized:  # row sizes depend on the game's counts: computed by validate()
        # plain index arrays found by serialized_rows ("@table")
        for k in row_comment:
            if "@" + k in serialized and not (serialized["@" + k][0][0] == "stride" and k in row_structs):
                row_structs[k] = "@" + k
        for k, sname in row_structs.items():
            if sname in serialized:
                row_sizes.pop(k, None)
    return {"version": version, "header": names, "header_entry_size": entry_size, "structs": structs,
            "row_sizes": row_sizes, "row_structs": row_structs, "serialized": serialized,
            "index_tables": index_tables, "source_files": sorted(os.path.relpath(p, il2cpp) for p in text)}


def serialized_sizes(meta_bytes, layout, types_count=None, binary_counts=None):
    """Per-game row sizes of a v107+ metadata: {table: bytes}. Index widths come
    from header counts ("a+b" sums them) or from the binary's registrations
    ("meta:typesCount", "code:invokerPointersCount"). Binary counts not given are
    tried with every width; the combination that makes every table whole is kept.
    Returns (rows, width of typeIndex)."""
    import itertools
    es, names = layout["header_entry_size"], layout["header"]
    counts = {n: struct.unpack_from("<i", meta_bytes, 8 + es * i + 8)[0] for i, n in enumerate(names)}
    sizes_of = {n: struct.unpack_from("<i", meta_bytes, 8 + es * i + 4)[0] for i, n in enumerate(names)}
    binary_counts = dict(binary_counts or {})
    if types_count:
        binary_counts["meta:typesCount"] = types_count
    widths, unknown = {}, []
    for f, src_ in layout["index_tables"].items():
        if src_ == "typesCount":
            src_ = "meta:typesCount"
        total, missing = 0, False
        for t in src_.split("+"):
            if ":" in t:
                if t in binary_counts:
                    total += binary_counts[t]
                else:
                    missing = True
            else:
                total += counts.get(t, 0)
        if missing:
            unknown.append(f)
        else:
            widths[f] = index_size(total)
    used = {v for fl in layout["serialized"].values() for k, v in fl if k == "index"}
    unknown = [f for f in unknown if f in used]
    best = None
    for combo in itertools.product([1, 2, 4], repeat=len(unknown)):
        w = dict(widths)
        w.update(zip(unknown, combo))
        rows = {}
        for table, sname in layout["row_structs"].items():
            fl = layout["serialized"].get(sname)
            if fl:
                if fl[0][0] == "stride":  # self-describing: size / count, a valid index width
                    c = counts.get(table, 0)
                    st = sizes_of.get(table, 0) // c if c else 4
                    rows[table] = st if st in (1, 2, 4) else -1
                    continue
                rows[table] = sum(v if k == "fixed" else w[v] for k, v in fl)
        bad = [t for t, r in rows.items() if counts.get(t, 0) * r != sizes_of.get(t, 0)]
        if not bad:
            return rows, w.get("typeIndex")
        if best is None or len(bad) < len(best[2]):
            best = (rows, w.get("typeIndex"), bad)
    return best[0], best[1]


# ---------------------------------------------------------------------------
# The layout the pipeline uses (il2cpp_versions.LAYOUTS shape), derived from the
# sources: row formats + field indices, Il2CppType byref bit, Il2CppCodeRegistration /
# Il2CppCodeGenModule offsets (64-bit target), InvokerMethod arity.

TYPEDEF_KEYS = dict(name="nameIndex", ns="namespaceIndex", declaring="declaringTypeIndex", element="elementTypeIndex",
                    fieldStart="fieldStart", methodStart="methodStart", method_count="method_count",
                    field_count="field_count", bitfield="bitfield")
METHOD_KEYS = dict(name="nameIndex", ret="returnType", paramStart="parameterStart", methodIndex="methodIndex",
                   invokerIndex="invokerIndex", reverseIndex="reversePInvokeWrapperIndex", token="token",
                   flags="flags", iflags="iflags", paramCount="parameterCount")
CODE_PAIRS = dict(methods=("methodPointersCount", "methodPointers"),
                  reverse=("reversePInvokeWrapperCount", "reversePInvokeWrappers"),
                  generic=("genericMethodPointersCount", "genericMethodPointers"),
                  invokers=("invokerPointersCount", "invokerPointers"),
                  attributes=("customAttributeCount", "customAttributeGenerators"),
                  interop=("interopDataCount", "interopData"),
                  modules=("codeGenModulesCount", "codeGenModules"))
MODULE_KEYS = dict(count="methodPointerCount", pointers="methodPointers", adjustor_count="adjustorThunkCount",
                   adjustors="adjustorThunks", reverse_count="reversePInvokeWrapperCount",
                   reverse="reversePInvokeWrapperIndices", initializer="moduleInitializer")


def _c_struct_offsets(body, td, fnptrs):
    """[(name, offset, size)] of a C struct on a 64-bit target (LP64/LLP64 agree for these)."""
    out, off = [], 0
    lines, skip = [], [False]
    for line in _strip_comments(body).splitlines():
        s = line.split("//")[0].strip()
        if s.startswith("#if"):
            skip.append(skip[-1]); continue
        if s.startswith("#else") or s.startswith("#elif"):
            skip[-1] = True; continue
        if s.startswith("#endif"):
            skip.pop(); continue
        if not skip[-1] and s:
            lines.append(s)
    for s in lines:
        m = re.match(r"(?:const\s+)?(?:struct\s+)?(\w+)\s*(\*+)?\s*(?:const\s+)?(\**)\s*(\w+)\s*;", s)
        if not m:
            raise ValueError("campo não interpretado: %r" % s)
        t, ptr, n = m.group(1), (m.group(2) or "") + m.group(3), m.group(4)
        if ptr or t in fnptrs:
            size = 8
        else:
            base = td.get(t, t)
            if base not in CTYPES:
                raise ValueError("tipo sem tamanho conhecido: %s %s" % (t, n))
            size = struct.calcsize("<" + CTYPES[base])
        off = (off + size - 1) // size * size
        out.append((n, off, size))
        off += size
    return out


def pipeline_layout(il2cpp, unity=None):
    if os.path.isdir(os.path.join(il2cpp, "editor_data", "il2cpp")):
        il2cpp = os.path.join(il2cpp, "editor_data", "il2cpp")
    base = from_sources(il2cpp)
    lib = os.path.join(il2cpp, "libil2cpp")
    text = {}
    for rel in ("il2cpp-class-internals.h", "il2cpp-runtime-metadata.h", "il2cpp-metadata.h", "il2cpp-api-types.h",
                "il2cpp-config-api.h"):
        p = os.path.join(lib, rel)
        if os.path.exists(p):
            text[rel] = open(p, encoding="utf-8", errors="replace").read()
    alltext = "\n".join(text.values())
    td = _typedefs(alltext)
    for m in re.finditer(r"typedef\s+(\w+)\s+(\w+)\s*;", alltext):  # int32 aliases (CustomAttributeIndex...)
        if m.group(1) in td and m.group(2) not in td:
            td[m.group(2)] = td[m.group(1)]
    fnptrs = set(re.findall(r"typedef\s+[\w\s\*]+?\(\s*\*\s*(\w+)\s*\)", alltext))
    probs = []

    def rowfmt(sname, keys):
        d = base["structs"].get(sname)
        if not d or not d["format"]:
            probs.append("%s sem formato plano" % sname)
            return None
        names = [n for t, n in d["fields"]]
        return (d["format"], {k: names.index(v) for k, v in keys.items() if v in names})

    lay = {"unity": unity or "?", "version": base["version"], "header": base["header"],
           "header_entry_size": base["header_entry_size"],
           "typedef": rowfmt("Il2CppTypeDefinition", TYPEDEF_KEYS),
           "method": rowfmt("Il2CppMethodDefinition", METHOD_KEYS)}
    # Il2CppType bitfield: attrs:16 type:8 num_mods:N byref:1
    tb = _struct_body(alltext, "Il2CppType") or ""
    bit = 0
    for w, n in re.findall(r"(?:unsigned\s+int|Il2CppTypeEnum)\s+(\w+)\s*:\s*(\d+)", tb):
        if w == "byref":
            lay["byref_bit"] = bit
            break
        bit += int(n)
    else:
        probs.append("Il2CppType.byref não encontrado")
    # registration structs
    for sname, key in (("Il2CppCodeRegistration", "code"), ("Il2CppCodeGenModule", "module")):
        body = _struct_body(alltext, sname)
        if not body:
            lay[key] = {}
            continue
        try:
            fl = _c_struct_offsets(body, td, fnptrs)
        except ValueError as ex:
            probs.append("%s: %s" % (sname, ex))
            lay[key] = None
            continue
        off = {n: o for n, o, s in fl}
        if key == "module":
            lay[key] = {k: off.get(v) for k, v in MODULE_KEYS.items()}
            continue
        code = {k: (off[c], off[p]) if c in off and p in off else None for k, (c, p) in CODE_PAIRS.items()}
        code["adjustors"] = ((off["genericMethodPointersCount"], off["genericAdjustorThunks"])
                             if "genericAdjustorThunks" in off else None)
        code["unresolved"] = None
        cnt = next((n for n in ("unresolvedIndirectCallCount", "unresolvedVirtualCallCount") if n in off), None)
        if cnt:
            names = [n for n, o, s in fl]
            ptrs = []
            for n in names[names.index(cnt) + 1:]:
                if not n.startswith("unresolved"):
                    break
                ptrs.append(off[n])
            code["unresolved"] = (off[cnt], ptrs)
        lay[key] = code
    m = re.search(r"typedef\s+\w+\s*\*?\s*\(\s*\*\s*InvokerMethod\s*\)\s*\(([^)]*MethodInfo[^)]*)\)", alltext)
    if m:
        lay["invoker_args"] = len([a for a in m.group(1).split(",") if a.strip()])
    else:
        probs.append("InvokerMethod não encontrado")
    lay["problems"] = probs
    return lay


def compare_pipeline(derived, hand):
    """Differences between a derived pipeline layout and a hand-written one (None-valued keys = absent)."""
    diffs = []
    def norm(d):
        return {k: v for k, v in (d or {}).items() if v is not None}
    if derived["header"] != hand["header"]:
        diffs.append("cabeçalho")
    for k in ("typedef", "method"):
        a, b = derived.get(k), hand.get(k)
        if not a or struct.calcsize(a[0]) != struct.calcsize(b[0]):
            diffs.append("%s: tamanho" % k)
        elif {x: a[1].get(x) for x in b[1]} != b[1]:
            diffs.append("%s: índices %s" % (k, {x: (a[1].get(x), b[1][x]) for x in b[1] if a[1].get(x) != b[1][x]}))
    if derived.get("byref_bit") != hand.get("byref_bit"):
        diffs.append("byref_bit %s/%s" % (derived.get("byref_bit"), hand.get("byref_bit")))
    if derived.get("invoker_args") != hand.get("invoker_args"):
        diffs.append("invoker_args %s/%s" % (derived.get("invoker_args"), hand.get("invoker_args")))
    for k in ("code", "module"):
        a = {x: (tuple(v[0:1]) + (list(v[1]) if isinstance(v[1], (list, tuple)) else v[1],)) if isinstance(v, tuple) else v
             for x, v in norm(derived.get(k)).items()}
        b = {x: (tuple(v[0:1]) + (list(v[1]) if isinstance(v[1], (list, tuple)) else v[1],)) if isinstance(v, tuple) else v
             for x, v in norm(hand.get(k)).items()}
        for x in sorted(set(a) | set(b)):
            if x in b and a.get(x) != b[x]:
                diffs.append("%s.%s %s/%s" % (k, x, a.get(x), b[x]))
    return diffs


def save(layout, path):
    json.dump(layout, open(path, "w", encoding="utf-8"), indent=1)


def validate(meta_bytes, layout):
    """Checks a metadata file against a source layout: version, header size,
    tables inside the file, whole rows. Returns (ok, [problems])."""
    probs = []
    sanity, ver = struct.unpack_from("<Ii", meta_bytes, 0)
    if sanity != 0xFAB11BAF:
        return False, ["sem assinatura"]
    if layout.get("version") is not None and ver != layout["version"]:
        probs.append("versão %d, o runtime das fontes exige %d" % (ver, layout["version"]))
    es, names = layout["header_entry_size"], layout["header"]
    hsize = 8 + es * len(names)
    first = struct.unpack_from("<i", meta_bytes, 8)[0]
    if first != hsize:
        probs.append("primeira tabela em %d, o cabeçalho das fontes termina em %d" % (first, hsize))
    row_sizes = dict(layout["row_sizes"])
    if layout.get("serialized") and es == 12:
        rows, tw = serialized_sizes(meta_bytes, layout)
        row_sizes.update(rows)
    for i, n in enumerate(names):
        off, sz = struct.unpack_from("<ii", meta_bytes, 8 + es * i)
        if off < 0 or sz < 0 or off + sz > len(meta_bytes) or (sz and off < hsize):
            probs.append("%s fora do arquivo (%d+%d)" % (n, off, sz))
            continue
        rs = row_sizes.get(n)
        if rs and sz % rs:
            probs.append("%s: %d bytes não é múltiplo da linha de %d bytes" % (n, sz, rs))
        if es == 12:
            cnt = struct.unpack_from("<i", meta_bytes, 8 + es * i + 8)[0]
            if rs and cnt * rs != sz:
                probs.append("%s: contagem %d x %d != %d" % (n, cnt, rs, sz))
    return not probs, probs


def main():
    lay = from_sources(sys.argv[1])
    if "--json" in sys.argv:
        print(json.dumps(lay, indent=1))
        return
    print("metadata v%s, %d tabelas (%d bytes por entrada)" % (lay["version"], len(lay["header"]), lay["header_entry_size"]))
    for s, d in lay["structs"].items():
        print("  %-34s %s bytes  %s" % (s, d["size"], d["format"]))
    print("linhas por tabela:", lay["row_sizes"])


if __name__ == "__main__":
    main()
