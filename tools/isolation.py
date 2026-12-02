"""Per-folder isolation of a game's player data (dur.bat isolar JOGO).

Builds the generic launcher (recomp/launcher/unityrecomp_player.cpp) with the
official stub's manifest, keeps Unity's stub as <Game>.unity-stub.exe and
installs the launcher as <Game>.exe, plus unityrecomp_isolate.cfg. Saves, caches and
PlayerPrefs then live in run/GAME/userdata and in
HKCU/Software/UnityRecomp/Isolated/<tag>, apart from any other copy.
`--desfazer` puts Unity's stub back.

usage: python -I isolation.py GAME [--desfazer]   (from tools/vsenv.cmd)
"""
import os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def build_launcher(official_stub):
    out = os.path.join(ROOT, "build", "launcher")
    os.makedirs(out, exist_ok=True)
    exe = os.path.join(out, "unityrecomp_player.exe")
    src = os.path.join(ROOT, "recomp", "launcher")
    newest = max(os.path.getmtime(os.path.join(src, f)) for f in os.listdir(src))
    if os.path.exists(exe) and os.path.getmtime(exe) >= newest:
        return exe
    r = subprocess.run(["cl.exe", "/nologo", "/EHsc", "/O2", "/MT", "/std:c++17", "/utf-8", "/DUNICODE", "/D_UNICODE",
                        "/Fo" + out + os.sep, "/Fe" + exe, os.path.join(src, "unityrecomp_player.cpp"),
                        "user32.lib", "shell32.lib", "advapi32.lib", "ole32.lib", "/link", "/SUBSYSTEM:WINDOWS"],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stdout[-3000:], r.stderr[-1000:])
        raise SystemExit("compilação do lançador falhou")
    # same manifest as Unity's stub (DPI awareness, OS compatibility)
    man = os.path.join(out, "player.manifest")
    if subprocess.run(["mt.exe", "-nologo", "-inputresource:%s;#1" % official_stub, "-out:" + man]).returncode == 0:
        subprocess.run(["mt.exe", "-nologo", "-manifest", man, "-outputresource:%s;#1" % exe], check=True)
    return exe


def isolate(game, undo=False):
    run = os.path.join(ROOT, "run", game)
    exe, stub = os.path.join(run, game + ".exe"), os.path.join(run, game + ".unity-stub.exe")
    cfg = os.path.join(run, "unityrecomp_isolate.cfg")
    if undo:
        if os.path.exists(stub):
            shutil.copy2(stub, exe)
            os.remove(stub)
        if os.path.exists(cfg):
            os.remove(cfg)
        print("isolamento desfeito: stub oficial da Unity de volta em", exe)
        return
    if not os.path.exists(stub):
        if not os.path.exists(exe):
            raise SystemExit("rode antes: dur.bat dados " + game)
        shutil.copy2(exe, stub)
    launcher = build_launcher(stub)
    shutil.copy2(launcher, exe)
    with open(cfg, "w", encoding="utf-8") as f:
        f.write("# isolamento dos dados do player nesta pasta (recomp/launcher, tools/isolation.py)\n")
    print("isolado:", exe, "(lançador UnityRecomp; stub oficial em", os.path.basename(stub) + ")")


if __name__ == "__main__":
    isolate(sys.argv[1], "--desfazer" in sys.argv)
