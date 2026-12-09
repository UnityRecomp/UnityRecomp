"""Per-version layouts of the IL2CPP metadata and registration structures
(from each Unity version's libil2cpp sources). Every tool that reads
global-metadata.dat or the registration tables takes its offsets from here.

  24 -> Unity 2018.4.12f1 or 2019.x, according to the editor version
  31 -> Unity 2021.3.56f2 or 2022.x
"""

HEADER_24 = """stringLiteral stringLiteralData string events properties methods parameterDefaultValues
fieldDefaultValues fieldAndParameterDefaultValueData fieldMarshaledSizes parameters fields genericParameters
genericParameterConstraints genericContainers nestedTypes interfaces vtableMethods interfaceOffsets
typeDefinitions images assemblies metadataUsageLists metadataUsagePairs fieldRefs referencedAssemblies
attributesInfo attributeTypes unresolvedVirtualCallParameterTypes unresolvedVirtualCallParameterRanges
windowsRuntimeTypeNames exportedTypeDefinitions""".split()

HEADER_31 = """stringLiteral stringLiteralData string events properties methods parameterDefaultValues
fieldDefaultValues fieldAndParameterDefaultValueData fieldMarshaledSizes parameters fields genericParameters
genericParameterConstraints genericContainers nestedTypes interfaces vtableMethods interfaceOffsets
typeDefinitions images assemblies fieldRefs referencedAssemblies attributeData attributeDataRange
unresolvedIndirectCallParameterTypes unresolvedIndirectCallParameterRanges windowsRuntimeTypeNames
windowsRuntimeStrings exportedTypeDefinitions""".split()

LAYOUTS = {
    24: {
        "unity": "2019.x",
        "header": HEADER_24,
        # Il2CppTypeDefinition: name ns byval byref declaring parent element genericContainer | flags |
        # fieldStart methodStart eventStart propertyStart nestedStart interfacesStart vtableStart ioffStart |
        # method property field event nested vtable interfaces ioff counts | bitfield token
        "typedef": ("<8iI8i8HII", dict(name=0, ns=1, declaring=4, element=6, fieldStart=9, methodStart=10,
                                     method_count=17, field_count=19, bitfield=25)),
        # Il2CppMethodDefinition: name declaringType returnType parameterStart genericContainer token | flags iflags slot paramCount
        "method": ("<6i4H", dict(name=0, ret=2, paramStart=3, token=5, flags=6, iflags=7, paramCount=9)),
        "byref_bit": 30,
        # Il2CppCodeRegistration offsets
        "code": dict(reverse=(0, 8), generic=(16, 24), invokers=(32, 40), attributes=(48, 56),
                     unresolved=(64, [72]), interop=(80, 88), modules=(112, 120)),
        # Il2CppCodeGenModule offsets
        "module": dict(count=8, pointers=16, reverse_count=32, reverse=40, initializer=None),
        "invoker_args": 4,
    },
    31: {
        "unity": "2022.x",
        "header": HEADER_31,
        # name ns byval declaring parent element genericContainer | flags | 8 starts | 8 counts | bitfield token
        "typedef": ("<7iI8i8HII", dict(name=0, ns=1, declaring=3, element=5, fieldStart=8, methodStart=9,
                                     method_count=16, field_count=18, bitfield=24)),
        # name declaringType returnType returnParameterToken parameterStart genericContainer token | flags iflags slot paramCount
        "method": ("<7i4H", dict(name=0, ret=2, paramStart=4, token=6, flags=7, iflags=8, paramCount=10)),
        "byref_bit": 29,
        "code": dict(reverse=(0, 8), generic=(16, 24), adjustors=(16, 32), invokers=(40, 48), attributes=None,
                     unresolved=(56, [64, 72, 80]), interop=(88, 96), modules=(120, 128)),
        "module": dict(count=8, pointers=16, adjustor_count=24, adjustors=32, reverse_count=48, reverse=56,
                       initializer=104),
        "invoker_args": 5,
    },
}



