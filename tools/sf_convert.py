"""SerializedFile container conversion, format 22 (kLargeFilesSupport) -> 17 (Unity 2018.4).

    python -I tools/sf_convert.py SRC OUT [--to 17]      file or directory (directory: same tree)
    python -I tools/sf_convert.py --selftest             synthetic files of our own, then exit

Free Fire's engine fork writes format 22 although it reports 2018.4.12f1; the official 2018.4
player reads up to 17. Formats 18..22 only add container features:
  19  +u64 ref-type hash per type-tree node     20  ref types (SerializeReference)
  21  type dependency lists                      22  48-byte header, 64-bit offsets
A file is converted only when nothing is lost:
  * no ref types (SerializeReference data cannot be represented in 17);
  * no node has a ref-type hash or type flags beyond bit 0 (m_IsArray in 17);
  * every type's dependency list is empty;
  * the file and all object offsets fit 32 bits.
The data region is copied byte for byte and every object keeps its relative offset, so object
contents are untouched. Each output is re-read and compared field by field with the input
(types, objects, scripts, externals) before it is written. Files that are not serialized files
(audio banks, json...) are copied unchanged when converting a directory; split files
(name.splitN) are joined first, as the Windows player wants them whole.
Object CONTENTS still follow the fork's class layouts: see serialized_analyzer.py --layout.
"""
import argparse
import os
import re
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sf_format import SF, SFError, SObject, SType, Node, read_sf, write_sf  # noqa: E402


class Unconvertible(Exception):
    pass


def check_lossless(sf, to):
    if sf.version <= to:
        return
    if sf.ref_types:
        raise Unconvertible("%d ref types (SerializeReference)" % len(sf.ref_types))
    for t in sf.types:
        if t.deps:
            raise Unconvertible("type %d has %d type dependencies" % (t.class_id, len(t.deps)))
        for n in t.nodes or []:
            if n.ref_hash:
                raise Unconvertible("type %d node with ref type hash" % t.class_id)
            if to < 19 and n.flags & ~1:
                raise Unconvertible("type %d node type flags 0x%x" % (t.class_id, n.flags))
    for o in sf.objects:
        if o.start > 0xFFFFFFFF:
            raise Unconvertible("object offset > 4 GiB")


def same_content(a, b):
    """Field-by-field comparison of what both formats can express."""
    if (a.unity_version, a.target, a.type_tree, a.little, a.user_info) != \
            (b.unity_version, b.target, b.type_tree, b.little, b.user_info):
        return "header fields"
    if len(a.types) != len(b.types):
        return "type count"
    for x, y in zip(a.types, b.types):
        if (x.class_id, x.stripped, x.script_index, x.script_id, x.old_hash, x.strings) != \
                (y.class_id, y.stripped, y.script_index, y.script_id, y.old_hash, y.strings):
            return "type %d" % x.class_id
        if (x.nodes is None) != (y.nodes is None) or [
                (n.version, n.level, n.flags, n.type_off, n.name_off, n.size, n.index, n.meta) for n in x.nodes or []] != [
                (n.version, n.level, n.flags, n.type_off, n.name_off, n.size, n.index, n.meta) for n in y.nodes or []]:
            return "type tree %d" % x.class_id
    if [(o.path_id, o.start, o.size, o.type_index, o.class_id) for o in a.objects] != \
            [(o.path_id, o.start, o.size, o.type_index, o.class_id) for o in b.objects]:
        return "objects"
    if a.scripts != b.scripts or a.externals != b.externals:
        return "scripts/externals"
    return None


def convert_bytes(d, to=17):
    """(new bytes, sf) or raises SFError / Unconvertible. Returns (d, sf) when already <= to."""
    sf = read_sf(d)
    if sf.version <= to:
        return d, sf
    check_lossless(sf, to)
    data = d[sf.data_offset:]
    out = write_sf(sf, to, data)
    back = read_sf(out)
    diff = same_content(sf, back)
    if diff or back.version != to or out[back.data_offset:] != data:
        raise SFError("verification after conversion failed: " + (diff or "data region"))
    return out, back


