"""AnimationClip conversion for engine forks that omit an empty muscle clip (dur.bat dados).

    python tools/animation_clip_compat.py DATA_DIR [--dry-run]

Free Fire's engine (a Garena fork of Unity 2018.4.11f1) writes AnimationClip (class 74)
without the m_MuscleClip field (ClipMuscleConstant) when m_MuscleClipSize is 0: legacy
clips and empty generic clips. The official Windows player always reads that field, runs
past the object and rejects the whole file ("is corrupted! ... Position out of bounds").

A clip is converted only when all of these hold:
  * the official type tree of this version does NOT fill the object exactly;
  * the same tree without m_MuscleClip fills it exactly, byte for byte;
  * m_MuscleClipSize is 0.
The converted object gets m_MuscleClip serialized empty (every array of length 0, every
scalar 0: what the type tree gives for no data) and must then fill the official tree
exactly. It is written at the end of the file; its object-table entry and the file size
in the header are updated. Every other byte stays where it was.

The fork also has a 16-bit StreamedClip (read by its libunity.so at 0x16ba14): when bit 31
of curveCount is set, `data` holds 16-bit frames and three fields follow curveCount:
minTime (float), timeRange (float) and ranges (curveCount x CurveKey16BitRange
{float4 start; float4 range}). Its decoding, from the fork's own sampler (0x2569c4):
  * frame: uint16 time, uint16 key count; key: uint16 curve index, 4 x uint16 coefficients;
  * time: 0 -> -inf, 0xFFFF -> +inf, else minTime + (q - 1) * timeRange / 65533;
  * coefficient k of curve c: 0xFFFF -> +inf, else start[c][k] + range[c][k] * q / 65534.
Such a clip is rewritten as the official StreamedClip (frames of float time, uint32 count,
keys of int32 index and float[4] coefficients; plain curveCount, no extra fields) only
when the 16-bit data decodes to its exact end and the result fills the official type tree
byte for byte. Verified on the game's clips by curve continuity (each key's value equals
the previous segment evaluated at its time, within the 16-bit quantization).

Clips that fit none of these layouts are left untouched and counted, not hidden.
Runs without -I (UnityPy lives in the user site), like player_settings_compat.py.
"""
import math
import os
import struct
import sys

import UnityPy

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import unity_data  # noqa: E402

PRIM = {"SInt8": 1, "UInt8": 1, "char": 1, "bool": 1, "SInt16": 2, "UInt16": 2, "short": 2,
        "unsigned short": 2, "SInt32": 4, "UInt32": 4, "int": 4, "unsigned int": 4, "float": 4,
        "Type*": 4, "SInt64": 8, "UInt64": 8, "long long": 8, "unsigned long long": 8,
        "double": 8, "FileSize": 8}
ALIGN = 0x4000


class Out(Exception):
    pass


def align(p):
    return (p + 3) & ~3


def walk(n, p, d, end, skip=None, marks=None):
    """Position after node n read from d at p (little endian, no type tree in the file)."""
    ch = n.m_Children or []
    if marks is not None:
        marks.setdefault(n.m_Name, p)
    if skip is not None and n.m_Name == skip:
        return p
    if n.m_Type in PRIM and not ch:
        p += PRIM[n.m_Type]
    elif n.m_Type == "string":
        ln = struct.unpack_from("<i", d, p)[0]
        if ln < 0 or p + 4 + ln > end:
            raise Out()
        p = align(p + 4 + ln)
    elif ch and ch[0].m_Type == "Array":
        arr = ch[0]
        cnt = struct.unpack_from("<i", d, p)[0]
        p += 4
        if cnt < 0 or cnt > end:
            raise Out()
        el = arr.m_Children[1]
        if el.m_Type in PRIM and not el.m_Children:
            p += cnt * PRIM[el.m_Type]
        else:
            for _ in range(cnt):
                p = walk(el, p, d, end, skip, marks)
        if arr.m_MetaFlag & ALIGN:
            p = align(p)
    else:
        for c in ch:
            p = walk(c, p, d, end, skip, marks)
    if p > end:
        raise Out()
    if n.m_MetaFlag & ALIGN:
        p = align(p)
    return p


def fills(node, d, skip=None, marks=None):
    try:
        return walk(node, 0, d, len(d), skip, marks) == len(d)
    except (Out, struct.error):
        return False


