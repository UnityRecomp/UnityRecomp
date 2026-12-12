"""Experimental diagnostic player: the game's DATA on an official Unity Windows player,
without any of the game's code (dur.bat experimental, priority 3/6/8).

    python tools/diag_player.py build GAME --version 2022.3.11f1 [--variation win64_player_development_mono]
                                           [--container 22|17] [--retarget 19] [--label NAME]
                                           [--set-version VERSION] [--compat]
    python tools/diag_player.py run   GAME [--label NAME] [--seconds 60] [-- PLAYER ARGS...]

build  run/GAME_diag[_LABEL]/ = official Windows Mono player of --version (exe, UnityPlayer.dll,
       MonoBleedingEdge, its UnityEngine*.dll and the Windows BCL of that version) + the game's
       serialized data from the ORIGINAL APK (assets/bin/Data, read only):
         * split files joined, the Android "unity default resources" replaced by the player's;
         * build target 13 -> --retarget (19 = StandaloneWindows64) in every serialized file;
         * --container 17 rewrites format 22 files with sf_convert (lossless, verified);
       * --set-version: the Unity version label of each serialized file becomes VERSION. The
         official player refuses files whose label differs from its own version ("Invalid
         serialized file version"). Only for data whose class layouts were verified against
         that runtime (serialized_analyzer.py layout): the label is the only change, checked by
         re-reading the file (same types, objects, scripts, externals, data bytes);
       * --compat: fork_compat.py on the copy (fork class layouts -> official ones of --version,
         each object verified byte for byte against the official type tree).
       The game's managed code is NOT there (IL2CPP; its metadata is encrypted), so every
       MonoBehaviour has a missing script: this measures engine + data only.
run    starts the player with -logFile, waits, captures the window, stops it, and classifies
       how far initialization went from the log (milestones below). Output in
       run/GAME_diag[_LABEL]/test_runs/STAMP/ (Player.log, screenshot, result.json).
Nothing of the game's protections, authentication or anti-cheat is touched or emulated.
"""
import argparse
import datetime
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

MILESTONES = [  # (key, regex in Player.log, description)
    ("engine", r"Initialize engine version", "engine inicializado"),
    ("gfx", r"GfxDevice: creating device client", "dispositivo gráfico criado"),
    ("renderer", r"^\s*Renderer:", "renderer identificado"),
    ("mono", r"Mono path\[0\]|Begin MonoManager ReloadAssembly", "Mono inicializado"),
    ("assemblies", r"- Completed reload|Finished.*ReloadAssembly", "assemblies carregados"),
    ("ggm", r"UnloadTime|Platform assembly|Input initialized|Initialize engine version.*\n(?:.*\n)*?.*Input initialized",
     "globalgamemanagers lido"),
    ("input", r"Input initialized", "input inicializado"),
    ("scene", r"UnloadTime:", "primeira cena carregada"),
]
ERRORS = [r"is corrupted", r"Crash!!!", r"was compiled with a different version", r"Invalid serialized file",
          r"has an incompatible version", r"The file .* is corrupted", r"Failed to load", r"Unable to load",
          r"The referenced script .* is missing", r"missing", r"Exception", r"ERROR", r"Error"]