def convert_tree(src, out, to=17, log=print):
    import unity_data
    stats = {"convertidos": 0, "ja_compativeis": 0, "copiados": 0, "recusados": 0, "juntados": 0, "erros": []}
    os.makedirs(out, exist_ok=True)
    splits = {}
    for root, _, files in os.walk(src):
        for f in files:
            m = re.fullmatch(r"(.+)\.split(\d+)", f)
            if m:
                splits.setdefault(os.path.join(root, m.group(1)), []).append(os.path.join(root, f))
    joined = {}
    tmpdir = os.path.join(out, "_split_join_tmp")
    for target, parts in splits.items():
        os.makedirs(tmpdir, exist_ok=True)
        tmp = os.path.join(tmpdir, os.path.relpath(target, src).replace(os.sep, "__"))
        unity_data.join_splits(parts, tmp, replace_existing=True)
        joined[target] = tmp
        stats["juntados"] += 1
    items = []
    for root, _, files in os.walk(src):
        for f in files:
            if re.fullmatch(r".+\.split\d+", f):
                continue
            items.append((os.path.join(root, f), os.path.join(root, f)))
    items += [(t, j) for t, j in joined.items()]
    for logical, real in items:
        dst = os.path.join(out, os.path.relpath(logical, src))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        d = open(real, "rb").read()
        try:
            new, sf = convert_bytes(d, to)
        except SFError as e:
            if d[:16].count(0) >= 8 and struct.unpack_from(">I", d, 8)[0] in range(9, 31):
                stats["erros"].append((os.path.relpath(logical, src), str(e)))
            shutil.copyfile(real, dst)
            stats["copiados"] += 1
            continue
        except Unconvertible as e:
            stats["recusados"] += 1
            stats["erros"].append((os.path.relpath(logical, src), "recusado: %s" % e))
            shutil.copyfile(real, dst)
            continue
        with open(dst, "wb") as w:
            w.write(new)
        stats["convertidos" if new is not d else "ja_compativeis"] += 1
    shutil.rmtree(tmpdir, ignore_errors=True)
    return stats


# ---- self test: synthetic files of our own -------------------------------------------------

def _synthetic(version, *, tree=True, refs=False, deps=False, big=False, nobj=5, big_endian=False):
    strings = b"Base\0m_Name\0string\0m_Value\0int\0"
    nodes = [Node(1, 0, 0, 0, 0, -1, 0, 0), Node(1, 1, 0, 0x80000000 | 0, 5, -1, 1, 0x8000),
             Node(1, 1, 0, 0x80000000 | 0, 12, 4, 2, 0)] if tree else None
    types = [SType(class_id=49, script_index=-1, old_hash=bytes(range(16)), nodes=nodes, strings=strings if tree else b"",
                   deps=[1, 2] if deps else []),
             SType(class_id=114, script_index=0, script_id=bytes(range(16, 32)), old_hash=bytes(range(32, 48)),
                   nodes=nodes, strings=strings if tree else b"")]
    data = bytearray()
    objs = []
    for i in range(nobj):
        payload = struct.pack("<i", 5) + b"obj%02d" % i + bytes(3) + struct.pack("<i", i * 7)
        while len(data) % 8:
            data += b"\0"
        objs.append(SObject(path_id=(1 << 40) + i if big else i + 1, start=len(data), size=len(payload),
                            type_index=i % 2, class_id=types[i % 2].class_id))
        data += payload
    sf = SF(version=version, little=not big_endian, meta_size=0, file_size=0, data_offset=4096, header_size=0,
            unity_version="2018.4.12f1", target=13, type_tree=tree, types=types, objects=objs,
            scripts=[(0, 11), (1, -5)], externals=[("", bytes(range(16)), 0, "Library/unity default resources"),
                                                     ("", bytes(16), 3, "archive:/CAB-x/CAB-x")],
            ref_types=[SType(class_id=114, script_index=0, script_id=bytes(16), old_hash=bytes(16), nodes=nodes,
                             strings=strings, ref_names=("Cls", "Ns", "Asm"))] if refs else [],
            user_info="")
    return write_sf(sf, version, bytes(data)), bytes(data)


