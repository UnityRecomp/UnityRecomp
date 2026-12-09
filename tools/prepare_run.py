"""Lays out a runnable Windows folder for a game: the official Unity Windows
player of the game's version, our GameAssembly.dll, the game's ARM64
libil2cpp.so (read as data) and a copy of its Android data rearranged into
the Windows layout. Nothing in the source APK tree is modified.

usage: python -I prepare_run.py --game NAME --apk-root DIR --unity DIR
           --build DIR --out DIR [--variation win64_development_il2cpp]

  --apk-root  extracted APK (with assets/bin/Data and lib/arm64-v8a)
  --unity     unity/<version> folder (windowsstandalonesupport inside)
"""
import argparse, os, shutil


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.exists(dst) and os.path.getsize(dst) == os.path.getsize(src) and \
            os.path.getmtime(dst) >= os.path.getmtime(src):
        return
    shutil.copy2(src, dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", required=True)
    ap.add_argument("--apk-root", required=True)
    ap.add_argument("--unity", required=True)
    ap.add_argument("--build", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--variation", default="win64_development_il2cpp")
    a = ap.parse_args()

    var = os.path.join(a.unity, "windowsstandalonesupport", "Variations", a.variation)
    out = a.out
    data = os.path.join(out, a.game + "_Data")
    os.makedirs(data, exist_ok=True)

    # player
    copy(os.path.join(var, "WindowsPlayer.exe"), os.path.join(out, a.game + ".exe"))
    for f in os.listdir(var):
        if f.lower().endswith((".dll", ".pdb")) or f.startswith("UnityCrashHandler"):
            if f.startswith("WindowsPlayer"):
                continue
            copy(os.path.join(var, f), os.path.join(out, f))
    copy(os.path.join(var, "Data", "Resources", "unity default resources"),
         os.path.join(data, "Resources", "unity default resources"))

    # our runtime
    for f in ("GameAssembly.dll", "GameAssembly.pdb"):
        if os.path.exists(os.path.join(a.build, f)):
            copy(os.path.join(a.build, f), os.path.join(out, f))
    copy(os.path.join(a.apk_root, "lib", "arm64-v8a", "libil2cpp.so"), os.path.join(out, "GameAssembly_arm64.so"))

    # game data (Android assets/bin/Data -> <Game>_Data)
    src = os.path.join(a.apk_root, "assets", "bin", "Data")
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        for f in files:
            s = os.path.join(root, f)
            r = os.path.normpath(os.path.join(rel, f))
            parts = r.split(os.sep)
            if parts[0] == "Managed":
                if parts[1] == "Metadata":
                    d = os.path.join(data, "il2cpp_data", "Metadata", *parts[2:])
                elif parts[1] == "Resources":
                    d = os.path.join(data, "il2cpp_data", "Resources", *parts[2:])
                elif parts[1] in ("etc", "mono"):
                    d = os.path.join(data, "il2cpp_data", "etc" if parts[1] == "etc" else "mono", *parts[2:])
                else:
                    continue
            elif r == "unity default resources":
                d = os.path.join(data, "Android", "unity default resources")  # kept for reference only
            else:
                d = os.path.join(data, r)
            copy(s, d)
    print("ready:", os.path.join(out, a.game + ".exe"))


if __name__ == "__main__":
    main()
