"""Mono path: Unity Android games built with the Mono backend, independent of the
IL2CPP pipeline. The managed code (assets/bin/Data/Managed/*.dll) is portable CIL, so
nothing is translated: the official Windows Mono player of the SAME Unity version runs
it, with the Android data retargeted to Windows (build target 13 -> 19).

What can not move to Windows is reported, never hidden:
  * P/Invoke into the APK's Android libraries (lib/<abi>/*.so) or Android system libs;
  * Android Java bridge use (UnityEngine.AndroidJavaObject/Class/Proxy, AndroidJNI*):
    the Windows player has no JVM behind those calls;
  * assemblies the Windows player does not ship (Android-only UnityEngine modules).

usage:
  python -I mono_path.py analyze APK_OR_DIR [--json OUT]
  python -I mono_path.py setup JOGO APK      jogos/JOGO/apk + análise (jogos/JOGO/mono_analysis.json)
  python -I mono_path.py dados JOGO [--variacao win32_nondevelopment_mono]
                                             run/JOGO com o player Windows Mono da mesma versão
"""
import json, os, re, shutil, struct, sys, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

# ---------------------------------------------------------------------------
# ECMA-335 metadata (only what this report needs)

_CODED = {  # name: (tag bits, tables)
    "TypeDefOrRef": (2, [2, 1, 0x1B]), "HasConstant": (2, [4, 8, 0x17]),
    "HasCustomAttribute": (5, [6, 4, 1, 2, 8, 9, 0xA, 0, 0xE, 0x17, 0x14, 0x11, 0x1A, 0x1B, 0x20, 0x23, 0x26,
                               0x27, 0x28, 0x2A, 0x2C, 0x2B]),
    "HasFieldMarshal": (1, [4, 8]), "HasDeclSecurity": (2, [2, 6, 0x20]),
    "MemberRefParent": (3, [2, 1, 0x1A, 6, 0x1B]), "HasSemantics": (1, [0x14, 0x17]),
    "MethodDefOrRef": (1, [6, 0xA]), "MemberForwarded": (1, [4, 6]), "Implementation": (2, [0x26, 0x23, 0x27]),
    "CustomAttributeType": (3, [6, 0xA]), "ResolutionScope": (2, [0, 0x1A, 0x23, 1]), "TypeOrMethodDef": (1, [2, 6]),
}
# columns: 2/4 fixed, "S" string, "G" guid, "B" blob, ("T", table), ("C", coded)
_SCHEMA = {
    0x00: [2, "S", "G", "G", "G"], 0x01: [("C", "ResolutionScope"), "S", "S"],
    0x02: [4, "S", "S", ("C", "TypeDefOrRef"), ("T", 4), ("T", 6)], 0x03: [("T", 4)], 0x04: [2, "S", "B"],
    0x05: [("T", 6)], 0x06: [4, 2, 2, "S", "B", ("T", 8)], 0x07: [("T", 8)], 0x08: [2, 2, "S"],
    0x09: [("T", 2), ("C", "TypeDefOrRef")], 0x0A: [("C", "MemberRefParent"), "S", "B"],
    0x0B: [2, ("C", "HasConstant"), "B"], 0x0C: [("C", "HasCustomAttribute"), ("C", "CustomAttributeType"), "B"],
    0x0D: [("C", "HasFieldMarshal"), "B"], 0x0E: [2, ("C", "HasDeclSecurity"), "B"], 0x0F: [2, 4, ("T", 2)],
    0x10: [4, ("T", 4)], 0x11: ["B"], 0x12: [("T", 2), ("T", 0x14)], 0x13: [("T", 0x14)],
    0x14: [2, "S", ("C", "TypeDefOrRef")], 0x15: [("T", 2), ("T", 0x17)], 0x16: [("T", 0x17)], 0x17: [2, "S", "B"],
    0x18: [2, ("T", 6), ("C", "HasSemantics")], 0x19: [("T", 2), ("C", "MethodDefOrRef"), ("C", "MethodDefOrRef")],
    0x1A: ["S"], 0x1B: ["B"], 0x1C: [2, ("C", "MemberForwarded"), "S", ("T", 0x1A)], 0x1D: [4, ("T", 4)],
    0x1E: [4, 4], 0x1F: [4], 0x20: [4, 2, 2, 2, 2, 4, "B", "S", "S"], 0x21: [4], 0x22: [4, 4, 4],
    0x23: [2, 2, 2, 2, 4, "B", "S", "S", "B"],
}


