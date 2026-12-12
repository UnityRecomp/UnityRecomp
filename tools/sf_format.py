"""Reader and writer for Unity SerializedFile metadata (formats 9..22), no dependencies.

    from sf_format import read_sf, write_sf

read_sf(bytes) -> SF   (header + full metadata: types with type trees, objects, scripts,
                        externals, ref types, type dependencies, user information)
write_sf(SF, version, data) -> bytes  re-serializes the metadata for another format version
                        and appends `data` (the original data region) unchanged.

Formats (Unity's SerializedFileFormatVersion):
  16 kRefactoredClassId, 17 kRefactorTypeData (2017.x..2018.4), 18 kRefactorShareableTypeTreeData,
  19 kTypeTreeNodeWithTypeFlags (node +u64 ref type hash), 20 kSupportsRefObject (ref types),
  21 kStoresTypeDependencies (per-type dependency list; ref types carry class/ns/asm names),
  22 kLargeFilesSupport (48-byte header, 64-bit sizes and object offsets).
Only what is needed to read and re-emit the file is interpreted; object data is never touched.
"""
import struct
from dataclasses import dataclass, field


class SFError(ValueError):
    pass


class R:
    def __init__(self, d, p, little):
        self.d, self.p, self.e = d, p, "<" if little else ">"

    def u(self, fmt):
        f = self.e + fmt
        n = struct.calcsize(f)
        if self.p + n > len(self.d):
            raise SFError("metadata truncated at %d" % self.p)
        v = struct.unpack_from(f, self.d, self.p)
        self.p += n
        return v if len(v) > 1 else v[0]

    def raw(self, n):
        if n < 0 or self.p + n > len(self.d):
            raise SFError("metadata truncated at %d" % self.p)
        v = bytes(self.d[self.p:self.p + n])
        self.p += n
        return v

    def cstr(self):
        e = self.d.find(b"\0", self.p)
        if e < 0:
            raise SFError("unterminated string at %d" % self.p)
        v = bytes(self.d[self.p:e]).decode("utf-8", "replace")
        self.p = e + 1
        return v

    def align(self, a=4):
        self.p = (self.p + a - 1) & ~(a - 1)


class W:
    def __init__(self, little):
        self.b, self.e = bytearray(), "<" if little else ">"

    def u(self, fmt, *v):
        self.b += struct.pack(self.e + fmt, *v)

    def raw(self, v):
        self.b += v

    def cstr(self, s):
        self.b += s.encode("utf-8") + b"\0"

    def align(self, base, a=4):
        while (base + len(self.b)) % a:
            self.b += b"\0"


@dataclass
class Node:
    version: int
    level: int
    flags: int
    type_off: int
    name_off: int
    size: int
    index: int
    meta: int
    ref_hash: int = 0


@dataclass
class SType:
    class_id: int
    stripped: bool = False
    script_index: int = -1
    script_id: bytes = b""
    old_hash: bytes = b""
    nodes: list = None          # None: no type tree
    strings: bytes = b""
    deps: list = field(default_factory=list)   # v21+, regular types
    ref_names: tuple = None     # v21+, ref types: (class, namespace, assembly)

    def node_name(self, n, which="name"):
        off = n.name_off if which == "name" else n.type_off
        if off & 0x80000000:
            return COMMON_STRINGS.get(off & 0x7FFFFFFF, "?common%d" % (off & 0x7FFFFFFF))
        e = self.strings.find(b"\0", off)
        return self.strings[off:e].decode("utf-8", "replace")


@dataclass
class SObject:
    path_id: int
    start: int          # relative to data_offset
    size: int
    type_index: int     # index in types (v>=16) or -1
    class_id: int
    script_index: int = -1
    stripped: int = 0
    destroyed: int = 0


@dataclass
class SF:
    version: int
    little: bool
    meta_size: int
    file_size: int
    data_offset: int
    header_size: int
    unity_version: str = ""
    target: int = 0
    type_tree: bool = False
    types: list = field(default_factory=list)
    big_ids: int = 0
    objects: list = field(default_factory=list)
    scripts: list = field(default_factory=list)       # (file_index, id)
    externals: list = field(default_factory=list)     # (temp, guid, type, path)
    ref_types: list = field(default_factory=list)
    user_info: str = ""
    meta_end: int = 0


def read_header(d, file_size=None):
    if len(d) < 20:
        raise SFError("too short")
    meta_size, fsize, version, doff = struct.unpack_from(">IIII", d, 0)
    if not 9 <= version <= 30:
        raise SFError("format %d outside 9..30" % version)
    endian = d[16]
    if endian not in (0, 1):
        raise SFError("bad endian byte")
    hs = 20
    if version >= 22:
        if len(d) < 48:
            raise SFError("too short for a v22 header")
        meta_size, fsize, doff = struct.unpack_from(">IQQ", d, 20)
        hs = 48
    real = len(d) if file_size is None else file_size
    if fsize != real or not hs + 5 <= hs + meta_size <= doff <= fsize:
        raise SFError("header sizes inconsistent (meta %d, file %d/%d, data %d)" % (meta_size, fsize, real, doff))
    return SF(version=version, little=endian == 0, meta_size=meta_size, file_size=fsize,
              data_offset=doff, header_size=hs)


