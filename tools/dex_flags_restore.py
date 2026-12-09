"""Restores member access flags that dex2jar drops (UnityRecomp).

dex2jar 2.4 writes fields without ACC_SYNTHETIC (and can lose ACC_SYNTHETIC,
ACC_BRIDGE and ACC_VARARGS on methods). On Android the flags are intact in the
dex, and libraries rely on them: Gson skips synthetic fields, so an inner
class's `this$0` (final synthetic, 0x1010 in the dex) is never serialized. In
the converted jar `this$0` was a plain final field, Gson walked into the outer
object and failed on java.lang.ref.Reference (Free Fire login SDK,
Login$LoginRsp).

For every class of the jar found in the dex files, each field and method whose
name and descriptor match gets the missing flags OR-ed in; nothing is removed
and no byte moves (access_flags is a fixed u2). Usage:

    python tools/dex_flags_restore.py JAR DEX [DEX...]

Prints how many members were corrected. Idempotent.
"""
import io
import struct
import sys
import zipfile

FIELD_KEEP = 0x1000                      # ACC_SYNTHETIC
METHOD_KEEP = 0x1000 | 0x0040 | 0x0080   # ACC_SYNTHETIC | ACC_BRIDGE | ACC_VARARGS


def _uleb(d, o):
    r = s = 0
    while True:
        b = d[o]
        o += 1
        r |= (b & 0x7F) << s
        s += 7
        if b < 0x80:
            return r, o


def dex_members(dex):
    """{class internal name: ({(name, desc): flags} fields, {(name, desc): flags} methods)}"""
    d = dex
    sid_sz, sid_off, tid_sz, tid_off, pid_sz, pid_off, fid_sz, fid_off, mid_sz, mid_off, cd_sz, cd_off = \
        struct.unpack_from("<12I", d, 0x38)
    strings = {}

    def string(i):
        s = strings.get(i)
        if s is None:
            o = struct.unpack_from("<I", d, sid_off + 4 * i)[0]
            _, o = _uleb(d, o)
            s = d[o:d.index(b"\0", o)].decode("utf-8", "surrogatepass")
            strings[i] = s
        return s

    def tname(i):
        return string(struct.unpack_from("<I", d, tid_off + 4 * i)[0])

    def proto_desc(i):
        shorty, ret, params = struct.unpack_from("<III", d, pid_off + 12 * i)
        args = ""
        if params:
            n = struct.unpack_from("<I", d, params)[0]
            args = "".join(tname(struct.unpack_from("<H", d, params + 4 + 2 * k)[0]) for k in range(n))
        return "(" + args + ")" + tname(ret)

    out = {}
    for c in range(cd_sz):
        ci, _, _, _, _, _, cdata, _ = struct.unpack_from("<8I", d, cd_off + 32 * c)
        if not cdata:
            continue
        cls = tname(ci)
        if not (cls.startswith("L") and cls.endswith(";")):
            continue
        fields, methods = {}, {}
        o = cdata
        sf, o = _uleb(d, o)
        inf, o = _uleb(d, o)
        dm, o = _uleb(d, o)
        vm, o = _uleb(d, o)
        idx = 0
        for k in range(sf + inf):
            if k == sf:
                idx = 0
            diff, o = _uleb(d, o)
            acc, o = _uleb(d, o)
            idx += diff
            _, ty, nm = struct.unpack_from("<HHI", d, fid_off + 8 * idx)
            fields[(string(nm), tname(ty))] = acc
        idx = 0
        for k in range(dm + vm):
            if k == dm:
                idx = 0
            diff, o = _uleb(d, o)
            acc, o = _uleb(d, o)
            _, o = _uleb(d, o)  # code_off
            idx += diff
            _, proto, nm = struct.unpack_from("<HHI", d, mid_off + 8 * idx)
            methods[(string(nm), proto_desc(proto))] = acc
        out[cls[1:-1]] = (fields, methods)
    return out


def patch_class(data, members):
    """Returns (new bytes, members corrected)."""
    b = bytearray(data)
    if b[:4] != b"\xca\xfe\xba\xbe":
        return data, 0
    count = struct.unpack_from(">H", b, 8)[0]
    utf8 = {}
    o = 10
    i = 1
    while i < count:
        tag = b[o]
        if tag == 1:
            n = struct.unpack_from(">H", b, o + 1)[0]
            utf8[i] = bytes(b[o + 3:o + 3 + n]).decode("utf-8", "replace")
            o += 3 + n
        elif tag in (3, 4, 9, 10, 11, 12, 17, 18):
            o += 5
        elif tag in (5, 6):
            o += 9
            i += 1
        elif tag in (7, 8, 16, 19, 20):
            o += 3
        elif tag == 15:
            o += 4
        else:
            return data, 0  # unknown constant: leave the class alone
        i += 1
    o += 6  # access, this, super
    o += 2 + 2 * struct.unpack_from(">H", b, o)[0]
    fields, methods = members
    fixed = 0
    for table, keep in ((fields, FIELD_KEEP), (methods, METHOD_KEEP)):
        n = struct.unpack_from(">H", b, o)[0]
        o += 2
        for _ in range(n):
            acc, ni, di, ac = struct.unpack_from(">HHHH", b, o)
            want = table.get((utf8.get(ni), utf8.get(di)))
            if want is not None:
                missing = want & keep & ~acc
                if missing:
                    struct.pack_into(">H", b, o, acc | missing)
                    fixed += 1
            o += 8
            for _ in range(ac):
                o += 6 + struct.unpack_from(">I", b, o + 2)[0]
    return bytes(b), fixed


def restore(jar, dexes):
    members = {}
    for dex in dexes:
        with open(dex, "rb") as f:
            members.update(dex_members(f.read()))
    out = io.BytesIO()
    total = 0
    with zipfile.ZipFile(jar) as zin, zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            data = zin.read(info)
            if info.filename.endswith(".class"):
                m = members.get(info.filename[:-6])
                if m:
                    data, n = patch_class(data, m)
                    total += n
            zout.writestr(info, data)
    if total:
        with open(jar, "wb") as f:
            f.write(out.getvalue())
    return total


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    n = restore(sys.argv[1], sys.argv[2:])
    print("dex_flags_restore: %d membros com flags restauradas em %s" % (n, sys.argv[1]))
