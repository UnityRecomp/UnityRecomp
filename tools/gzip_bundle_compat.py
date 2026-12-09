"""Gzip-wrapped AssetBundles under StreamingAssets, retargeted for the Windows player.

    python -I tools/gzip_bundle_compat.py STREAMING_ASSETS_DIR [--to 19] [--backup DIR]

Some games (Free Fire's GCommon.ResHotUpdater) ship their AssetBundles gzip-compressed;
the game inflates them itself and Unity then refuses them on Windows because their
serialized files carry the Android build target (13). Each such bundle is inflated,
retargeted with unity_data.retarget_bundle (same files, same order, same offsets,
written uncompressed) and gzipped again.

The game's resource manifest, when present next to the bundles ("fileinfo": lines of
name,sha1(bundle),size,?,sha1(gz),gz size,...; files named <name>.<sha1(gz) base64,
URL-escaped with '~'>), is rewritten with the new hashes and sizes and the files are
renamed accordingly, as the build pipeline would have produced them for this platform.
The originals are copied to --backup first. Nothing else is changed.
"""
import argparse
import base64
import gzip
import hashlib
import os
import shutil
import sys
import tempfile
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import unity_data  # noqa: E402


def b64sha1(data):
    return base64.b64encode(hashlib.sha1(data).digest()).decode()


def escaped(h):
    """'Ao0Y+...=' -> 'Ao0Y~2B...~3D' (URL escaping with '~' for '%')."""
    return urllib.parse.quote(h, safe="").replace("%", "~")


def retarget(bundle, to):
    """(new bundle bytes, retargeted count)."""
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = os.path.join(tmp, "in"), os.path.join(tmp, "out")
        open(src, "wb").write(bundle)
        n = unity_data.retarget_bundle(src, dst, to)
        return open(dst, "rb").read(), n


def manifest(root):
    """(path of fileinfo, its directory of bundles, lines) or (None, None, None)."""
    for d, _, files in os.walk(root):
        if "fileinfo" in files:
            path = os.path.join(d, "fileinfo")
            lines = open(path, encoding="utf-8").read().splitlines()
            fields = [l.split(",") for l in lines if l]
            if fields and all(len(f) >= 6 for f in fields):
                base = fields[0][0]  # the first entry names the bundles directory
                if os.path.isdir(os.path.join(d, base)):
                    return path, os.path.join(d, base), fields
    return None, None, None


def convert_cache(root, to, backup):
    """The game's content cache (persistentDataPath/contentcache/*/android): bundles it
    inflated or downloaded, stored as plain UnityFS named <name>.<sha1(bundle)>, listed
    in the cache's fileinfo. Each Android-target bundle is retargeted in place and
    renamed after its new hash; fields 2-3 (bundle hash, size) are updated, fields 5-6
    (the server's .gz) are kept: they describe the download, which did not change."""
    total = 0
    for d, _, files in os.walk(root):
        if "fileinfo" not in files:
            continue
        info_path = os.path.join(d, "fileinfo")
        fields = [l.split(",") for l in open(info_path, encoding="utf-8").read().splitlines() if l]
        if not fields or not all(len(f) >= 6 for f in fields):
            continue
        # Compulsory lists its bundle folder as the first entry; the Optional packs
        # (optionallocres, optionalpetres, ...) do not and keep them in gameassetbundles/.
        bundles_dir = os.path.join(d, fields[0][0])
        if not os.path.isdir(bundles_dir):
            bundles_dir = os.path.join(d, "gameassetbundles")
        changed = 0
        for f in fields:
            path = os.path.join(bundles_dir, *f[0].split("/")) + "." + escaped(f[1])
            if not os.path.isfile(path):
                continue
            data = open(path, "rb").read()
            if not data.startswith(b"UnityFS\0") or b64sha1(data) != f[1]:
                continue
            new, count = retarget(data, to)
            if not count:
                continue
            if backup:
                dst = os.path.join(backup, os.path.relpath(path, root))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if not os.path.exists(dst):
                    shutil.copy2(path, dst)
            f[1], f[2] = b64sha1(new), str(len(new))
            target = os.path.join(bundles_dir, *f[0].split("/")) + "." + escaped(f[1])
            with open(target, "wb") as w:
                w.write(new)
            if target != path:
                os.remove(path)
            changed += 1
        if changed:
            if backup:
                dst = os.path.join(backup, os.path.relpath(info_path, root))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if not os.path.exists(dst):
                    shutil.copy2(info_path, dst)
            with open(info_path, "w", encoding="utf-8", newline="\n") as w:
                w.write("".join(",".join(f) + "\n" for f in fields))
            print("  cache %s: %d bundles retargetados para %d (fileinfo: hash/tamanho do bundle atualizados)"
                  % (os.path.relpath(d, root), changed, to))
        total += changed
    return total


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root")
    ap.add_argument("--to", type=int, default=19)
    ap.add_argument("--backup")
    ap.add_argument("--cache", action="store_true", help="root is the game's content cache (plain UnityFS)")
    a = ap.parse_args()
    if a.cache:
        print("cache de conteúdo: %d bundles convertidos" % convert_cache(a.root, a.to, a.backup))
        return
    info_path, bundles_dir, fields = manifest(a.root)
    by_file = {}
    if info_path:
        for i, f in enumerate(fields):
            name = os.path.join(bundles_dir, *f[0].split("/")) + "." + escaped(f[4])
            by_file[os.path.normcase(os.path.abspath(name))] = i
    changed = renamed = 0
    for d, _, files in os.walk(a.root):
        for n in files:
            path = os.path.join(d, n)
            raw = open(path, "rb").read()
            if raw[:2] != b"\x1f\x8b":
                continue
            try:
                inner = gzip.decompress(raw)
            except (OSError, EOFError):
                continue
            if not inner.startswith(b"UnityFS\0"):
                continue
            new, count = retarget(inner, a.to)
            if not count:
                continue
            gz = gzip.compress(new, compresslevel=9, mtime=0)
            if a.backup:
                dst = os.path.join(a.backup, os.path.relpath(path, a.root))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if not os.path.exists(dst):
                    shutil.copy2(path, dst)
            idx = by_file.get(os.path.normcase(os.path.abspath(path)))
            target = path
            if idx is not None:
                f = fields[idx]
                if f[1] != b64sha1(inner) or f[4] != b64sha1(raw):
                    print("  [AVISO] %s: hashes do fileinfo não batem com o arquivo; manifesto não alterado para ele" % n)
                else:
                    f[1], f[2], f[4], f[5] = b64sha1(new), str(len(new)), b64sha1(gz), str(len(gz))
                    target = os.path.join(d, n.rsplit(".", 1)[0] + "." + escaped(f[4]))
            with open(target, "wb") as w:
                w.write(gz)
            if target != path:
                os.remove(path)
                renamed += 1
            changed += 1
    if info_path and renamed:
        if a.backup:
            dst = os.path.join(a.backup, os.path.relpath(info_path, a.root))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if not os.path.exists(dst):
                shutil.copy2(info_path, dst)
        with open(info_path, "w", encoding="utf-8", newline="\n") as w:
            w.write("".join(",".join(f) + "\n" for f in fields))
    print("bundles gzip: %d retargetados para %d, %d renomeados com o novo SHA-1%s"
          % (changed, a.to, renamed, " (fileinfo atualizado)" if info_path and renamed else ""))


if __name__ == "__main__":
    main()
