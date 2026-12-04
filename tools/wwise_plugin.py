"""Wwise (Audiokinetic) for an Android game on the Windows player.

The game's IL2CPP code calls libAkUnitySoundEngine.so through the Android
P/Invoke declarations of its Wwise Unity integration. Audiokinetic publishes the
Windows x86-64 build of the same integration (AkUnitySoundEngine.dll) through
the Audiokinetic Launcher (an account is needed; nothing here downloads it).
This tool:

  1. finds an installed Unity integration (the Launcher's offline packages:
     WwiseUnityIntegration<version>/Unity.{Windows,Android}.tar.xz, in the user's
     Documents folder, or DUR_WWISE_INTEGRATION=<folder>);
  2. checks the ABI against the game's own library: same SDK branch (year.major)
     and the same set of SWIG entry points in the integration's Android build as
     in the game's libAkUnitySoundEngine.so; otherwise it refuses;
  3. generates and builds the P/Invoke adapter (tools/pinvoke_adapter.py) from
     the integration's Android and Windows PINVOKE declarations;
  4. installs the adapter as <Data>/Plugins/x86_64/AkUnitySoundEngine.dll, the
     official DLL next to it, and the official DSP plug-ins the APK ships.

usage: python tools/wwise_plugin.py GAME
"""
import glob, json, os, re, shutil, struct, sys, tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import pinvoke_adapter

LIB = "AkUnitySoundEngine"
TARGET = "AkUnitySoundEngine_win64.dll"
# Android-only entry points of the C# integration (no Windows member or call).
PLATFORM_ONLY = {
    "CSharp_AkPlatformInitSettings_eAudioAPI_set": "audio API choice AAudio/OpenSL ES",
    "CSharp_AkPlatformInitSettings_eAudioPath_set": "Android audio output path (fast path)",
    "CSharp_AkPlatformInitSettings_bVerboseSink_set": "Android sink debug logging",
    "CSharp_AkThreadProperties_uSchedPolicy_set": "POSIX scheduling policy of Android threads",
    "CSharp_SetAndroidActivity": "Android Activity for the audio sink; Windows has no Activity",
}
ASSET_PATHS = ("CSharp_SetBasePath", "CSharp_AddBasePath")
GEN = "Wwise/API/Runtime/Generated"