class Assembly:
    def __init__(self, data):
        self.d = data
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("não é PE")
        nsec, opt_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
        opt = pe + 24
        magic = struct.unpack_from("<H", data, opt)[0]
        dd = opt + (96 if magic == 0x10B else 112)
        cli_rva = struct.unpack_from("<I", data, dd + 14 * 8)[0]
        if not cli_rva:
            raise ValueError("sem cabeçalho CLI (DLL nativa)")
        self.secs = []
        s = opt + opt_size
        for i in range(nsec):
            vsize, va, rsize, raw = struct.unpack_from("<IIII", data, s + 40 * i + 8)
            self.secs.append((va, max(vsize, rsize), raw))
        cli = self.off(cli_rva)
        md_rva = struct.unpack_from("<I", data, cli + 8)[0]
        md = self.off(md_rva)
        if data[md:md + 4] != b"BSJB":
            raise ValueError("metadata CLI sem assinatura BSJB")
        vlen = struct.unpack_from("<I", data, md + 12)[0]
        p = md + 16 + vlen + 2
        nstreams = struct.unpack_from("<H", data, p)[0]
        p += 2
        self.streams = {}
        for _ in range(nstreams):
            o, sz = struct.unpack_from("<II", data, p)
            p += 8
            e = data.index(b"\0", p)
            name = data[p:e].decode("ascii")
            p = (e + 4) & ~3
            self.streams[name] = (md + o, sz)
        self._tables()

    def off(self, rva):
        for va, size, raw in self.secs:
            if va <= rva < va + size:
                return rva - va + raw
        raise ValueError("RVA %#x fora das seções" % rva)

    def _tables(self):
        d = self.d
        t0, _ = self.streams.get("#~") or self.streams["#-"]
        heap = d[t0 + 6]
        valid = struct.unpack_from("<Q", d, t0 + 8)[0]
        p = t0 + 24
        self.rows = {}
        for i in range(64):
            if valid >> i & 1:
                self.rows[i] = struct.unpack_from("<I", d, p)[0]
                p += 4
        sw, gw, bw = (4 if heap & 1 else 2), (4 if heap & 2 else 2), (4 if heap & 4 else 2)

        def width(col):
            if col in (2, 4):
                return col
            if col == "S":
                return sw
            if col == "G":
                return gw
            if col == "B":
                return bw
            if col[0] == "T":
                return 2 if self.rows.get(col[1], 0) < 1 << 16 else 4
            bits, tabs = _CODED[col[1]]
            return 2 if max(self.rows.get(t, 0) for t in tabs) < 1 << (16 - bits) else 4

        self.tab = {}
        for i in sorted(self.rows):
            if i not in _SCHEMA:
                break  # tables after the last known one are not needed here
            cols = [width(c) for c in _SCHEMA[i]]
            self.tab[i] = (p, cols)
            p += sum(cols) * self.rows[i]

    def row(self, t, i):
        p, cols = self.tab[t]
        p += sum(cols) * i
        out = []
        for w in cols:
            out.append(struct.unpack_from("<H" if w == 2 else "<I", self.d, p)[0])
            p += w
        return out

    def string(self, i):
        s0, _ = self.streams["#Strings"]
        e = self.d.index(b"\0", s0 + i)
        return self.d[s0 + i:e].decode("utf-8", "replace")

    def name(self):
        if self.rows.get(0x20):
            return self.string(self.row(0x20, 0)[7])
        return self.string(self.row(0, 0)[1])

    def type_refs(self):
        return [(self.string(r[2]), self.string(r[1])) for r in (self.row(1, i) for i in range(self.rows.get(1, 0)))]

    def assembly_refs(self):
        return [self.string(self.row(0x23, i)[6]) for i in range(self.rows.get(0x23, 0))]

    def pinvokes(self):
        """[(module, entry point)] from ImplMap."""
        mods = [self.string(self.row(0x1A, i)[0]) for i in range(self.rows.get(0x1A, 0))]
        out = []
        for i in range(self.rows.get(0x1C, 0)):
            flags, fwd, name, scope = self.row(0x1C, i)
            out.append((mods[scope - 1] if 0 < scope <= len(mods) else "?", self.string(name)))
        return out


