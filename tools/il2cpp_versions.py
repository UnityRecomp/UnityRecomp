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

def layout(version):
    import os
    if version == 24 and os.environ.get('UNITYRECOMP_LAYOUT_UNITY') == '2018.4.12f1':
        return LAYOUT_2018
    if version not in LAYOUTS:
        raise SystemExit("metadata v%s não suportada (conhecidas: %s)" % (version, sorted(LAYOUTS)))
    # UnityRecomp: version-specific registration layout
    if version == 31 and os.environ.get('UNITYRECOMP_LAYOUT_UNITY') == '2021.3.56f2':
        import copy
        selected = copy.deepcopy(LAYOUTS[31])
        selected['unity'] = '2021.3.56f2'
        selected['code'].update(unresolved=(56, [64]), interop=(72, 80), modules=(104, 112))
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