def elf_exports(d):
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", d, 0x3a)
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize) for i in range(shnum)]
    out = set()
    for s in secs:
        if s[1] == 11:  # SHT_DYNSYM
            strtab = secs[s[6]]
            for i in range(s[5] // 24):
                name, info, other, shndx, val, size = struct.unpack_from("<IBBHQQ", d, s[4] + 24 * i)
                if shndx and (info & 0xF) == 2:
                    o = strtab[4] + name
                    out.add(d[o:d.index(b"\0", o)].decode("ascii", "replace"))
    return out


def sdk_version(data):
    v = re.findall(rb"(20[12]\d\.\d+\.\d+)(?:\.\d+)?", data)
    return v[0].decode() if v else None


def candidates():
    env = os.environ.get("DUR_WWISE_INTEGRATION")
    roots = [env] if env else []
    home = os.path.expanduser("~")
    for docs in ("Documents", "Documentos", "OneDrive/Documents", "OneDrive/Documentos"):
        roots += glob.glob(os.path.join(home, docs, "WwiseUnityIntegration*"))
    roots += glob.glob(os.path.join(os.environ.get("ProgramFiles(x86)", ""), "Audiokinetic", "*", "WwiseUnityIntegration*"))
    return [r for r in roots if r and os.path.exists(os.path.join(r, "Unity.Windows.tar.xz"))
            and os.path.exists(os.path.join(r, "Unity.Android.tar.xz"))]


def extract(pkg, members_rx, dest):
    with tarfile.open(pkg) as t:
        for m in t.getmembers():
            if m.isfile() and re.search(members_rx, m.name):
                target = os.path.join(dest, m.name)
                if not os.path.exists(target) or os.path.getsize(target) != m.size:
                    t.extract(m, dest, filter="data")


def install(game, data_dir=None, quiet=False):
    g = os.path.join(ROOT, "jogos", game)
    so = os.path.join(g, "apk", "lib", "arm64-v8a", "libAkUnitySoundEngine.so")
    if not os.path.exists(so):
        return None
    game_so = open(so, "rb").read()
    game_ver = sdk_version(game_so)
    game_api = {e for e in elf_exports(game_so) if e.startswith("CSharp_")}
    run = os.path.join(ROOT, "run", game)
    data_dir = data_dir or next(iter(glob.glob(os.path.join(run, "*_Data"))), None)
    print("  Wwise do jogo: SDK %s, %d entradas SWIG" % (game_ver, len(game_api)))
    found = candidates()
    if not found:
        print("  Wwise: nenhuma integração Unity instalada. No Audiokinetic Launcher: aba Unity ->"
              " 'Download Unity integration (offline)' da versão %s (ou do mesmo ramo %s.x), plataformas"
              " Windows e Android." % (game_ver, ".".join(game_ver.split(".")[:2]) if game_ver else "?"))
        return None
    chosen, why = None, []
    for c in sorted(found, reverse=True):
        ver = re.search(r"(\d{4}\.\d+\.\d+)\.?(\d*)$", os.path.basename(c))
        work = os.path.join(ROOT, "downloads", "wwise_" + os.path.basename(c).replace("WwiseUnityIntegration", ""))
        extract(os.path.join(c, "Unity.Android.tar.xz"),
                r"Plugins/Android/arm64-v8a/Release/libAkUnitySoundEngine\.so$|Generated/Android/.*\.cs$", work)
        a_so = open(os.path.join(work, "Wwise/API/Runtime/Plugins/Android/arm64-v8a/Release/libAkUnitySoundEngine.so"), "rb").read()
        their_ver = sdk_version(a_so)
        their_api = {e for e in elf_exports(a_so) if e.startswith("CSharp_")}
        if not game_ver or not their_ver or game_ver.split(".")[:2] != their_ver.split(".")[:2]:
            why.append("%s: SDK %s, outro ramo" % (os.path.basename(c), their_ver))
            continue
        if their_api != game_api:
            why.append("%s: entradas SWIG diferentes (%d a menos, %d a mais)" % (
                os.path.basename(c), len(game_api - their_api), len(their_api - game_api)))
            continue
        chosen = (c, work, their_ver)
        break
    if not chosen:
        print("  Wwise: nenhuma integração compatível: " + "; ".join(why))
        return None
    c, work, their_ver = chosen
    print("  Wwise: integração %s (SDK %s), ABI SWIG idêntica à do jogo (%d entradas)%s" % (
        os.path.basename(c), their_ver, len(game_api), "" if their_ver == game_ver else
        "; patch diferente do jogo (%s), mesmo ramo" % game_ver))
    extract(os.path.join(c, "Unity.Windows.tar.xz"),
            r"Plugins/Windows/x86_64/(Release|DSP)/[^/]+\.dll$|Generated/(Windows|Common)/.*\.cs$", work)
    gen = os.path.join(work, GEN)
    os_getters = set()
    for f in glob.glob(os.path.join(gen, "Common", "*.cs")) + glob.glob(os.path.join(gen, "Windows", "*.cs")):
        os_getters |= set(re.findall(r"StringFromIntPtrOSString\(AkUnitySoundEnginePINVOKE\.(CSharp_\w+)\(", open(f, encoding="utf-8-sig").read()))
    out = os.path.join(ROOT, "build", game, "wwise_adapter")
    from dur_setup import _pe_exports
    win_dll = os.path.join(work, "Wwise/API/Runtime/Plugins/Windows/x86_64/Release/AkUnitySoundEngine.dll")
    dll, counts, exports, left_out = pinvoke_adapter.adapter(
        os.path.join(gen, "Android", "AkUnitySoundEnginePINVOKE_Android.cs"),
        os.path.join(gen, "Windows", "AkUnitySoundEnginePINVOKE_Windows.cs"),
        LIB, TARGET, out, os.path.join(HERE, "vsenv.cmd"), os_getters, ASSET_PATHS, PLATFORM_ONLY,
        report=os.path.join(out, "pairs.txt"), android_exports=elf_exports(game_so),
        windows_exports=_pe_exports(open(win_dll, "rb").read()))
    used_left = sorted(set(left_out) & set(re.findall(r"CSharp_\w+", open(os.path.join(g, "apk", "lib", "arm64-v8a", "libil2cpp.so"), "rb").read().decode("latin-1"))))
    print("  Wwise: adaptador %s: %s; fora (sem par no Windows): %d%s" % (
        os.path.relpath(dll, ROOT), ", ".join("%s %d" % kv for kv in sorted(counts.items())), len(left_out),
        "" if not used_left else " -- USADAS PELO JOGO: " + " ".join(used_left)))
    if data_dir:
        plugins = os.path.join(data_dir, "Plugins", "x86_64")
        os.makedirs(plugins, exist_ok=True)
        rel = os.path.join(work, "Wwise/API/Runtime/Plugins/Windows/x86_64")
        shutil.copy2(os.path.join(rel, "Release", "AkUnitySoundEngine.dll"), os.path.join(plugins, TARGET))
        shutil.copy2(dll, os.path.join(plugins, LIB + ".dll"))
        # DSP plug-ins the APK ships as separate libraries (libAkMeter.so -> AkMeter.dll)
        dsp = []
        for f in os.listdir(os.path.dirname(so)):
            m = re.fullmatch(r"lib(Ak\w+)\.so", f)
            if m and m.group(1) != LIB and os.path.exists(os.path.join(rel, "DSP", m.group(1) + ".dll")):
                shutil.copy2(os.path.join(rel, "DSP", m.group(1) + ".dll"), plugins)
                dsp.append(m.group(1))
        print("  Wwise: instalado em %s (%s + %s%s)" % (os.path.relpath(plugins, ROOT), LIB + ".dll", TARGET,
              "".join(" + %s.dll" % d for d in dsp)))
        json.dump({"integration": c, "sdk": their_ver, "game_sdk": game_ver, "counts": counts, "left_out": left_out,
                   "dsp": dsp}, open(os.path.join(g, "wwise_adapter.json"), "w", encoding="utf-8"), indent=1)
    return dll


if __name__ == "__main__":
    install(sys.argv[1])