# ---------------------------------------------------------------------------

ANDROID_BRIDGE = ("AndroidJavaObject", "AndroidJavaClass", "AndroidJavaProxy", "AndroidJNI", "AndroidJNIHelper",
                  "AndroidJavaRunnable")
ANDROID_SYSTEM_LIBS = {"libc", "libc.so", "liblog", "liblog.so", "libdl", "libandroid", "libandroid.so", "libGLESv2",
                       "libEGL", "libOpenSLES", "libm", "libz", "libmono", "libmonobdwgc-2.0", "libunity", "libmain"}
# resolved by the Windows Mono runtime / player itself
WINDOWS_OK = {"__internal", "kernel32", "user32", "mono", "monoposixhelper", "libmonoposixhelper", "libmono-native",
              "system.native", "system.globalization.native", "msvcrt", "ole32", "oleaut32", "advapi32", "ws2_32",
              "winmm", "gdi32", "shell32", "unityplayer", "audiopluginmsnativeplugin", "libmonosgen-2.0",
              "mono-2.0-bdwgc", "mono-2.0-sgen", "monoposixhelper.dll", "iphlpapi", "secur32", "crypt32", "bcrypt",
              "ntdll", "psapi", "version", "shlwapi", "dbghelp", "uxtheme", "imm32", "dwmapi"}


def _norm_lib(m):
    m = m.lower().replace("\\", "/").split("/")[-1]
    for suf in (".so", ".dll", ".dylib"):
        if m.endswith(suf):
            m = m[:-len(suf)]
    return m


def _source_files(src):
    """{relative path: bytes loader} for an APK/XAPK/folder (assets + lib only)."""
    out = {}
    if os.path.isdir(src):
        for root, _, fs in os.walk(src):
            for f in fs:
                p = os.path.join(root, f)
                out[os.path.relpath(p, src).replace("\\", "/")] = (lambda p=p: open(p, "rb").read())
        return out
    z = zipfile.ZipFile(src)
    inner = [n for n in z.namelist() if n.lower().endswith(".apk")]
    if inner:
        import io
        for n in inner:
            zi = zipfile.ZipFile(io.BytesIO(z.read(n)))
            for m in zi.namelist():
                out.setdefault(m, (lambda zi=zi, m=m: zi.read(m)))
    for m in z.namelist():
        out.setdefault(m, (lambda m=m: z.read(m)))
    return out


