"""ASTC textures for GPUs without ASTC (dur.bat dados).

    python tools/texture_astc_compat.py DATA_DIR [--dry-run]

Android builds compress textures with ASTC (TextureFormat 48..59). Desktop GPUs do not
decode ASTC (the NVIDIA OpenGL ES 3.2 context of the Windows player lists no
GL_KHR_texture_compression_astc_*), so the player draws those textures black: in Free
Fire every UI image, logo and button.

Each ASTC Texture2D is transcoded to DXT (S3TC), the compressed formats the Windows player
samples natively (the context lists GL_EXT_texture_compression_s3tc):
  * ASTC_RGB_*  -> DXT1 (10, 4 bits per pixel)
  * ASTC_RGBA_* -> DXT5 (12, 8 bits per pixel)
ETC2 is not an option although it is GLES 3.0 core: the Windows player refuses it ("RGB
Compressed ETC2 UNorm format is not supported, decompressing texture") and decompresses
every ETC2 texture on the CPU, which left the screen black at 1.5 fps (test 20261208_214214).
Every mip level is decoded (texture2ddecoder) and encoded again (etcpak) in the same row
order. A texture is rewritten only when:
  * its image data is inline and has exactly the size of its ASTC mip chain;
  * the object re-serializes byte for byte unchanged before the edit (the type tree
    describes it exactly);
  * the DXT result, decoded back, matches the ASTC decode of the top mip within the
    error of the encoding (mean absolute error per channel below MAX_ERROR).
The converted object is written at the end of its file and its object-table entry and the
file size in the header are updated (as animation_clip_compat.py does). Textures that do
not qualify are left as they are and counted.
Runs without -I (UnityPy, texture2ddecoder and etcpak live in the user site).
"""
import os
import struct
import sys

import etcpak
import texture2ddecoder
import UnityPy

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import unity_data  # noqa: E402

ASTC_BLOCK = {48: 4, 49: 5, 50: 6, 51: 8, 52: 10, 53: 12, 54: 4, 55: 5, 56: 6, 57: 8, 58: 10, 59: 12}
DXT1, DXT5 = 10, 12
MAX_ERROR = 12.0  # mean absolute error per channel, 0..255


def bgra_to_rgba(b):
    a = bytearray(b)
    a[0::4], a[2::4] = b[2::4], b[0::4]
    return bytes(a)


def pad4(rgba, w, h):
    """The image padded to multiples of 4 by repeating its last row and column."""
    pw, ph = -(-w // 4) * 4, -(-h // 4) * 4
    if (pw, ph) == (w, h):
        return rgba, w, h
    rows = []
    for y in range(ph):
        row = rgba[min(y, h - 1) * w * 4:(min(y, h - 1) + 1) * w * 4]
        rows.append(row + row[-4:] * (pw - w))
    return b"".join(rows), pw, ph


def crop(rgba, pw, w, h):
    return b"".join(rgba[y * pw * 4:y * pw * 4 + w * 4] for y in range(h))


def mean_error(a, b, alpha):
    """Mean absolute channel error over a regular sample of the pixels (every 7th)."""
    n = 0
    s = 0
    for i in range(0, len(a), 4 * 7):
        for k in (0, 1, 2, 3) if alpha else (0, 1, 2):
            s += abs(a[i + k] - b[i + k])
            n += 1
    return s / max(1, n)


def transcode(t):
    """(new image bytes, new format) for an ASTC texture tree, or (None, reason)."""
    fmt = t["m_TextureFormat"]
    block = ASTC_BLOCK[fmt]
    alpha = fmt >= 54
    w, h, mips = t["m_Width"], t["m_Height"], max(1, t["m_MipCount"])
    data = t.get("image data") or b""
    if (t.get("m_StreamData") or {}).get("size"):
        return None, "streamed"
    if t.get("m_ImageCount", 1) != 1:
        return None, "image count"
    out = bytearray()
    p = 0
    for m in range(mips):
        mw, mh = max(1, w >> m), max(1, h >> m)
        size = -(-mw // block) * -(-mh // block) * 16
        if p + size > len(data):
            return None, "size"
        rgba = bgra_to_rgba(texture2ddecoder.decode_astc(data[p:p + size], mw, mh, block, block))
        p += size
        padded, pw, ph = pad4(rgba, mw, mh)
        # etcpak's ETC encoders swap R and B inside the buffer they are given: always pass a copy
        enc = (etcpak.compress_bc3 if alpha else etcpak.compress_bc1)(bytes(bytearray(padded)), pw, ph)
        if m == 0:
            back = (texture2ddecoder.decode_bc3 if alpha else texture2ddecoder.decode_bc1)(enc, pw, ph)
            if mean_error(crop(bgra_to_rgba(back), pw, mw, mh), rgba, alpha) > MAX_ERROR:
                return None, "error"
        out += enc
    if p != len(data):
        return None, "size"
    return bytes(out), DXT5 if alpha else DXT1


def convert(path, dry_run=False, reasons=None):
    env = UnityPy.load(path)
    textures = [o for o in env.objects if o.type.name == "Texture2D"]
    if not textures:
        return 0, 0
    data = None
    converted = skipped = 0
    for obj in textures:
        t = obj.read_typetree()
        if t["m_TextureFormat"] not in ASTC_BLOCK:
            continue
        raw = obj.get_raw_data()
        if obj.save_typetree(t) != raw:  # save_typetree returns the serialized bytes
            skipped += 1
            reasons["round-trip"] = reasons.get("round-trip", 0) + 1
            continue
        new, fmt = transcode(t)
        if new is None:
            skipped += 1
            reasons[fmt] = reasons.get(fmt, 0) + 1
            continue
        t["m_TextureFormat"] = fmt
        t["image data"] = new
        t["m_CompleteImageSize"] = len(new)
        out = obj.save_typetree(t)
        converted += 1
        if dry_run:
            continue
        if data is None:
            data = bytearray(open(path, "rb").read())
            table = unity_data.object_table(bytes(data))
            entries = {pid: pos for pid, off, size, _, pos in table[1]}
            data_off = struct.unpack_from(">I", data, 12)[0]
        start = (len(data) + 15) & ~15
        data += bytes(start - len(data)) + out
        struct.pack_into("<II", data, entries[obj.path_id] - 4, start - data_off, len(out))  # byteStart, byteSize
    if data is not None:
        struct.pack_into(">I", data, 4, len(data))  # file size (format 17..21 header)
        with open(path, "wb") as f:
            f.write(data)
    return converted, skipped


def main():
    root = sys.argv[1]
    dry = "--dry-run" in sys.argv
    conv = skip = files = 0
    reasons = {}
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
        if not t or 28 not in t[0]:  # class 28: Texture2D
            continue
        c, s = convert(path, dry, reasons)
        conv += c
        skip += s
        files += c > 0
    print("Texture2D ASTC: %d convertidas para DXT1/DXT5 em %d arquivos, %d deixadas como estão %s%s"
          % (conv, files, skip, reasons or "", " [simulação]" if dry else ""))


if __name__ == "__main__":
    main()