def _read_type(r, v, ref, tt):
    t = SType(class_id=r.u("i"))
    if v >= 16:
        t.stripped = bool(r.u("B"))
    if v >= 17:
        t.script_index = r.u("h")
    if v >= 13:
        if (ref and t.script_index >= 0) or (v < 16 and t.class_id < 0) or (v >= 16 and t.class_id == 114):
            t.script_id = r.raw(16)
        t.old_hash = r.raw(16)
    if tt:
        if not (v >= 12 or v == 10):
            raise SFError("old (pre-blob) type trees are not supported")
        n, slen = r.u("i"), r.u("i")
        if n < 0 or slen < 0:
            raise SFError("bad type tree sizes")
        t.nodes = []
        for _ in range(n):
            a = r.u("HBBIIiii")
            t.nodes.append(Node(*a, ref_hash=r.u("Q") if v >= 19 else 0))
        t.strings = r.raw(slen)
        if v >= 21:
            if ref:
                t.ref_names = (r.cstr(), r.cstr(), r.cstr())
            else:
                c = r.u("i")
                if c < 0 or c > 1 << 20:
                    raise SFError("bad dependency count")
                t.deps = [r.u("i") for _ in range(c)]
    return t


def read_sf(d, file_size=None):
    """Parses header and metadata. d must hold at least the metadata."""
    sf = read_header(d, file_size)
    v = sf.version
    r = R(d, sf.header_size, sf.little)
    sf.unity_version = r.cstr()
    sf.target = r.u("i")
    if v >= 13:
        sf.type_tree = bool(r.u("B"))
    nt = r.u("i")
    if not 0 <= nt <= 100000:
        raise SFError("bad type count %d" % nt)
    sf.types = [_read_type(r, v, False, sf.type_tree) for _ in range(nt)]
    if 7 <= v < 14:
        sf.big_ids = r.u("i")
    no = r.u("i")
    if not 0 <= no <= 10000000:
        raise SFError("bad object count %d" % no)
    for _ in range(no):
        if sf.big_ids:
            pid = r.u("q")
        elif v < 14:
            pid = r.u("i")
        else:
            r.align()
            pid = r.u("q")
        start = r.u("q") if v >= 22 else r.u("I")
        size, ti = r.u("I"), r.u("i")
        if v < 16:
            cid, ti = r.u("H"), -1
        else:
            if not 0 <= ti < nt:
                raise SFError("object type index %d out of range" % ti)
            cid = sf.types[ti].class_id
        o = SObject(pid, start, size, ti, cid)
        if v < 11:
            o.destroyed = r.u("H")
        if 11 <= v < 17:
            o.script_index = r.u("h")
        if v in (15, 16):
            o.stripped = r.u("B")
        sf.objects.append(o)
    if v >= 11:
        ns = r.u("i")
        if not 0 <= ns <= 1000000:
            raise SFError("bad script count")
        for _ in range(ns):
            fi = r.u("i")
            if v < 14:
                sid = r.u("i")
            else:
                r.align()
                sid = r.u("q")
            sf.scripts.append((fi, sid))
    ne = r.u("i")
    if not 0 <= ne <= 1000000:
        raise SFError("bad external count")
    for _ in range(ne):
        temp = r.cstr() if v >= 6 else ""
        guid, et = (r.raw(16), r.u("i")) if v >= 5 else (b"", 0)
        sf.externals.append((temp, guid, et, r.cstr()))
    if v >= 20:
        nr = r.u("i")
        if not 0 <= nr <= 100000:
            raise SFError("bad ref type count")
        sf.ref_types = [_read_type(r, v, True, sf.type_tree) for _ in range(nr)]
    if v >= 5:
        sf.user_info = r.cstr()
    sf.meta_end = r.p
    if r.p > sf.header_size + sf.meta_size:
        raise SFError("metadata parse ran past meta_size (%d > %d)" % (r.p, sf.header_size + sf.meta_size))
    for o in sf.objects:
        if o.start + o.size > sf.file_size - sf.data_offset:
            raise SFError("object %d outside the data region" % o.path_id)
    return sf


def _write_type(w, t, v, ref, tt):
    w.u("i", t.class_id)
    if v >= 16:
        w.u("B", int(t.stripped))
    if v >= 17:
        w.u("h", t.script_index)
    if v >= 13:
        if (ref and t.script_index >= 0) or (v < 16 and t.class_id < 0) or (v >= 16 and t.class_id == 114):
            w.raw(t.script_id or bytes(16))
        w.raw(t.old_hash or bytes(16))
    if tt:
        w.u("i", len(t.nodes))
        w.u("i", len(t.strings))
        for n in t.nodes:
            w.u("HBBIIiii", n.version, n.level, n.flags, n.type_off, n.name_off, n.size, n.index, n.meta)
            if v >= 19:
                w.u("Q", n.ref_hash)
        w.raw(t.strings)
        if v >= 21:
            if ref:
                for s in (t.ref_names or ("", "", "")):
                    w.cstr(s)
            else:
                w.u("i", len(t.deps))
                for x in t.deps:
                    w.u("i", x)