def analyze(src):
    files = _source_files(src)
    managed = {k: v for k, v in files.items()
               if re.match(r"(assets/bin/Data/|)Managed/[^/]+\.dll$", k, re.I) or
               re.match(r"assets/bin/Data/Managed/[^/]+\.dll$", k, re.I)}
    native_libs = {}
    for k in files:
        m = re.match(r"lib/([^/]+)/([^/]+\.so)$", k)
        if m:
            native_libs.setdefault(_norm_lib(m.group(2)), []).append(m.group(1))
    rep = {"source": os.path.abspath(src), "assemblies": [], "pinvoke": {}, "android_bridge": {},
           "unreadable": [], "native_libs": native_libs, "problems": [], "warnings": []}
    for k in sorted(managed):
        try:
            a = Assembly(managed[k]())
        except Exception as ex:
            rep["unreadable"].append({"file": k, "error": str(ex)})
            continue
        nm = a.name()
        rep["assemblies"].append(nm)
        refs = [n for ns, n in a.type_refs() if ns == "UnityEngine" and n in ANDROID_BRIDGE]
        if refs:
            rep["android_bridge"][nm] = sorted(set(refs))
        for mod, entry in a.pinvokes():
            rep["pinvoke"].setdefault(_norm_lib(mod), {}).setdefault(nm, []).append(entry)
    rep["pinvoke_class"] = {}
    bcl_names = lambda nm: nm in ("mscorlib", "System", "netstandard") or nm.startswith(("System.", "Mono."))
    for mod, users in sorted(rep["pinvoke"].items()):
        n = sum(len(v) for v in users.values())
        so = mod if mod in native_libs else "lib" + mod if "lib" + mod in native_libs else None
        game_users = [u for u in users if not bcl_names(u)]
        if mod in WINDOWS_OK:
            kind = "windows_ok"  # resolved by the Windows Mono runtime / player / OS
        elif not game_users:
            # only the class libraries call it, on their Android/Unix code paths; a Windows build
            # ships the Windows profile of the BCL (mono_path.dados swaps it)
            kind = "bcl_platform"
        elif so:
            kind = "android_so"  # the game's own ARM library: needs a Windows build or translation
            rep["problems"].append("P/Invoke em %s.so (%d funções, %s): biblioteca ARM do APK sem equivalente "
                                   "Windows; as chamadas falham com DllNotFoundException" % (so, n, ", ".join(game_users)))
        elif mod in ANDROID_SYSTEM_LIBS or mod.startswith("lib"):
            kind = "android_system"
            rep["warnings"].append("P/Invoke em %s (%d funções, %s): biblioteca do Android" % (mod, n, ", ".join(game_users)))
        else:
            kind = "unknown"
            rep["warnings"].append("P/Invoke em %s (%d funções, %s): sem DLL correspondente conhecida"
                                   % (mod, n, ", ".join(game_users)))
        rep["pinvoke_class"][mod] = kind
    for nm, refs in sorted(rep["android_bridge"].items()):
        if nm.startswith("UnityEngine"):
            continue  # the engine's own declarations
        rep["warnings"].append("%s usa a ponte Java do Android (%s): no player Windows essas chamadas não têm JVM "
                               "(o código normalmente as protege com Application.platform)" % (nm, ", ".join(refs)))
    for u in rep["unreadable"]:
        rep["problems"].append("assembly ilegível %s: %s" % (u["file"], u["error"]))
    if not rep["assemblies"]:
        rep["problems"].append("nenhum assembly gerenciado em assets/bin/Data/Managed (não é Mono?)")
    return rep


# ---------------------------------------------------------------------------

def _unity_version(apk_dir):
    import apk_scanner
    try:
        r = apk_scanner.scan(apk_dir) if hasattr(apk_scanner, "scan") else None
    except Exception:
        r = None
    if r and r.get("unity_version"):
        return r["unity_version"], r.get("changeset")
    for root, _, fs in os.walk(os.path.join(apk_dir, "lib")):
        if "libunity.so" in fs:
            m = re.search(rb"(\d{1,4}\.\d+\.\d+[abfp]\d+) \(([0-9a-f]{12})\)", open(os.path.join(root, "libunity.so"), "rb").read())
            if m:
                return m.group(1).decode(), m.group(2).decode()
    raise SystemExit("versão da Unity não encontrada em %s" % apk_dir)