def empty_size(n, p=0):
    """Size of node n serialized with no data (arrays empty, strings empty, scalars 0)."""
    ch = n.m_Children or []
    if n.m_Type in PRIM and not ch:
        p += PRIM[n.m_Type]
    elif n.m_Type == "string":
        p = align(p + 4)
    elif ch and ch[0].m_Type == "Array":
        p += 4
        if ch[0].m_MetaFlag & ALIGN:
            p = align(p)
    else:
        for c in ch:
            p = empty_size(c, p)
    if n.m_MetaFlag & ALIGN:
        p = align(p)
    return p


def child(n, name):
    return next((c for c in n.m_Children or [] if c.m_Name == name), None)


def streamed16(raw, p):
    """The object with the fork's 16-bit StreamedClip at p rewritten as the official one,
    or None when the bytes at p are not that encoding."""
    try:
        n = struct.unpack_from("<i", raw, p)[0]
        if n < 0 or p + 4 + 4 * n + 16 > len(raw):
            return None
        q = p + 4 + 4 * n
        cc = struct.unpack_from("<I", raw, q)[0]
        if not cc & 0x80000000:
            return None
        cc &= 0x7FFFFFFF
        min_time, time_range = struct.unpack_from("<ff", raw, q + 4)
        count = struct.unpack_from("<i", raw, q + 12)[0]
        if count != cc or q + 16 + 40 * count > len(raw):
            return None
        ranges = []
        for k in range(count):
            e = struct.unpack_from("<i4fi4f", raw, q + 16 + 40 * k)
            if e[0] != 4 or e[5] != 4:  # float4 is serialized as a 4-element array
                return None
            ranges.append((e[1:5], e[6:10]))
        end = q + 16 + 40 * count
    except struct.error:
        return None
    halves = struct.unpack_from("<%dH" % (2 * n), raw, p + 4)
    step = time_range / 65533.0

    def time(v):
        return -math.inf if v == 0 else math.inf if v == 0xFFFF else min_time + (v - 1) * step

    out = bytearray()
    i = 0
    while i + 2 <= len(halves):
        t, keys = halves[i], halves[i + 1]
        if i + 2 + 5 * keys > len(halves):
            return None
        i += 2
        out += struct.pack("<fI", time(t), keys)
        for _ in range(keys):
            c = halves[i]
            if c >= cc:
                return None
            start, rng = ranges[c]
            co = [math.inf if halves[i + 1 + k] == 0xFFFF else start[k] + rng[k] * halves[i + 1 + k] / 65534.0
                  for k in range(4)]
            out += struct.pack("<i4f", c, *co)
            i += 5
    # data is a uint32 array: an odd number of halfwords leaves one of padding
    if len(halves) - i not in (0, 1) or (len(halves) - i == 1 and halves[i] != 0):
        return None
    stream = struct.pack("<i", len(out) // 4) + bytes(out) + struct.pack("<I", cc)
    return raw[:p] + stream + raw[end:]


def dense16(raw, p):
    """The object with the fork's 16-bit DenseClip at p rewritten as the official one, or
    None when the bytes at p are not that encoding.

    Fork layout (its libunity.so at 0x16c220): m_FrameCount, m_CurveCount with bit 31 set,
    m_SampleRate, m_BeginTime, m_SampleArray (empty), then m_16BitSampleArray (frames x
    curves uint16, frame-major, 4-byte aligned) and m_16BitSampleRanges (curves x {start,
    range}). Every curve's samples span 0..65535 (checked on the game's clips), so a
    sample is start + range * q / 65535."""
    try:
        frames, cc, rate, begin = struct.unpack_from("<iIff", raw, p)
        if not cc & 0x80000000 or frames < 0:
            return None
        cc &= 0x7FFFFFFF
        q = p + 16
        if struct.unpack_from("<i", raw, q)[0] != 0:  # the float array is empty in this mode
            return None
        q += 4
        n16 = struct.unpack_from("<i", raw, q)[0]
        if n16 != frames * cc:
            return None
        samples = struct.unpack_from("<%dH" % n16, raw, q + 4)
        q = align(q + 4 + 2 * n16)
        nr = struct.unpack_from("<i", raw, q)[0]
        if nr != 2 * cc:
            return None
        ranges = struct.unpack_from("<%df" % nr, raw, q + 4)
        end = q + 4 + 4 * nr
    except struct.error:
        return None
    values = [ranges[2 * (i % cc)] + ranges[2 * (i % cc) + 1] * s / 65535.0 for i, s in enumerate(samples)]
    dense = struct.pack("<iIff", frames, cc, rate, begin) + struct.pack("<i%df" % len(values), len(values), *values)
    return raw[:p] + dense + raw[end:]


def fork_clip(node, raw):
    """The clip with the fork's 16-bit StreamedClip and/or DenseClip rewritten as the
    official ones, when the result fills the official type tree exactly; else None."""
    new, changed = raw, False
    for field, rewrite in (("m_StreamedClip", streamed16), ("m_DenseClip", dense16)):
        reached = {}
        fills(node, new, marks=reached)
        if field not in reached:
            return None
        out = rewrite(new, reached[field])
        if out is not None:
            new, changed = out, True
    return new if changed and fills(node, new) else None


def convert(path, dry_run=False):
    """(converted, stock, other, streamed16) clip counts of one file."""
    env = UnityPy.load(path)
    clips = [o for o in env.objects if o.type.name == "AnimationClip"]
    if not clips:
        return 0, 0, 0, 0
    data = bytearray(open(path, "rb").read())
    table = unity_data.object_table(bytes(data))
    if not table:
        return 0, 0, 0, 0
    entries = {pid: (off, size, pos) for pid, off, size, _, pos in table[1]}
    data_off = struct.unpack_from(">I", data, 12)[0]
    converted = stock = other = s16 = 0
    for obj in clips:
        node = obj._get_typetree_node()
        muscle = child(node, "m_MuscleClip")
        off, size, pos = entries[obj.path_id]
        raw = bytes(data[off:off + size])
        if muscle is None or fills(node, raw):
            stock += 1
            continue
        # the fork's 16-bit StreamedClip / DenseClip: the official tree reads correctly up to them
        new = fork_clip(node, raw)
        if new is not None:
            s16 += 1
        else:
            marks = {}
            if not fills(node, raw, skip="m_MuscleClip", marks=marks) or "m_MuscleClip" not in marks \
                    or struct.unpack_from("<I", raw, marks["m_MuscleClipSize"])[0] != 0:
                other += 1
                continue
            at = marks["m_MuscleClip"]  # aligned: the field before it is a 4-byte uint
            new = raw[:at] + bytes(empty_size(muscle, at) - at) + raw[at:]
            if not fills(node, new):
                other += 1
                continue
            converted += 1
        if dry_run:
            continue
        start = (len(data) + 15) & ~15
        data += bytes(start - len(data)) + new
        struct.pack_into("<II", data, pos - 4, start - data_off, len(new))  # byteStart, byteSize
    if (converted or s16) and not dry_run:
        struct.pack_into(">I", data, 4, len(data))  # file size (format 17..21 header)
        with open(path, "wb") as f:
            f.write(data)
    return converted, stock, other, s16


def main():
    root = sys.argv[1]
    dry = "--dry-run" in sys.argv
    totals = [0, 0, 0, 0]
    files = 0
    for name in sorted(os.listdir(root)):
        path = os.path.join(root, name)
        if not os.path.isfile(path) or os.path.getsize(path) < 64:
            continue
        with open(path, "rb") as f:
            head = f.read(65536)
        meta = struct.unpack_from(">I", head, 0)[0] if len(head) >= 4 else 0
        if meta > len(head) - 64 and meta < os.path.getsize(path):
            with open(path, "rb") as f:
                head = f.read(meta + 64)
        try:
            t = unity_data.object_table(head, os.path.getsize(path))
        except struct.error:
            t = None
        if not t or 74 not in t[0]:
            continue
        r = convert(path, dry)
        files += (r[0] + r[3]) > 0
        totals = [a + b for a, b in zip(totals, r)]
    print("AnimationClip: %d convertidos (m_MuscleClip vazio omitido pelo fork) e %d convertidos "
          "(StreamedClip/DenseClip de 16 bits do fork) em %d arquivos, %d já no layout oficial, "
          "%d em outro layout (deixados como estão)%s"
          % (totals[0], totals[3], files, totals[1], totals[2], " [simulação]" if dry else ""))


if __name__ == "__main__":
    main()
