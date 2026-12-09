"""Puts the Android app's own launcher icon into the Windows player executable.

    python tools/exe_icon.py APK EXE [--ico OUT.ico]

The icon is the one the APK's manifest declares (<application android:icon>), resolved
through resources.arsc over every configuration; the largest PNG among them is used
(adaptive-icon XML entries are skipped: their layers are not a finished icon). The EXE's
first RT_GROUP_ICON (the one Explorer, the taskbar and the window use) is replaced by a
16..256 px icon made from it; the RT_ICON images of the old group are removed.
Runs without -I (Pillow lives in the user site).
"""
import ctypes
import io
import os
import struct
import sys
import zipfile
from ctypes import wintypes

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import android_manifest  # noqa: E402

SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
RT_ICON, RT_GROUP_ICON = 3, 14


def resource_files(arsc, rid):
    """Every string value (file path) resource id rid has, over all configurations."""
    strings, out = [], []
    _, hsize, _ = struct.unpack_from("<HHI", arsc, 0)
    p = hsize
    while p + 8 <= len(arsc):
        ctype, hsize, size = struct.unpack_from("<HHI", arsc, p)
        if size == 0:
            break
        if ctype == 0x0001 and not strings:
            strings = android_manifest._strings(arsc, p, hsize)
        elif ctype == 0x0200 and struct.unpack_from("<I", arsc, p + 8)[0] == rid >> 24:
            q, end = p + hsize, p + size
            while q + 8 <= end:
                t, th, ts = struct.unpack_from("<HHI", arsc, q)
                if ts == 0:
                    break
                if t == 0x0201 and arsc[q + 8] == (rid >> 16) & 0xFF and not arsc[q + 9] & 1:
                    count, start = struct.unpack_from("<II", arsc, q + 12)
                    e = rid & 0xFFFF
                    if e < count:
                        off = struct.unpack_from("<I", arsc, q + th + 4 * e)[0]
                        if off != 0xFFFFFFFF:
                            ent = q + start + off
                            esize, eflags = struct.unpack_from("<HH", arsc, ent)
                            if not eflags & 1:
                                _, _, dtype, d = struct.unpack_from("<HBBI", arsc, ent + esize)
                                if dtype == 0x03 and d < len(strings):
                                    out.append(strings[d])
                q += ts
        p += size
    return out


def app_icon_png(apk):
    with zipfile.ZipFile(apk) as z:
        info = android_manifest.app_info(z.read("AndroidManifest.xml"))
        icon = info["application"].get("icon")
        if not icon or icon[0] != "ref":
            raise SystemExit("o manifest não declara android:icon")
        best = None
        for path in resource_files(z.read("resources.arsc"), icon[1]):
            if not path.lower().endswith(".png") or path not in z.namelist():
                continue
            img = Image.open(io.BytesIO(z.read(path)))
            if best is None or img.size[0] * img.size[1] > best[1].size[0] * best[1].size[1]:
                best = (path, img)
        if best is None:
            raise SystemExit("o ícone do app não tem PNG (só adaptive-icon XML)")
        return best[0], best[1].convert("RGBA")


def icon_images(img):
    """[(size, PNG bytes)] square, the source centred on a transparent canvas if needed."""
    side = max(img.size)
    square = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    square.paste(img, ((side - img.size[0]) // 2, (side - img.size[1]) // 2))
    out = []
    for s in SIZES:
        b = io.BytesIO()
        square.resize((s, s), Image.LANCZOS).save(b, format="PNG")
        out.append((s, b.getvalue()))
    return out


def write_ico(images, path):
    head = struct.pack("<HHH", 0, 1, len(images))
    off = 6 + 16 * len(images)
    dirs, blobs = b"", b""
    for s, png in images:
        dirs += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(png), off + len(blobs))
        blobs += png
    open(path, "wb").write(head + dirs + blobs)


k32 = ctypes.WinDLL("kernel32", use_last_error=True)
ENUMNAME = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)
ENUMLANG = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, wintypes.WORD, ctypes.c_void_p)
k32.LoadLibraryExW.restype = wintypes.HMODULE
k32.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
k32.EnumResourceNamesW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ENUMNAME, ctypes.c_void_p]
k32.EnumResourceLanguagesW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, ENUMLANG, ctypes.c_void_p]
k32.FindResourceExW.restype = ctypes.c_void_p
k32.FindResourceExW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, wintypes.WORD]
k32.LoadResource.restype = ctypes.c_void_p
k32.LoadResource.argtypes = [wintypes.HMODULE, ctypes.c_void_p]
k32.LockResource.restype = ctypes.c_void_p
k32.LockResource.argtypes = [ctypes.c_void_p]
k32.SizeofResource.restype = wintypes.DWORD
k32.SizeofResource.argtypes = [wintypes.HMODULE, ctypes.c_void_p]
k32.FreeLibrary.argtypes = [wintypes.HMODULE]
k32.BeginUpdateResourceW.restype = wintypes.HANDLE
k32.BeginUpdateResourceW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL]
k32.UpdateResourceW.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, wintypes.WORD, ctypes.c_void_p, wintypes.DWORD]
k32.EndUpdateResourceW.argtypes = [wintypes.HANDLE, wintypes.BOOL]


