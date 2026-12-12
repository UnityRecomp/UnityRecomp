"""Reference vectors for dur_diag.exe (dur.bat diag): random ETC1/ETC2/EAC and DXT1
images decoded by texture2ddecoder (an implementation independent of the project's,
the one UnityPy uses), written as RGBA.

  python diag_vectors.py OUT.bin [--blocks N]     (without -I: texture2ddecoder is a user package)

Format of OUT.bin: b"DURV", u32 count; per image: i32 unity_format, i32 width,
i32 height, u32 data_size, data, RGBA (width*height*4).
Random blocks cover every ETC2 mode (individual, differential, T, H, planar), since
the mode comes from bits the generator sets at random.
"""
import random
import struct
import sys

import texture2ddecoder as t2d

# Unity TextureFormat ids -> (decoder, bytes per 4x4 block)
FORMATS = {
    34: ("decode_etc1", 8),        # ETC_RGB4
    45: ("decode_etc2", 8),        # ETC2_RGB
    46: ("decode_etc2a1", 8),      # ETC2_RGBA1
    47: ("decode_etc2a8", 16),     # ETC2_RGBA8
    41: ("decode_eacr", 8),        # EAC_R
    42: ("decode_eacr_signed", 8), # EAC_R_SIGNED
    43: ("decode_eacrg", 16),      # EAC_RG
    44: ("decode_eacrg_signed", 16),
    10: ("decode_bc1", 8),         # DXT1 (decoded by the official player: trampoline test)
}


def etc1_block(rng):
    """A valid ETC1 block: in differential mode base + delta must stay in 0..31 for every
    channel (an overflow is not ETC1; ETC2 reads it as the T, H or planar mode, and GPUs
    decode ETC1 with their ETC2 decoder)."""
    while True:
        b = bytearray(rng.getrandbits(8) for _ in range(8))
        if not (b[3] & 2):
            return bytes(b)
        if all(0 <= (b[i] >> 3) + ((b[i] & 7) - 8 if b[i] & 4 else b[i] & 7) <= 31 for i in range(3)):
            return bytes(b)


def main():
    out = sys.argv[1]
    blocks = int(sys.argv[sys.argv.index("--blocks") + 1]) if "--blocks" in sys.argv else 4096
    side = 1
    while side * side < blocks:
        side *= 2
    w = h = side * 4
    rng = random.Random(0x5EED)
    parts = []
    for fmt, (fn, bb) in FORMATS.items():
        if fmt == 34:
            data = b"".join(etc1_block(rng) for _ in range(side * side))
        else:
            data = bytes(rng.getrandbits(8) for _ in range(side * side * bb))
        bgra = getattr(t2d, fn)(data, w, h)
        rgba = bytearray(len(bgra))
        rgba[0::4], rgba[1::4], rgba[2::4], rgba[3::4] = bgra[2::4], bgra[1::4], bgra[0::4], bgra[3::4]
        parts.append(struct.pack("<iiiI", fmt, w, h, len(data)) + data + bytes(rgba))
    with open(out, "wb") as f:
        f.write(b"DURV" + struct.pack("<I", len(parts)) + b"".join(parts))
    print("vetores: %d formatos, %dx%d texels cada -> %s" % (len(parts), w, h, out))


if __name__ == "__main__":
    main()