def selftest():
    fails = 0

    def check(name, cond):
        nonlocal fails
        print("  %-62s %s" % (name, "ok" if cond else "FALHOU"))
        fails += 0 if cond else 1

    for tree in (False, True):
        for be in (False, True):
            src, data = _synthetic(22, tree=tree, big_endian=be)
            s22 = read_sf(src)
            check("v22 sintético lê de volta (tree=%s, big-endian=%s)" % (tree, be),
                  s22.version == 22 and len(s22.objects) == 5 and s22.type_tree == tree)
            out, s17 = convert_bytes(src)
            check("  -> 17: formato, dados idênticos, offsets iguais",
                  s17.version == 17 and out[s17.data_offset:] == data and
                  [o.start for o in s17.objects] == [o.start for o in s22.objects])
            check("  -> 17: header de 20 bytes coerente", struct.unpack_from(">IIII", out, 0)[1:3] == (len(out), 17))
            again = write_sf(s17, 22, out[s17.data_offset:])
            check("  -> 17 -> 22 recupera os mesmos campos", read_sf(again).objects == s22.objects)
            for o in s17.objects:
                a = s17.data_offset + o.start
                if out[a + 4:a + 9] != b"obj%02d" % (o.path_id - 1):
                    check("  conteúdo do objeto %d" % o.path_id, False)
    src, _ = _synthetic(22, big=True)
    check("path ids de 64 bits preservados", [o.path_id for o in convert_bytes(src)[1].objects][-1] == (1 << 40) + 4)
    for kind, kw in (("ref types", {"refs": True}), ("type dependencies", {"deps": True})):
        src, _ = _synthetic(22, **kw)
        try:
            convert_bytes(src)
            check("recusa arquivo com %s" % kind, False)
        except Unconvertible:
            check("recusa arquivo com %s" % kind, True)
    src, _ = _synthetic(17)
    out, sf = convert_bytes(src)
    check("arquivo já em 17 fica intacto", out is src)
    # corrupted inputs must raise, never produce output
    src, _ = _synthetic(22)
    bad = bytearray(src)
    struct.pack_into(">Q", bad, 24, len(src) + 1)
    try:
        convert_bytes(bytes(bad))
        check("tamanho de arquivo errado é rejeitado", False)
    except SFError:
        check("tamanho de arquivo errado é rejeitado", True)
    # cross-check with an independent reader (UnityPy), if present
    try:
        import UnityPy  # noqa: F401
        from UnityPy.files.SerializedFile import SerializedFile
        from UnityPy.streams import EndianBinaryReader
        src, _ = _synthetic(22, tree=True)
        out, _ = convert_bytes(src)
        for ver, blob in ((22, src), (17, out)):
            f = SerializedFile(EndianBinaryReader(blob), name="t")
            check("UnityPy lê o sintético v%d (%d objetos)" % (ver, len(f.objects)),
                  len(f.objects) == 5 and f.header.version == ver)
    except ImportError:
        print("  (UnityPy ausente: verificação cruzada pulada)")
    print("selftest:", "OK" if not fails else "%d falhas" % fails)
    return fails


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src", nargs="?")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--to", type=int, default=17)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        sys.exit(1 if selftest() else 0)
    if os.path.isdir(a.src):
        s = convert_tree(a.src, a.out, a.to)
        print({k: (v if k != "erros" else len(v)) for k, v in s.items()})
        for e in s["erros"][:20]:
            print("  ", *e)
        sys.exit(1 if s["erros"] else 0)
    new, sf = convert_bytes(open(a.src, "rb").read(), a.to)
    with open(a.out, "wb") as w:
        w.write(new)
    print("formato %d, %d objetos -> %s" % (sf.version, len(sf.objects), a.out))


if __name__ == "__main__":
    main()