def is_int(p):
    return p is not None and p >> 16 == 0


def first_group(exe):
    """(name: int or str, language, [RT_ICON ids of that group]) of the EXE's first icon group."""
    h = k32.LoadLibraryExW(exe, None, 0x2 | 0x20)  # LOAD_LIBRARY_AS_DATAFILE | AS_IMAGE_RESOURCE
    if not h:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        found = []

        def on_name(mod, typ, name, _):
            found.append(name if is_int(name) else ctypes.wstring_at(name))
            return False

        k32.EnumResourceNamesW(h, RT_GROUP_ICON, ENUMNAME(on_name), None)
        if not found:
            return None, 0, []
        name = found[0]
        key = ctypes.c_void_p(name) if isinstance(name, int) else ctypes.cast(ctypes.c_wchar_p(name), ctypes.c_void_p)
        langs = []

        def on_lang(mod, typ, nm, lang, _):
            langs.append(lang)
            return False

        k32.EnumResourceLanguagesW(h, RT_GROUP_ICON, key, ENUMLANG(on_lang), None)
        lang = langs[0] if langs else 0
        res = k32.FindResourceExW(h, RT_GROUP_ICON, key, lang)
        data = ctypes.string_at(k32.LockResource(k32.LoadResource(h, res)), k32.SizeofResource(h, res))
        n = struct.unpack_from("<H", data, 4)[0]
        ids = [struct.unpack_from("<H", data, 6 + 14 * i + 12)[0] for i in range(n)]
        return name, lang, ids
    finally:
        k32.FreeLibrary(h)


def set_exe_icon(exe, images):
    name, lang, old_ids = first_group(exe)
    if name is None:
        name, lang = 1, 0x409
    key = ctypes.c_void_p(name) if isinstance(name, int) else ctypes.cast(ctypes.c_wchar_p(name), ctypes.c_void_p)
    h = k32.BeginUpdateResourceW(exe, False)
    if not h:
        raise ctypes.WinError(ctypes.get_last_error())
    ok = True
    for i in old_ids:
        ok &= bool(k32.UpdateResourceW(h, RT_ICON, i, lang, None, 0))
    base = max(old_ids + [0]) + 1
    group = struct.pack("<HHH", 0, 1, len(images))
    for n, (s, png) in enumerate(images):
        buf = ctypes.create_string_buffer(png, len(png))
        ok &= bool(k32.UpdateResourceW(h, RT_ICON, base + n, lang, buf, len(png)))
        group += struct.pack("<BBBBHHIH", s % 256, s % 256, 0, 0, 1, 32, len(png), base + n)
    gbuf = ctypes.create_string_buffer(group, len(group))
    ok &= bool(k32.UpdateResourceW(h, RT_GROUP_ICON, key, lang, gbuf, len(group)))
    if not ok:
        err = ctypes.get_last_error()
        k32.EndUpdateResourceW(h, True)
        raise ctypes.WinError(err)
    if not k32.EndUpdateResourceW(h, False):
        raise ctypes.WinError(ctypes.get_last_error())
    return name, len(old_ids)


def main():
    apk, exe = sys.argv[1], os.path.abspath(sys.argv[2])
    path, img = app_icon_png(apk)
    images = icon_images(img)
    if "--ico" in sys.argv:
        write_ico(images, sys.argv[sys.argv.index("--ico") + 1])
    name, replaced = set_exe_icon(exe, images)
    print("ícone do app (%s, %dx%d) gravado em %s (grupo %s, %d imagens antigas substituídas)"
          % (path, img.size[0], img.size[1], os.path.basename(exe), name, replaced))


if __name__ == "__main__":
    main()