# Layout from the stock Unity 2018.4.12f1 headers.
HEADER_2018 = HEADER_24.copy()
HEADER_2018.insert(HEADER_2018.index("images"), "rgctxEntries")
LAYOUT_2018 = {
    "unity": "2018.4.12f1",
    "header": HEADER_2018,
    "typedef": ("<10iI8i8HII", dict(name=0, ns=1, declaring=4, element=6,
                    fieldStart=11, methodStart=12, method_count=19,
                    field_count=21, bitfield=27)),
    "method": ("<10iI4H", dict(name=0, ret=2, paramStart=3, methodIndex=5,
                    invokerIndex=6, reverseIndex=7, token=10, flags=11,
                    iflags=12, paramCount=14)),
    "byref_bit": 30,
    "code": dict(methods=(0,8), reverse=(16,24), generic=(32,40),
                 invokers=(48,56), attributes=(64,72),
                 unresolved=(80,[88]), interop=(96,104)),
    "module": {},
    "invoker_args": 4,
}

_DERIVED = {}


def source_layout(unity):
    """Pipeline layout derived from unity/<unity>/editor_data/il2cpp (il2cpp_layouts.pipeline_layout),
    or None when that editor's sources are not installed."""
    import os
    if not unity:
        return None
    root = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "unity", unity,
                        "editor_data", "il2cpp")
    if not os.path.isdir(os.path.join(root, "libil2cpp")):
        return None
    if unity not in _DERIVED:
        import il2cpp_layouts
        _DERIVED[unity] = il2cpp_layouts.pipeline_layout(root, unity)
    return _DERIVED[unity]


def layout(version):
    """Layout for metadata `version` of the game whose Unity version dur.py exports in
    UNITYRECOMP_LAYOUT_UNITY (jogos/GAME/unity.txt). With that editor's il2cpp sources
    installed, the layout is derived from them (registration offsets change inside one
    metadata version: 2019.4.9f1 and 2019.4.30f1 are both v24). Without sources, the
    hand-written layouts below are used and that is reported."""
    import os, sys
    unity = os.environ.get('UNITYRECOMP_LAYOUT_UNITY')
    d = None if os.environ.get('UNITYRECOMP_LAYOUT_SOURCE') == 'manual' else source_layout(unity)
    if d is not None:
        if d["version"] != version:
            raise SystemExit("a metadata é v%s, mas as fontes da Unity %s aceitam v%s: versão do jogo errada "
                             "(jogos/JOGO/unity.txt) ou metadata alterada" % (version, unity, d["version"]))
        if d["problems"]:
            raise SystemExit("layout das fontes da Unity %s incompleto: %s" % (unity, "; ".join(d["problems"])))
        return d
    selected = hand_layout(version, unity)
    why = ("UNITYRECOMP_LAYOUT_SOURCE=manual" if os.environ.get('UNITYRECOMP_LAYOUT_SOURCE') == 'manual'
           else "sem fontes il2cpp instaladas")
    print("[layout] Unity %s, %s: usando o layout manual v%s (%s), não conferido contra as fontes"
          % (unity, why, version, selected["unity"]), file=sys.stderr)
    return selected


def hand_layout(version, unity):
    """The hand-written layouts (fallback without sources; tests compare them with the sources)."""
    if version == 24 and unity == '2018.4.12f1':
        return LAYOUT_2018
    if version not in LAYOUTS:
        raise SystemExit("metadata v%s sem layout: instale as fontes da versão do jogo "
                         "(dur.bat unity install %s)" % (version, unity or "VERSAO"))
    if version == 31 and unity == '2021.3.56f2':
        import copy
        selected = copy.deepcopy(LAYOUTS[31])
        selected['unity'] = '2021.3.56f2'
        selected['code'].update(unresolved=(56, [64]), interop=(72, 80), modules=(104, 112))
        # 2021 sources still call these tables unresolvedVirtualCall* (renamed in 2022; same slots)
        selected['header'] = [h.replace('IndirectCall', 'VirtualCall') for h in selected['header']]
        return selected
    return LAYOUTS[version]