def _sh(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace", **kw)


def run_dir(game, label):
    return os.path.join(ROOT, "run", game + "_diag" + ("_" + label if label else ""))


def build(game, version, variation, container, retarget, label, set_version=None, compat=False):
    import unity_data
    import unity_versions
    from sf_convert import convert_bytes
    g = os.path.join(ROOT, "jogos", game)
    var = os.path.join(ROOT, "unity", version, "windowsstandalonesupport", "Variations", variation)
    if not os.path.exists(os.path.join(var, "WindowsPlayer.exe")):
        raise SystemExit("player %s %s ausente (dur.bat unity install %s --mono)" % (version, variation, version))
    bcl = unity_versions.mono_bcl(version)
    if not bcl:
        raise SystemExit("BCL Windows de %s ausente (dur.bat unity install %s --mono)" % (version, version))
    out = run_dir(game, label)
    name = os.path.basename(out)
    keep = os.path.join(ROOT, "run", "_diag_keep_" + name)
    if os.path.isdir(out):
        # earlier attempts' logs and captures survive a rebuild
        for sub in ("test_runs", "durdiag_out"):
            if os.path.isdir(os.path.join(out, sub)):
                shutil.move(os.path.join(out, sub), os.path.join(keep, sub))
        shutil.rmtree(out)
    shutil.copytree(var, out, ignore=shutil.ignore_patterns("Data", "WindowsPlayerHeadless*"))
    if os.path.isdir(keep):
        for sub in os.listdir(keep):
            shutil.move(os.path.join(keep, sub), os.path.join(out, sub))
        shutil.rmtree(keep, ignore_errors=True)
    os.replace(os.path.join(out, "WindowsPlayer.exe"), os.path.join(out, name + ".exe"))
    data = os.path.join(out, name + "_Data")
    shutil.copytree(os.path.join(var, "Data"), data)
    managed = os.path.join(data, "Managed")
    os.makedirs(managed, exist_ok=True)
    n_bcl = 0
    for sub in ("", "Facades"):
        d = os.path.join(bcl, sub)
        for f in os.listdir(d):
            if f.lower().endswith(".dll") and not os.path.exists(os.path.join(managed, f)):
                shutil.copy2(os.path.join(d, f), os.path.join(managed, f))
                n_bcl += 1
    src = os.path.join(g, "apk", "assets", "bin", "Data")
    stats = {"serializados": 0, "retarget": 0, "convertidos_17": 0, "copiados": 0, "juntados": 0, "erros": []}
    groups = {}
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        if rel.split(os.sep)[0] == "Managed":
            continue  # IL2CPP metadata: encrypted, not used, never touched
        for f in files:
            s = os.path.join(root, f)
            m = re.fullmatch(r"(.+)\.split(\d+)", f)
            if m:
                groups.setdefault(os.path.normpath(os.path.join(rel, m.group(1))), []).append(s)
                continue
            if rel == "." and f == "unity default resources":
                continue
            _emit(s, os.path.join(data, rel, f), container, retarget, stats, convert_bytes, set_version)
    tmp = os.path.join(out, "_join")
    os.makedirs(tmp, exist_ok=True)
    for target, parts in groups.items():
        j = os.path.join(tmp, "j")
        unity_data.join_splits(parts, j, replace_existing=True)
        _emit(j, os.path.join(data, target), container, retarget, stats, convert_bytes, set_version)
        os.remove(j)
        stats["juntados"] += 1
    shutil.rmtree(tmp, ignore_errors=True)
    compat_rep = None
    if compat:
        import fork_compat
        compat_rep = fork_compat.process(data, version)
        print("fork_compat:", json.dumps([(c["classe"], c["convertidos"], c["sem_conversao"]) for c in compat_rep["classes"]],
                                         ensure_ascii=False))
    info = {"jogo": game, "fork_compat": compat_rep, "runtime": version, "variacao": variation, "container": container, "retarget": retarget,
            "rotulo_de_versao": set_version,
            "bcl": bcl, "dlls_bcl": n_bcl, "dados": stats, "criado": datetime.datetime.now().isoformat(timespec="seconds")}
    json.dump(info, open(os.path.join(out, "diag_player.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps({k: v for k, v in info.items() if k != "dados"}, ensure_ascii=False))
    print({k: (v if k != "erros" else len(v)) for k, v in stats.items()})
    return out


def relabel(b, version):
    """Same file with the Unity version label replaced; verified by re-reading."""
    from sf_format import read_sf, write_sf
    from sf_convert import same_content
    sf = read_sf(b)
    if sf.unity_version == version:
        return b
    old = sf.unity_version
    p = sf.header_size
    if len(old) == len(version) and b[p:p + len(old) + 1] == old.encode() + b"\0":
        nb = b[:p] + version.encode() + b[p + len(old):]
    else:
        sf.unity_version = version
        nb = write_sf(sf, sf.version, b[sf.data_offset:])
        sf.unity_version = old
    back = read_sf(nb)
    back_label, back.unity_version = back.unity_version, old
    if back_label != version or same_content(sf, back) or nb[back.data_offset:] != b[sf.data_offset:]:
        raise ValueError("relabel verification failed")
    return nb


def _emit(s, d, container, retarget, stats, convert_bytes, set_version=None):
    import unity_data
    os.makedirs(os.path.dirname(d), exist_ok=True)
    with open(s, "rb") as f:
        head = f.read(64)
    if unity_data.target_offset(head + b"\0" * 0, os.path.getsize(s)) is None and not _looks_sf(head):
        shutil.copy2(s, d)
        stats["copiados"] += 1
        return
    b = open(s, "rb").read()
    if container and container < struct.unpack_from(">I", b, 8)[0]:
        try:
            b, _ = convert_bytes(b, container)
            stats["convertidos_17"] += 1
        except Exception as e:  # noqa: BLE001 - recorded, file kept as is
            stats["erros"].append((os.path.basename(s), str(e)))
    if set_version:
        try:
            nb = relabel(bytes(b), set_version)
            if nb is not b:
                stats["rotulo_trocado"] = stats.get("rotulo_trocado", 0) + 1
            b = nb
        except Exception as e:  # noqa: BLE001
            stats["erros"].append((os.path.basename(s), "rotulo: %s" % e))
    t = unity_data.target_offset(b)
    if t:
        _, _, endian, off = t
        fm = "<i" if endian == 0 else ">i"
        if retarget and struct.unpack_from(fm, b, off)[0] != retarget:
            b = bytearray(b)
            struct.pack_into(fm, b, off, retarget)
            stats["retarget"] += 1
        stats["serializados"] += 1
    with open(d, "wb") as w:
        w.write(b)


def _looks_sf(head):
    return len(head) >= 20 and 9 <= struct.unpack_from(">I", head, 8)[0] <= 30 and head[16] in (0, 1)


CLASS_SAMPLE = {28: "Texture2D", 83: "AudioClip", 21: "Material", 74: "AnimationClip", 48: "Shader", 43: "Mesh",
                1: "GameObject", 49: "TextAsset", 213: "Sprite", 128: "Font"}


def resource_list(game, label, per_class=12, seed=7):
    """Resources.Load paths from the game's own ResourceManager (globalgamemanagers), sampled
    per class of the target object -> run dir/durdiag_resources.txt ("path<TAB>class")."""
    import random
    from sf_format import read_sf
    out = run_dir(game, label)
    data = os.path.join(out, os.path.basename(out) + "_Data")
    d = open(os.path.join(data, "globalgamemanagers"), "rb").read()
    sf = read_sf(d)
    rm = next(o for o in sf.objects if o.class_id == 147)
    raw = d[sf.data_offset + rm.start:sf.data_offset + rm.start + rm.size]
    n = struct.unpack_from("<i", raw, 0)[0]
    p, entries = 4, []
    for _ in range(n):
        ln = struct.unpack_from("<i", raw, p)[0]
        name = raw[p + 4:p + 4 + ln].decode("utf-8", "replace")
        p = (p + 4 + ln + 3) & ~3
        fid, pid = struct.unpack_from("<iq", raw, p)
        p += 12
        entries.append((name, fid, pid))
    cache, by_class = {}, {}
    rnd = random.Random(seed)
    rnd.shuffle(entries)
    for name, fid, pid in entries:
        if fid == 0 or fid > len(sf.externals):
            continue
        f = os.path.join(data, sf.externals[fid - 1][3])
        if f not in cache:
            try:
                h = open(f, "rb").read(1 << 20)
                ef = read_sf(h, os.path.getsize(f))
                cache[f] = {o.path_id: o.class_id for o in ef.objects}
            except Exception:  # noqa: BLE001
                cache[f] = {}
        cid = cache[f].get(pid)
        if cid in CLASS_SAMPLE and len(by_class.setdefault(cid, [])) < per_class:
            by_class[cid].append(name)
        if len(cache) > 4000 and all(len(by_class.get(c, [])) >= per_class for c in CLASS_SAMPLE):
            break
    lines = ["%s\t%s" % (nm, CLASS_SAMPLE[c]) for c, v in sorted(by_class.items()) for nm in v]
    open(os.path.join(out, "durdiag_resources.txt"), "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("ResourceManager: %d entradas; amostra %s" % (len(entries), {CLASS_SAMPLE[c]: len(v) for c, v in by_class.items()}))
    return len(entries)


def add_script(game, label, version):
    """Compiles tests/diag_player/DurDiag.cs (our own code) with the official csc of the runtime
    against its UnityEngine modules and registers it in the diagnostic copy only."""
    out = run_dir(game, label)
    data = os.path.join(out, os.path.basename(out) + "_Data")
    managed = os.path.join(data, "Managed")
    import glob
    # Roslyn from the installed .NET SDK (the csc.exe in Unity's BCL folder lacks its own dependencies);
    # it compiles against the runtime's own mscorlib/UnityEngine (/nostdlib), so the output targets that runtime
    sdk = sorted(glob.glob(r"C:\Program Files\dotnet\sdk\*\Roslyn\bincore\csc.dll"))
    if not sdk:
        raise SystemExit("Roslyn (.NET SDK) não encontrado")
    csc = ["dotnet", sdk[-1]]
    refs = [os.path.join(managed, f) for f in os.listdir(managed)
            if f.endswith(".dll") and (f.startswith("UnityEngine") or f in ("mscorlib.dll", "System.dll", "System.Core.dll",
                                                                          "netstandard.dll"))]
    dll = os.path.join(managed, "DurDiag.dll")
    r = _sh(csc + ["/nologo", "/target:library", "/nostdlib+", "/optimize+", "/out:" + dll] + ["/r:" + x for x in refs] +
            [os.path.join(ROOT, "tests", "diag_player", "DurDiag.cs")])
    if r.returncode:
        raise SystemExit("csc falhou:\n" + r.stdout[-4000:] + r.stderr[-2000:])
    sa = os.path.join(data, "ScriptingAssemblies.json")
    j = json.load(open(sa, encoding="utf-8"))
    if "DurDiag.dll" not in j["names"]:
        j["names"].append("DurDiag.dll")
        j["types"].append(16)
    json.dump(j, open(sa, "w", encoding="utf-8"), separators=(",", ":"))
    ri = os.path.join(data, "RuntimeInitializeOnLoads.json")
    j = json.load(open(ri, encoding="utf-8"))
    if not any(e["assemblyName"] == "DurDiag" for e in j["root"]):
        j["root"].append({"assemblyName": "DurDiag", "nameSpace": "", "className": "DurDiagBoot", "methodName": "Boot",
                          "loadTypes": 0, "isUnityClass": False})
    json.dump(j, open(ri, "w", encoding="utf-8"), separators=(",", ":"))
    print("DurDiag.dll compilado e registrado (%d referências)" % len(refs))


def build_il2cpp(game, version, runtime_dll, label="il2cpp"):
    """Official IL2CPP player of `version` + a runtime-only GameAssembly.dll (dur.bat parcial, no game
    code) + the game's data (hard links to the diagnostic copy) + the game's ORIGINAL
    global-metadata.dat, unmodified. Shows where the game's own IL2CPP initialization stops."""
    vr = os.path.join(ROOT, "unity", version, "windowsstandalonesupport", "Variations")
    var = next(os.path.join(vr, v) for v in ("win64_player_development_il2cpp", "win64_development_il2cpp")
               if os.path.isdir(os.path.join(vr, v)))
    out = run_dir(game, label)
    name = os.path.basename(out)
    if os.path.isdir(out):
        shutil.rmtree(out)
    shutil.copytree(var, out, ignore=shutil.ignore_patterns("Data", "*.pdb", "WindowsPlayerHeadless*"))
    os.replace(os.path.join(out, "WindowsPlayer.exe"), os.path.join(out, name + ".exe"))
    shutil.copy2(runtime_dll, os.path.join(out, "GameAssembly.dll"))
    src = os.path.join(run_dir(game, ""), game + "_diag_Data")
    data = os.path.join(out, name + "_Data")
    n = 0
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        if rel.split(os.sep)[0] == "Managed":
            continue
        os.makedirs(os.path.join(data, rel), exist_ok=True)
        for f in files:
            os.link(os.path.join(root, f), os.path.join(data, rel, f))
            n += 1
    g = os.path.join(ROOT, "jogos", game, "apk", "assets", "bin", "Data")
    for f in ("ScriptingAssemblies.json", "RuntimeInitializeOnLoads.json"):
        os.remove(os.path.join(data, f))
        shutil.copy2(os.path.join(g, f), os.path.join(data, f))
    md = os.path.join(data, "il2cpp_data", "Metadata")
    os.makedirs(md, exist_ok=True)
    shutil.copy2(os.path.join(g, "Managed", "Metadata", "global-metadata.dat"), os.path.join(md, "global-metadata.dat"))
    vres = os.path.join(var, "Data", "Resources", "unity default resources")
    if os.path.exists(vres):
        os.remove(os.path.join(data, "Resources", "unity default resources"))
        shutil.copy2(vres, os.path.join(data, "Resources", "unity default resources"))
    print("player IL2CPP %s em %s (%d arquivos de dados ligados; metadata original copiada sem alteração)" % (version, out, n))


def classify(log):
    reached = [(k, desc) for k, rx, desc in MILESTONES if re.search(rx, log, re.M)]
    errs = {}
    for line in log.splitlines():
        for rx in ERRORS:
            if re.search(rx, line):
                key = re.sub(r"\d+", "N", line.strip())[:140]
                errs[key] = errs.get(key, 0) + 1
                break
    return reached, sorted(errs.items(), key=lambda kv: -kv[1])[:60]


def run(game, label, seconds, extra):
    out = run_dir(game, label)
    name = os.path.basename(out)
    exe = os.path.join(out, name + ".exe")
    if not os.path.exists(exe):
        raise SystemExit("rode primeiro: diag_player.py build %s" % game)
    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    td = os.path.join(out, "test_runs", stamp)
    os.makedirs(td)
    logf = os.path.join(td, "Player.log")
    args = [exe, "-logFile", logf, "-screen-fullscreen", "0", "-screen-width", "1280", "-screen-height", "720"] + extra
    t0 = time.time()
    p = subprocess.Popen(args, cwd=out)
    alive = True
    shot = None
    while time.time() - t0 < seconds:
        if p.poll() is not None:
            alive = False
            break
        time.sleep(1)
    if alive:
        cap = os.path.join(HERE, "capture.ps1")
        png = os.path.join(td, "screenshot.png")
        if os.path.exists(cap):
            r = _sh(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", cap, "-ProcessId", str(p.pid),
                     "-Out", png], timeout=60)
            shot = png if os.path.exists(png) else None
            if not shot:
                open(os.path.join(td, "capture_err.txt"), "w").write(r.stdout + r.stderr)
        p.kill()
        p.wait()
    log = open(logf, encoding="utf-8", errors="replace").read() if os.path.exists(logf) else ""
    reached, errs = classify(log)
    res = {"stamp": stamp, "args": args[1:], "segundos": round(time.time() - t0, 1), "vivo_ate_o_fim": alive,
           "codigo_saida": None if alive else p.returncode, "etapas": [d for _, d in reached],
           "etapas_chave": [k for k, _ in reached], "erros_mais_frequentes": errs, "screenshot": shot,
           "linhas_log": log.count("\n")}
    json.dump(res, open(os.path.join(td, "result.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps({k: res[k] for k in ("stamp", "segundos", "vivo_ate_o_fim", "codigo_saida", "etapas", "screenshot",
                                          "linhas_log")}, ensure_ascii=False))
    for e, n in errs[:25]:
        print("  %5d  %s" % (n, e))
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["build", "run", "script", "resources", "build-il2cpp"])
    ap.add_argument("--runtime-dll", default=None)
    ap.add_argument("game")
    ap.add_argument("--version", default="2022.3.11f1")
    ap.add_argument("--variation", default="win64_player_development_mono")
    ap.add_argument("--container", type=int, default=0)
    ap.add_argument("--retarget", type=int, default=19)
    ap.add_argument("--label", default="")
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--set-version", default=None)
    ap.add_argument("--compat", action="store_true")
    a, extra = ap.parse_known_args()
    extra = [x for x in extra if x != "--"]
    if a.cmd == "build-il2cpp":
        build_il2cpp(a.game, a.version, a.runtime_dll, a.label or "il2cpp")
    elif a.cmd == "script":
        add_script(a.game, a.label, a.version)
    elif a.cmd == "resources":
        resource_list(a.game, a.label)
    elif a.cmd == "build":
        build(a.game, a.version, a.variation, a.container, a.retarget, a.label, a.set_version, a.compat)
    else:
        run(a.game, a.label, a.seconds, extra)


if __name__ == "__main__":
    main()