def write_sf(sf, v, data, data_align=None):
    """Serialized file of format v (>= 14) with sf's metadata and `data` as the data region
    (object offsets are relative to it and stay unchanged)."""
    if v < 14:
        raise SFError("writing formats below 14 is not supported")
    hs = 48 if v >= 22 else 20
    w = W(sf.little)
    w.cstr(sf.unity_version)
    w.u("i", sf.target)
    w.u("B", int(sf.type_tree))
    w.u("i", len(sf.types))
    for t in sf.types:
        _write_type(w, t, v, False, sf.type_tree)
    w.u("i", len(sf.objects))
    for o in sf.objects:
        w.align(hs)
        w.u("q", o.path_id)
        if v >= 22:
            w.u("q", o.start)
        else:
            if o.start > 0xFFFFFFFF:
                raise SFError("object offset does not fit 32 bits")
            w.u("I", o.start)
        w.u("I", o.size)
        if v >= 16:
            w.u("i", o.type_index)
        else:
            raise SFError("unreachable")
        if v < 17:
            w.u("h", o.script_index)
            if v in (15, 16):
                w.u("B", o.stripped)
    w.u("i", len(sf.scripts))
    for fi, sid in sf.scripts:
        w.u("i", fi)
        w.align(hs)
        w.u("q", sid)
    w.u("i", len(sf.externals))
    for temp, guid, et, path in sf.externals:
        w.cstr(temp)
        w.raw(guid or bytes(16))
        w.u("i", et)
        w.cstr(path)
    if v >= 20:
        w.u("i", len(sf.ref_types))
        for t in sf.ref_types:
            _write_type(w, t, v, True, sf.type_tree)
    w.cstr(sf.user_info)
    meta = bytes(w.b)
    a = data_align or (4096 if sf.data_offset % 4096 == 0 else 16)
    doff = (hs + len(meta) + a - 1) // a * a
    total = doff + len(data)
    if v < 22 and total > 0xFFFFFFFF:
        raise SFError("file too large for format %d" % v)
    if v >= 22:
        head = struct.pack(">IIII", 0, 0, v, 0) + bytes([0 if sf.little else 1, 0, 0, 0])
        head += struct.pack(">IQQQ", len(meta), total, doff, 0)
    else:
        head = struct.pack(">IIII", len(meta), total, v, doff) + bytes([0 if sf.little else 1, 0, 0, 0])
    out = bytearray(head + meta)
    out += bytes(doff - len(out))
    out += data
    return bytes(out)


# Unity's built-in type tree string table (CommonString), offsets for 2018.4 (stable since 5.x).
_COMMON = ("AABB\0AnimationClip\0AnimationCurve\0AnimationState\0Array\0Base\0BitField\0bitset\0bool\0char\0"
           "ColorRGBA\0Component\0data\0deque\0double\0dynamic_array\0FastPropertyName\0first\0float\0Font\0"
           "GameObject\0Generic Mono\0GradientNEW\0GUID\0GUIStyle\0int\0list\0long long\0map\0Matrix4x4f\0"
           "MdFour\0MonoBehaviour\0MonoScript\0m_ByteSize\0m_Curve\0m_EditorClassIdentifier\0"
           "m_EditorHideFlags\0m_Enabled\0m_ExtensionPtr\0m_GameObject\0m_Index\0m_IsArray\0m_IsStatic\0"
           "m_MetaFlag\0m_Name\0m_ObjectHideFlags\0m_PrefabInternal\0m_PrefabParentObject\0m_Script\0"
           "m_StaticEditorFlags\0m_Type\0m_Version\0Object\0pair\0PPtr<Component>\0PPtr<GameObject>\0"
           "PPtr<Material>\0PPtr<MonoBehaviour>\0PPtr<MonoScript>\0PPtr<Object>\0PPtr<Prefab>\0PPtr<Sprite>\0"
           "PPtr<TextAsset>\0PPtr<Texture>\0PPtr<Texture2D>\0PPtr<Transform>\0Prefab\0Quaternionf\0Rectf\0"
           "RectInt\0RectOffset\0second\0set\0short\0size\0SInt16\0SInt32\0SInt64\0SInt8\0staticvector\0string\0"
           "TextAsset\0TextMesh\0Texture\0Texture2D\0Transform\0TypelessData\0UInt16\0UInt32\0UInt64\0UInt8\0"
           "unsigned int\0unsigned long long\0unsigned short\0vector\0Vector2f\0Vector3f\0Vector4f\0"
           "m_ScriptingClassIdentifier\0Gradient\0Type*\0int2_storage\0int3_storage\0BoundsInt\0m_CorrespondingSourceObject\0"
           "m_PrefabInstance\0m_PrefabAsset\0FileSize\0Hash128\0")
COMMON_STRINGS = {}
_p = 0
for _s in _COMMON.split("\0")[:-1]:
    COMMON_STRINGS[_p] = _s
    _p += len(_s) + 1


def object_data(d, sf, o):
    a = sf.data_offset + o.start
    return d[a:a + o.size]