def metadata_version(path):
    import struct
    with open(path, "rb") as f:
        sanity, ver = struct.unpack("<Ii", f.read(8))
    return ver if sanity == 0xFAB11BAF else None


def gc_defines(game_dir):
    """Compile-time GC settings of the game's build, from its boot.config:
    Unity builds libil2cpp with write barriers and the incremental collector
    when the project uses incremental GC (gc-max-time-slice=N). The generated
    code then calls the barrier, so the native runtime has to match."""
    import os, re
    p = os.path.join(game_dir, "apk", "assets", "bin", "Data", "boot.config")
    if not os.path.exists(p):
        return []
    m = re.search(r"^gc-max-time-slice=(\d+)", open(p, encoding="utf-8", errors="replace").read(), re.M)
    if not m or int(m.group(1)) <= 0:
        return []
    return ["/DIL2CPP_ENABLE_WRITE_BARRIERS=1", "/DIL2CPP_INCREMENTAL_TIME_SLICE=%d" % int(m.group(1))]


def mscorlib_major(game_dir):
    """Major version of the game's mscorlib (2 = the legacy .NET 3.5 scripting
    runtime of Unity <= 2018, 4 = .NET 4.x), read from its global-metadata.dat
    with the layout of the game's own Unity sources; None when it cannot be read."""
    import os, struct
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    meta = os.path.join(game_dir, "apk", "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    try:
        unity = open(os.path.join(game_dir, "unity.txt")).read().strip()
    except OSError:
        return None
    src = os.path.join(root, "unity", unity, "editor_data", "il2cpp")
    if not (os.path.exists(meta) and os.path.isdir(os.path.join(src, "libil2cpp"))):
        return None
    import il2cpp_layouts
    lay = il2cpp_layouts.from_sources(src)
    if lay.get("serialized"):
        return 4  # metadata v107+ (Unity 6): .NET 4.x only
    d = open(meta, "rb").read()
    es, names = lay["header_entry_size"], lay["header"]
    tab = {n: struct.unpack_from("<ii", d, 8 + es * i) for i, n in enumerate(names)}
    img = lay["structs"].get("Il2CppImageDefinition", {}).get("size")
    if not img or "assemblies" not in tab or "images" not in tab or "string" not in tab:
        return None
    n_images = tab["images"][1] // img
    if n_images <= 0 or tab["assemblies"][1] % n_images:
        return None
    row = tab["assemblies"][1] // n_images  # one assembly per image
    # Il2CppAssemblyDefinition: the fields before aname, then aname (nameIndex first,
    # major at its 8th int); all of them 4-byte (il2cpp-metadata.h)
    fields = [n for _, n in lay["structs"]["Il2CppAssemblyDefinition"]["fields"]]
    aname = 4 * fields.index("aname")
    an = [n for _, n in lay["structs"]["Il2CppAssemblyNameDefinition"]["fields"]]
    major_at = aname + 4 * an.index("major")
    for i in range(n_images):
        base = tab["assemblies"][0] + row * i
        name_index = struct.unpack_from("<i", d, base + aname)[0]
        s = tab["string"][0] + name_index
        if d[s:d.index(b"\0", s)] == b"mscorlib":
            return struct.unpack_from("<i", d, base + major_at)[0]
    return None


def net_defines(game_dir, gcc=False):
    """NET_4_0 for a game on the .NET 4.x scripting runtime; nothing for the legacy
    .NET 3.5 runtime (mscorlib 2.0), whose libil2cpp leaves the 4.x paths out."""
    major = mscorlib_major(game_dir)
    if major is not None and major < 4:
        return []
    return ["-DNET_4_0=1" if gcc else "/DNET_4_0=1"]
