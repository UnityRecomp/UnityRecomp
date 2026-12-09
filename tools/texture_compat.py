"""Converts the Android-only compressed textures of a game's data to formats the
Windows player samples correctly.

Found on Racing Fever (2022.3.11f1, Vulkan, NVIDIA desktop): ETC_RGB4 / ETC2
textures *with mipmaps* render as flat colours (every surface of the track
without texture), while the same formats without mipmaps (UI) are fine; the
texture data itself decodes correctly. Desktop GPUs have no ETC support and
the player's software path gets the mip chain wrong. Recompressing those
textures to BC1/BC3 (DXT1/DXT5: same 4 bpp / 8 bpp, native on desktop) fixes
the rendering (checked with captures of the race).

Only textures whose format is mobile-only and that have mipmaps are touched;
pixels come from the game's own data (decoded, then re-encoded with the same
mip count). The original files must be kept by the caller (dados keeps the APK).

usage: python texture_compat.py DATA_DIR [--dry-run]
needs UnityPy (pip install --user UnityPy); run without -I so the user site is visible
"""
import os
import sys

MOBILE_ONLY = {34: "ETC_RGB4", 45: "ETC2_RGB", 46: "ETC2_RGBA1", 47: "ETC2_RGBA8",
               64: "ETC_RGB4Crunched", 65: "ETC2_RGBA8Crunched"}
WITH_ALPHA = {46, 47, 65}


def convert(data_dir, dry_run=False):
    import UnityPy
    from UnityPy.enums import TextureFormat
    import gc, shutil, tempfile
    total = 0
    report = []
    tmpdir = tempfile.mkdtemp(prefix="texcompat_")
    for fn in sorted(os.listdir(data_dir)):
        path = os.path.join(data_dir, fn)
        if not os.path.isfile(path) or fn.endswith((".resS", ".resource", ".json", ".config", ".dll")):
            continue
        if not (fn.endswith(".assets") or fn.startswith("level") or fn == "globalgamemanagers"):
            continue
        # UnityPy keeps what it loads mapped (Windows: cannot be replaced), so it
        # reads a temporary copy of the file and its .resS
        src = os.path.join(tmpdir, fn)
        shutil.copyfile(path, src)
        for ext in (".resS", ".resource"):
            if os.path.exists(path + ext):
                shutil.copyfile(path + ext, src + ext)
        try:
            env = UnityPy.load(src)
        except Exception as e:  # not a serialized file we can read: leave it alone
            report.append("%s: não lido (%s)" % (fn, str(e)[:80]))
            continue
        n = 0
        for obj in env.objects:
            if obj.type.name != "Texture2D":
                continue
            t = obj.read()
            fmt = int(t.m_TextureFormat)
            if fmt not in MOBILE_ONLY or t.m_MipCount <= 1:
                continue
            n += 1
            if dry_run:
                continue
            img = t.image
            w, h = img.size
            # BC needs 4x4 blocks: ETC has the same block size, so sizes already fit
            target = TextureFormat.DXT5 if fmt in WITH_ALPHA else TextureFormat.DXT1
            if w % 4 or h % 4:
                target = TextureFormat.RGBA32
            t.set_image(img, target_format=target, mipmap_count=t.m_MipCount)
            t.save()
        if n and not dry_run:
            with open(path, "wb") as f:
                f.write(env.file.save())
        if n:
            report.append("%s: %d texturas %s" % (fn, n, "a converter" if dry_run else "convertidas para BC1/BC3"))
        total += n
    gc.collect()
    shutil.rmtree(tmpdir, ignore_errors=True)
    return total, report


def main():
    data_dir = sys.argv[1]
    total, report = convert(data_dir, "--dry-run" in sys.argv)
    for line in report:
        print("  " + line)
    print("texturas ETC com mipmaps: %d" % total)


if __name__ == "__main__":
    main()