def setup(game, source):
    g = os.path.join(ROOT, "jogos", game)
    apk = os.path.join(g, "apk")
    os.makedirs(apk, exist_ok=True)
    files = _source_files(source)
    n = 0
    for k, load in files.items():
        parts = [p for p in k.split("/") if p not in ("", ".")]
        if not parts or ".." in parts or ":" in parts[0]:
            continue
        if not (k.startswith(("assets/", "lib/")) or k == "AndroidManifest.xml"):
            continue
        t = os.path.join(apk, *parts)
        os.makedirs(os.path.dirname(t), exist_ok=True)
        with open(t, "wb") as o:
            o.write(load())
        n += 1
    open(os.path.join(g, "origem.txt"), "w", encoding="utf-8").write(os.path.abspath(source) + "\n")
    ver, cs = _unity_version(apk)
    open(os.path.join(g, "unity.txt"), "w").write(ver)
    rep = analyze(apk)
    rep.update(unity=ver, changeset=cs, backend="Mono")
    json.dump(rep, open(os.path.join(g, "mono_analysis.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    _print(rep)
    print("jogos/%s: %d arquivos; Unity %s (%s)" % (game, n, ver, cs))
    return rep


def _print(rep):
    print("assemblies: %d  P/Invoke: %s" % (len(rep["assemblies"]),
                                           {m: rep["pinvoke_class"].get(m) for m in rep["pinvoke"]} or "nenhum"))
    for p in rep["problems"]:
        print("  [PROBLEMA]", p)
    for w in rep["warnings"]:
        print("  [AVISO]", w)


def _mono_variation(ver, prefer=None):
    import unity_versions
    st = unity_versions.installed(ver)
    for v in ([prefer] if prefer else []) + ["win64_player_nondevelopment_mono", "win64_nondevelopment_mono", "win32_nondevelopment_mono",
              "win32_player_nondevelopment_mono"]:
        if v in st["players"]:
            return os.path.join(st["dir"], "windowsstandalonesupport", "Variations", v)
    return None


def resolve_references(managed, bcl):
    """Copies, transitively, every referenced assembly missing from `managed` that the BCL
    profile has (itself or Facades/). Returns (added, {unresolved: [users]})."""
    added = []
    while True:
        have = {f[:-4].lower() for f in os.listdir(managed) if f.lower().endswith(".dll")}
        missing = {}
        for f in os.listdir(managed):
            if not f.lower().endswith(".dll"):
                continue
            try:
                refs = Assembly(open(os.path.join(managed, f), "rb").read()).assembly_refs()
            except Exception:
                continue
            for r in refs:
                if r.lower() not in have:
                    missing.setdefault(r, []).append(f)
        new = 0
        for r in list(missing):
            for d in (bcl, os.path.join(bcl, "Facades")):
                s = os.path.join(d, r + ".dll")
                if os.path.exists(s):
                    shutil.copy2(s, os.path.join(managed, r + ".dll"))
                    added.append(r)
                    missing.pop(r)
                    new += 1
                    break
        if not new:
            return added, missing


def dados(game, variation=None):
    import unity_data, unity_versions
    g = os.path.join(ROOT, "jogos", game)
    ver = open(os.path.join(g, "unity.txt")).read().strip()
    var = _mono_variation(ver, variation)
    if variation and (not var or os.path.basename(var) != variation):
        raise SystemExit("variação %s não instalada para %s" % (variation, ver))
    if not var:
        print("player Windows Mono de %s ausente: instalando pelos canais oficiais" % ver)
        unity_versions.install(ver, mono=True, player=False)
        var = _mono_variation(ver)
    if not var:
        raise SystemExit("a instalação da Unity %s não trouxe um player Windows Mono utilizável" % ver)
    run = os.path.join(ROOT, "run", game)
    data = os.path.join(run, game + "_Data")
    if os.path.isdir(run):
        shutil.rmtree(run)
    # the player: exe + UnityPlayer.dll + MonoBleedingEdge (or Mono for old runtimes)
    shutil.copytree(var, run, ignore=shutil.ignore_patterns("*.pdb", "Data", "WindowsPlayerHeadless.exe"))
    exe = next(x for x in ("WindowsPlayer.exe", "player_win.exe") if os.path.exists(os.path.join(run, x)))
    os.replace(os.path.join(run, exe), os.path.join(run, game + ".exe"))
    vdata = os.path.join(var, "Data")
    if os.path.isdir(vdata):
        shutil.copytree(vdata, data, dirs_exist_ok=True)  # Windows default resources, Mono config
    src = os.path.join(g, "apk", "assets", "bin", "Data")
    win_managed = set(os.listdir(os.path.join(data, "Managed"))) if os.path.isdir(os.path.join(data, "Managed")) else set()
    kept_engine = []
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        for f in files:
            parts = os.path.normpath(os.path.join(rel, f)).split(os.sep)
            s = os.path.join(root, f)
            if parts == ["unity default resources"]:
                continue  # Android's; the Windows player brings its own
            if parts[0] == "Managed" and len(parts) == 2 and f in win_managed and f.startswith("UnityEngine"):
                kept_engine.append(f)  # the Windows build of the engine modules stays
                continue
            if parts == ["data.unity3d"]:
                unity_data.unpack(s, data)
                continue
            d = os.path.join(data, *parts)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            shutil.copy2(s, d)
    bcl = unity_versions.mono_bcl(ver)
    managed = os.path.join(data, "Managed")
    swapped = []
    if bcl:
        for f in sorted(os.listdir(managed)):
            w = os.path.join(bcl, f)
            if f.lower().endswith(".dll") and not f.startswith("UnityEngine") and os.path.exists(w):
                shutil.copy2(w, os.path.join(managed, f))
                swapped.append(f)
        print("BCL do perfil Windows (%s) no lugar da do Android: %s" % (os.path.basename(bcl), ", ".join(swapped)))
        added, missing = resolve_references(managed, bcl)
        if added:
            print("referências resolvidas pela BCL Windows (como o build da Unity faz): %s" % ", ".join(added))
        for r, users in sorted(missing.items()):
            print("[AVISO] referência sem assembly: %s (usada por %s)" % (r, ", ".join(users[:4])))
    else:
        print("[AVISO] BCL Windows de %s não instalada (dur.bat unity install %s --mono): mantida a do APK" % (ver, ver))
    groups = {}
    for root, _, fs in os.walk(data):
        for f in fs:
            m = re.fullmatch(r"(.+)\.split\d+", f)
            if m:
                groups.setdefault(os.path.join(root, m.group(1)), []).append(os.path.join(root, f))
    for target, parts in groups.items():
        unity_data.join_splits(parts, target, replace_existing=True)
        for p in parts:
            os.remove(p)
    files = [os.path.join(r, f) for r, _, fs in os.walk(data) for f in fs
             if f != "unity default resources" and os.sep + "Managed" + os.sep not in os.path.join(r, f) + os.sep
             and os.sep + "Mono" not in r]
    unity_data.retarget(files, 19)
    sa_src = os.path.join(g, "apk", "assets")
    for root, _, fs in os.walk(sa_src):
        rel = os.path.relpath(root, sa_src)
        if rel.split(os.sep)[0] == "bin":
            continue
        for f in fs:
            s, d = os.path.join(root, f), os.path.join(data, "StreamingAssets", rel, f)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            with open(s, "rb") as h:
                bundle = h.read(8) == b"UnityFS\0"
            if not (bundle and unity_data.retarget_bundle(s, d, 19) > 0):
                shutil.copy2(s, d)
    with open(os.path.join(run, "Jogar - janela.bat"), "w") as f:
        f.write('@echo off\r\ncd /d "%%~dp0"\r\nstart "" "%s.exe" -screen-fullscreen 0 -logFile Player.log\r\n' % game)
    print("player Windows Mono %s: %s" % (ver, os.path.basename(var)))
    print("módulos da engine mantidos na versão Windows: %d" % len(kept_engine))
    print("pasta do jogo pronta:", os.path.join(run, game + ".exe"))


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == "analyze":
        rep = analyze(a[1])
        if "--json" in a:
            json.dump(rep, open(a[a.index("--json") + 1], "w", encoding="utf-8"), indent=1, ensure_ascii=False)
        _print(rep)
    elif len(a) >= 3 and a[0] == "setup":
        setup(a[1], a[2])
    elif len(a) >= 2 and a[0] == "dados":
        dados(a[1], a[a.index("--variacao") + 1] if "--variacao" in a else None)
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
