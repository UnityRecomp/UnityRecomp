"""Unity Version Manager of UnityRecomp.

  list                         installed, cached and tested versions; profiles
  list --remote PREFIX         official releases matching PREFIX (e.g. 2018.4)
  install VER [--android] [--mono] [--no-player]
                               editor libil2cpp sources + Windows player(s) of VER,
                               from Unity's official channels (release service +
                               download.unity3d.com), on demand, cached, MD5-checked
  info VER                     release record (changeset, modules, sizes, integrity)

Sources: the Unity release service (services.api.unity.com/unity/editor/release/v1/
releases) gives, for each version, the changeset and the URL, size and MD5 of the
editor and of each target module. Versions it does not list (very old releases)
fall back to the changeset found in the game and the same CDN layout. Installers
are NSIS archives read by tools/nsis_extract.py: nothing is executed. Only the
parts the recompiler uses are extracted:

  editor_data/il2cpp/{libil2cpp,external}     IL2CPP runtime sources (IL2CPP games)
  windowsstandalonesupport/Variations/win64_*  Windows players (IL2CPP module, and
                                               the Mono player of the editor installer)
  androidplayer/...                           (--android) the Android player with its
                                               symbol files, reference for matching

unity/<VER>/install.json records what was installed, from where, sizes and hashes.
A version is never reported as supported because it was downloaded: the support
level comes from the test results in reports/tests/ (unity_tests.py).
"""
import base64, hashlib, json, os, re, shutil, sys, time, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
UNITY = os.path.join(ROOT, "unity")
CATALOG = os.path.join(UNITY, "_catalog")
DOWNLOADS = os.path.join(ROOT, "downloads", "unity")
API = "https://services.api.unity.com/unity/editor/release/v1/releases"
CDN = "https://download.unity3d.com/download_unity/"
UA = {"User-Agent": "UnityRecomp-version-manager"}

VERSION_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)([abfpx])(\d+)$")


def parse_version(v):
    m = VERSION_RE.match(v or "")
    if not m:
        return None
    a, b, c, kind, n = m.groups()
    return int(a), int(b), int(c), "abfpx".index(kind) if kind != "x" else 1, int(n)


# ---- profiles ----------------------------------------------------------------------
# One profile per engine generation. They describe what differs for the recompiler;
# the pipeline asks the profile instead of comparing version strings. Unknown future
# versions (6000.7, 7.x) take the newest profile of their family and are flagged
# "extrapolated" until their sources and a test project confirm it.

PROFILES = [
    dict(id="unity3", match=r"3\.", backends=["Mono"], metadata=[], windows_player="mono (editor 3.x)",
         graphics="GLES1/2 -> D3D9/OpenGL no player Windows", abis=["armeabi-v7a"],
         notes="Unity 3.x: dados mainData/sharedassets (SerializedFile 9); só Mono; player Windows 32 bits"),
    dict(id="unity4", match=r"4\.", backends=["Mono"], metadata=[], windows_player="mono (editor 4.x)",
         graphics="GLES2/3", abis=["armeabi-v7a", "x86"],
         notes="Unity 4.x: Mono; IL2CPP só no iOS a partir de 4.6.1"),
    dict(id="unity5", match=r"5\.", backends=["Mono", "IL2CPP"], metadata=[16, 19, 20, 21, 22, 23],
         windows_player="mono (editor) / il2cpp a partir de 5.? via módulo", graphics="GLES2/3",
         abis=["armeabi-v7a", "x86"], notes="Unity 5: IL2CPP Android experimental desde 5.x; sem ARM64"),
    dict(id="2017", match=r"2017\.", backends=["Mono", "IL2CPP"], metadata=[23, 24], windows_player="mono/il2cpp",
         graphics="GLES2/3", abis=["armeabi-v7a", "x86"], notes="2017: sem ARM64 (chega na 2018.1)"),
    dict(id="2018", match=r"2018\.", backends=["Mono", "IL2CPP"], metadata=[23, 24], windows_player="il2cpp (módulo)",
         graphics="GLES2/3, Vulkan", abis=["armeabi-v7a", "arm64-v8a", "x86"], invoker_args=4, baselib=False,
         codegen_registration="s_Il2CppCodegenRegistration (RegisterRuntimeInitializeAndCleanup)",
         notes="2018.3/2018.4: metadata v24 com cabeçalho de 33 tabelas (rgctxEntries) e CodeRegistration com methodPointers"),
    dict(id="2019", match=r"2019\.", backends=["Mono", "IL2CPP"], metadata=[24], windows_player="il2cpp (módulo)",
         graphics="GLES3, Vulkan", abis=["armeabi-v7a", "arm64-v8a"], invoker_args=4, baselib=False,
         codegen_registration="s_Il2CppCodegenRegistration", notes="2019.x: CodeGenModules por assembly"),
    dict(id="2020", match=r"2020\.", backends=["Mono", "IL2CPP"], metadata=[24, 27], windows_player="il2cpp (módulo)",
         graphics="GLES3, Vulkan", abis=["armeabi-v7a", "arm64-v8a"], invoker_args=4, baselib=True,
         notes="2020.2+: metadata v27 (metadataUsages viram inicialização preguiçosa), baselib"),
    dict(id="2021", match=r"2021\.", backends=["Mono", "IL2CPP"], metadata=[29, 31], windows_player="il2cpp (módulo)",
         graphics="GLES3, Vulkan", abis=["armeabi-v7a", "arm64-v8a"], invoker_args=5, baselib=True,
         codegen_registration="g_CodegenRegistration", notes="2021.3.56f2 validada (Suspects)"),
    dict(id="2022", match=r"2022\.", backends=["Mono", "IL2CPP"], metadata=[29, 31], windows_player="il2cpp (módulo)",
         graphics="GLES3, Vulkan", abis=["armeabi-v7a", "arm64-v8a"], invoker_args=5, baselib=True,
         codegen_registration="g_CodegenRegistration", notes="2022.3 validada (Temple Run, Heart Potion, UNO, Subway)"),
    dict(id="2023", match=r"2023\.", backends=["Mono", "IL2CPP"], metadata=[29, 31], windows_player="il2cpp (módulo)",
         graphics="GLES3, Vulkan", abis=["armeabi-v7a", "arm64-v8a"], invoker_args=5, baselib=True,
         notes="2023.1/2023.2 (tech stream)"),
    dict(id="unity6", match=r"6\d{3}\.", backends=["Mono", "IL2CPP"], metadata=[31, 39],
         windows_player="il2cpp (módulo), sem GLES no Windows", graphics="Vulkan, GLES3 (Android); D3D11/12/Vulkan no Windows",
         abis=["arm64-v8a", "armeabi-v7a"], invoker_args=5, baselib=True,
         notes="6000.3+: cabeçalho de metadata em seções de 12 bytes; 6000.5/6000.6: v107/v108 a confirmar com fontes"),
    dict(id="future", match=r"(?:[7-9]|\d{2})\.|6\d{3}\.(?:[7-9]|\d{2})\.", backends=["IL2CPP", "Mono"], metadata=[],
         windows_player="?", graphics="?", abis=["arm64-v8a"], extrapolated=True,
         notes="versão posterior às conhecidas: herda o perfil unity6 até fontes e teste confirmarem"),
]


def profile_for(version):
    v = version or ""
    hit = None
    for p in PROFILES:
        if re.match(p["match"], v):
            hit = p
    if hit and hit["id"] == "future":
        base = dict(next(p for p in PROFILES if p["id"] == "unity6"))
        base.update(id="future(unity6)", extrapolated=True, notes=hit["notes"])
        return base
    return hit


# ---- official catalog --------------------------------------------------------------

def _get_json(url, timeout=60):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.load(r)


def release(version, refresh=False):
    """Official release record (cached), or None when the service does not know it."""
    os.makedirs(CATALOG, exist_ok=True)
    cache = os.path.join(CATALOG, version + ".json")
    if os.path.exists(cache) and not refresh:
        d = json.load(open(cache, encoding="utf-8"))
        return d or None
    try:
        d = _get_json(API + "?" + urllib.parse.urlencode({"version": version, "limit": 5}))
    except Exception as ex:
        print("  serviço de releases indisponível (%s); usando só o CDN" % ex)
        return None
    hit = next((x for x in d.get("results", []) if x.get("version") == version), None)
    json.dump(hit or {}, open(cache, "w", encoding="utf-8"), indent=1)
    return hit


def search(prefix, limit=100):
    out, offset = [], 0
    while True:
        d = _get_json(API + "?" + urllib.parse.urlencode({"version": prefix, "limit": 25, "offset": offset}))
        out += [x["version"] for x in d.get("results", [])]
        offset += 25
        if offset >= d.get("total", 0) or len(out) >= limit:
            return out


def windows_components(rel, version, changeset=None):
    """{component: (url, size, md5_b64 or None)} for the Windows editor installers."""
    comps = {}
    if rel:
        # the x64 editor (the service also lists WINDOWS/ARM64 since Unity 6, and older
        # entries carry no architecture field)
        wins = [d for d in rel.get("downloads", []) if d.get("platform") == "WINDOWS"]
        win = next((d for d in wins if d.get("architecture") in ("X86_64", None)), None)
        if win:
            comps["editor"] = (win["url"], win.get("downloadSize", {}).get("value"), _md5(win.get("integrity")))
            for m in win.get("modules", []):
                if m["id"] in ("windows-il2cpp", "android", "windows-mono"):
                    comps[m["id"]] = (m["url"], m.get("downloadSize", {}).get("value"), _md5(m.get("integrity")))
        changeset = rel.get("shortRevision") or changeset
    if "editor" not in comps and int(version.split(".")[0]) < 5:
        # Unity 3.x/4.x: one 32-bit installer per version (editor + standalone players) in the
        # official archive, named by the version without the release suffix; no MD5 published
        short = re.match(r"(\d+\.\d+\.\d+)", version).group(1)
        comps["editor"] = (CDN + "UnitySetup-%s.exe" % short, None, None)
        return comps, changeset
    if changeset and "editor" not in comps:  # not in the service: same official CDN layout
        base = CDN + changeset
        comps["editor"] = (base + "/Windows64EditorInstaller/UnitySetup64-%s.exe" % version, None, None)
        comps["windows-il2cpp"] = (base + "/TargetSupportInstaller/UnitySetup-Windows-IL2CPP-Support-for-Editor-%s.exe"
                                   % version, None, None)
        comps["android"] = (base + "/TargetSupportInstaller/UnitySetup-Android-Support-for-Editor-%s.exe" % version, None, None)
    return comps, changeset


def _md5(integrity):
    if integrity and integrity.startswith("md5-"):
        return integrity[4:]
    return None


def download(url, dest, size=None, md5_b64=None):
    """Resumable download. The official MD5 is the integrity check; the size the
    release service lists is rounded, so only the server's Content-Length is binding."""
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    if os.path.exists(dest):
        if md5_b64 and not os.path.exists(dest + ".md5ok"):
            _verify(dest, md5_b64)
        return dest
    part = dest + ".part"
    have = os.path.getsize(part) if os.path.exists(part) else 0
    req = urllib.request.Request(url, headers=dict(UA, **({"Range": "bytes=%d-" % have} if have else {})))
    print("  baixando %s%s" % (url, " (retomando em %d MB)" % (have >> 20) if have else ""), flush=True)
    t0, last, expected = time.time(), 0, None
    try:
        r = urllib.request.urlopen(req, timeout=120)
    except urllib.error.HTTPError as e:
        if e.code == 416 and have:  # the partial file is already complete
            r = None
        else:
            raise
    if r is not None:
        with r:
            if have and r.status != 206:
                have = 0
            cl = r.headers.get("Content-Length")
            expected = int(cl) + have if cl else None
            with open(part, "ab" if have else "wb") as o:
                done = have
                while True:
                    chunk = r.read(1 << 20)
                    if not chunk:
                        break
                    o.write(chunk)
                    done += len(chunk)
                    if time.time() - last > 15:
                        last = time.time()
                        print("    %d / %s MB (%.1f MB/s)" % (done >> 20, (expected >> 20) if expected else "?",
                                                           (done - have) / 1e6 / max(1e-3, time.time() - t0)), flush=True)
    got = os.path.getsize(part)
    if expected and got != expected:
        raise SystemExit("download incompleto de %s: %d de %d bytes (rode de novo para retomar)" % (dest, got, expected))
    if size and abs(got - size) > max(1 << 20, size // 100):
        print("    [AVISO] tamanho %d difere do listado pelo serviço (%d)" % (got, size))
    os.replace(part, dest)
    if md5_b64:
        _verify(dest, md5_b64)
    else:
        print("    [AVISO] o serviço não publica MD5 para este arquivo: só SHA-256 local registrado")
    return dest


def _verify(path, md5_b64):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 22), b""):
            h.update(b)
    got = base64.b64encode(h.digest()).decode()
    if got != md5_b64:
        os.replace(path, path + ".corrompido")
        raise SystemExit("MD5 não confere em %s (oficial %s, baixado %s): arquivo descartado" % (path, md5_b64, got))
    open(path + ".md5ok", "w").write(got)
    print("    integridade conferida (MD5 oficial)")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 22), b""):
            h.update(b)
    return h.hexdigest()


# ---- extraction --------------------------------------------------------------------

def extract(installer, dest, only, strip_to=None):
    """Extracts installer files whose path contains one of `only`. strip_to: keep the
    path from that component on (e.g. 'il2cpp' -> dest/il2cpp/libil2cpp/...)."""
    import nsis_extract
    inst = nsis_extract.Installer(installer)
    seen, items = set(), []
    for name, off in inst.files():
        low = name.lower().replace("/", "\\")
        if not any(s.lower() in low for s in only) or name in seen:
            continue
        seen.add(name)
        rel = name.replace("/", "\\")
        if strip_to:
            i = low.find("\\" + strip_to.lower() + "\\")
            if i >= 0:
                rel = rel[i + 1:]
        items.append((off, nsis_extract.safe_join(dest, rel)))
    inst.export(items)  # solid installers (Unity 6 x64) are read once, in order
    return len(items)


def _legacy_mono_player(version):
    """True when the Windows Mono player of `version` embeds the legacy Mono 2.x runtime
    (Data/Mono/mono.dll, Unity <= 2017 with the .NET 3.5 runtime) instead of MonoBleedingEdge."""
    var = os.path.join(UNITY, version, "windowsstandalonesupport", "Variations")
    for v in (os.listdir(var) if os.path.isdir(var) else []):
        if "mono" in v and _is_player(os.path.join(var, v)):
            return (os.path.exists(os.path.join(var, v, "Data", "Mono", "mono.dll"))
                    and not os.path.isdir(os.path.join(var, v, "MonoBleedingEdge")))
    return False


LEGACY_PLAYER_DIRS = {"windows64standaloneplayer": "win64_nondevelopment_mono",
                      "windowsstandaloneplayer": "win32_nondevelopment_mono",
                      "windowsdevelopmentstandaloneplayer": "win32_development_mono"}


def _legacy_players(installer, out):
    """Unity 3.x/4.x installers keep each Windows player in a top folder; lay them out as
    the Variations of later versions (Managed\\ goes to Data\\Managed\\, where Unity 5+ has it)."""
    total = 0
    var = os.path.join(out, "windowsstandalonesupport", "Variations")
    for src, name in LEGACY_PLAYER_DIRS.items():
        tmp = os.path.join(out, "_legacy_" + src)
        n = extract(installer, tmp, ["\\%s\\" % src], strip_to=src)
        if not n:
            continue
        root = os.path.join(tmp, src)
        dest = os.path.join(var, name)
        if os.path.isdir(dest):
            shutil.rmtree(dest)
        os.makedirs(var, exist_ok=True)
        shutil.move(root, dest)
        shutil.rmtree(tmp, ignore_errors=True)
        m = os.path.join(dest, "Managed")
        if os.path.isdir(m):
            os.makedirs(os.path.join(dest, "Data"), exist_ok=True)
            shutil.move(m, os.path.join(dest, "Data", "Managed"))
        total += n
    return total


def mono_bcl(version):
    """Folder with the Windows Mono class libraries matching the runtime of the Windows
    Mono player of `version` (None if not installed): legacy Mono -> Mono/lib/mono/2.0;
    MonoBleedingEdge -> unityjit-win32 (per-platform split), unityjit, 4.5."""
    if _legacy_mono_player(version):
        cands = [os.path.join(UNITY, version, "editor_data", "Mono", "lib", "mono", "2.0")]
    else:
        base = os.path.join(UNITY, version, "editor_data", "MonoBleedingEdge", "lib", "mono")
        cands = [os.path.join(base, p) for p in ("unityjit-win32", "unityjit", "4.5")]
    for p in cands:
        if os.path.exists(os.path.join(p, "mscorlib.dll")):
            return p
    return None


def _is_player(d):
    """A usable player variation has its executable (WindowsPlayer.exe; player_win.exe before
    Unity 5) - module installers also ship variation folders holding only a file or two."""
    return any(os.path.exists(os.path.join(d, x)) for x in ("WindowsPlayer.exe", "player_win.exe"))


def installed(version):
    d = os.path.join(UNITY, version)
    il2cpp = os.path.join(d, "editor_data", "il2cpp", "libil2cpp")
    var = os.path.join(d, "windowsstandalonesupport", "Variations")
    variations = sorted(os.listdir(var)) if os.path.isdir(var) else []
    info = {}
    p = os.path.join(d, "install.json")
    if os.path.exists(p):
        info = json.load(open(p, encoding="utf-8"))
    return {"dir": d, "il2cpp_sources": os.path.isdir(il2cpp),
            "players": [v for v in variations if v.startswith("win") and _is_player(os.path.join(var, v))],
            "incomplete_players": [v for v in variations if v.startswith("win") and not _is_player(os.path.join(var, v))],
            "android": os.path.isdir(os.path.join(d, "androidplayer")), "manifest": info}


def install(version, android=False, mono=False, player=True, changeset=None):
    if not parse_version(version):
        raise SystemExit("versão inválida: %s (ex.: 2018.4.12f1)" % version)
    rel = release(version)
    comps, cs = windows_components(rel, version, changeset)
    if not comps:
        raise SystemExit("versão %s não encontrada no serviço oficial e sem changeset conhecido "
                         "(passe --changeset XXXXXXXXXXXX lido do jogo)" % version)
    out = os.path.join(UNITY, version)
    os.makedirs(out, exist_ok=True)
    man_p = os.path.join(out, "install.json")
    man = json.load(open(man_p, encoding="utf-8")) if os.path.exists(man_p) else {}
    man.update(version=version, changeset=cs, source="Unity release service + download.unity3d.com"
               if rel else "download.unity3d.com (changeset do jogo)", components=man.get("components", {}))
    st = installed(version)
    dl = os.path.join(DOWNLOADS, version)
    prof = profile_for(version) or {}
    want_il2cpp = "IL2CPP" in prof.get("backends", ["IL2CPP"])

    def fetch(cid):
        url, size, md5 = comps[cid]
        path = download(url, os.path.join(dl, os.path.basename(urllib.parse.urlparse(url).path)), size, md5)
        return path, {"url": url, "size": os.path.getsize(path), "md5_official": md5,
                      "md5_checked": bool(md5), "sha256": sha256(path)}

    if want_il2cpp and not st["il2cpp_sources"]:
        path, rec = fetch("editor")
        n = extract(path, os.path.join(out, "editor_data"), ["\\il2cpp\\libil2cpp\\", "\\il2cpp\\external\\"], strip_to="il2cpp")
        rec.update(extracted=n, what="editor_data/il2cpp (libil2cpp + external)")
        man["components"]["il2cpp_sources"] = rec
        print("  fontes libil2cpp: %d arquivos" % n)
        if not n:
            raise SystemExit("o instalador do editor %s não tem fontes il2cpp (versão anterior ao IL2CPP?)" % version)
    if mono and (not any("mono" in p for p in st["players"]) or not mono_bcl(version)):
        path, rec = fetch("editor")
        n = 0
        if not any("mono" in p for p in st["players"]):
            vs = "\\windowsstandalonesupport\\Variations\\"
            n = extract(path, os.path.join(out, "windowsstandalonesupport"),
                        [vs + x for x in ("win64_nondevelopment_mono", "win64_development_mono", "win32_nondevelopment_mono",
                                          "win64_player_nondevelopment_mono", "win64_player_development_mono",
                                          "win32_player_nondevelopment_mono")], strip_to="Variations")
            if n:
                _fix_variations_root(out)
            if not n:  # Unity 3.x/4.x: \windows64standaloneplayer\ (player_win.exe, Data\Mono, Managed\)
                n = _legacy_players(path, out)
            print("  player Windows Mono: %d arquivos" % n)
            if not n:
                raise SystemExit("o instalador %s não trouxe nenhum player Windows Mono reconhecível"
                                 % os.path.basename(path))
        # the class libraries a Windows Mono build ships in <game>_Data/Managed (the player does
        # not carry them): unityjit-win32 since the per-platform split, unityjit / 4.5 before
        nb = extract(path, os.path.join(out, "editor_data"),
                     ["\\MonoBleedingEdge\\lib\\mono\\unityjit-win32\\", "\\MonoBleedingEdge\\lib\\mono\\unityjit\\",
                      "\\MonoBleedingEdge\\lib\\mono\\4.5\\"], strip_to="MonoBleedingEdge")
        if _legacy_mono_player(version):  # legacy runtime: its own 2.0 profile
            nb += extract(path, os.path.join(out, "editor_data"), ["\\Mono\\lib\\mono\\2.0\\"], strip_to="Mono")
        print("  bibliotecas de classe Mono (BCL): %d arquivos" % nb)
        if not mono_bcl(version):
            raise SystemExit("a BCL Windows do Mono de %s não foi encontrada no instalador" % version)
        rec.update(extracted=n, extracted_bcl=nb, what="player Windows Mono + BCL (instalador do editor)")
        man["components"]["windows_mono_player"] = rec
    if player and want_il2cpp and not any("il2cpp" in p for p in installed(version)["players"]):
        if "windows-il2cpp" not in comps:
            print("  [AVISO] %s não tem módulo Windows IL2CPP no serviço oficial" % version)
        else:
            path, rec = fetch("windows-il2cpp")
            n = extract(path, os.path.join(out, "windowsstandalonesupport"), ["Variations\\win64_", "Variations\\win32_"])
            rec.update(extracted=n, what="players Windows IL2CPP (win64/win32)")
            man["components"]["windows_il2cpp_player"] = rec
            print("  player Windows IL2CPP: %d arquivos" % n)
    if android and not st["android"]:
        if "android" not in comps:
            print("  [AVISO] sem módulo Android para %s" % version)
        else:
            path, rec = fetch("android")
            n = extract(path, os.path.join(out, "androidplayer"), ["\\Variations\\il2cpp\\", "\\Variations\\mono\\",
                                                                 "\\Symbols\\", "\\Libs\\"], strip_to="Variations")
            rec.update(extracted=n, what="player Android (bibliotecas e símbolos)")
            man["components"]["android_player"] = rec
            print("  player Android: %d arquivos" % n)
    man["installed_at"] = time.strftime("%Y-%m-%d %H:%M:%S")
    json.dump(man, open(man_p, "w", encoding="utf-8"), indent=1)
    st = installed(version)
    print("Unity %s (%s) em %s: fontes il2cpp=%s, players=%s" % (version, cs, out, st["il2cpp_sources"], st["players"]))
    if want_il2cpp and st["il2cpp_sources"]:
        try:
            import il2cpp_layouts
            lay = il2cpp_layouts.from_sources(os.path.join(out, "editor_data", "il2cpp"))
            il2cpp_layouts.save(lay, os.path.join(out, "metadata_layout.json"))
            print("  layout da metadata derivado das fontes: v%s, %d tabelas no cabeçalho" % (lay.get("version"), len(lay["header"])))
        except Exception as ex:
            print("  [AVISO] layout da metadata não derivado: %s" % ex)
    return st


def _fix_variations_root(out):
    """Mono variations extracted with strip_to land in windowsstandalonesupport/Variations/..."""
    pass


# ---- status ------------------------------------------------------------------------

def test_status():
    p = os.path.join(ROOT, "reports", "tests", "unity_tests.json")
    if not os.path.exists(p):
        return {}
    return json.load(open(p, encoding="utf-8")).get("versions", {})


def inventory_versions():
    p = os.path.join(ROOT, "reports", "unity_inventory.json")
    if not os.path.exists(p):
        return {}
    out = {}
    for a in json.load(open(p, encoding="utf-8")).get("apps", []):
        if a.get("unity_version"):
            out.setdefault(a["unity_version"], []).append(a.get("app_name"))
    return out


def cmd_list(remote=None):
    if remote:
        for v in search(remote):
            print(v)
        return
    tests = test_status()
    inv = inventory_versions()
    vers = set(v for v in os.listdir(UNITY) if parse_version(v)) if os.path.isdir(UNITY) else set()
    vers |= set(inv) | set(tests)
    print("%-13s %-9s %-7s %-34s %-20s %s" % ("versão", "perfil", "fontes", "players Windows", "testes", "apps analisados"))
    for v in sorted(vers, key=lambda x: parse_version(x) or (0,)):
        st = installed(v) if os.path.isdir(os.path.join(UNITY, v)) else {"il2cpp_sources": False, "players": []}
        t = tests.get(v, {})
        tsum = t.get("summary", "não testada")
        pr = profile_for(v)
        print("%-13s %-9s %-7s %-34s %-20s %s" % (v, pr["id"] if pr else "?", "sim" if st["il2cpp_sources"] else "-",
              ",".join(p.replace("win64_", "").replace("nondevelopment", "nd").replace("development", "dev")
                       for p in st["players"])[:34] or "-", tsum[:20], ", ".join(inv.get(v, []))[:60]))
    print("\nPerfis: " + ", ".join(p["id"] for p in PROFILES))
    print("Suporte só é declarado pelos testes (dur.bat unity test VERSAO); download não conta.")


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    a = sys.argv[1:]
    if not a or a[0] == "list":
        cmd_list(a[a.index("--remote") + 1] if "--remote" in a else None)
    elif a[0] == "install" and len(a) > 1:
        cs = a[a.index("--changeset") + 1] if "--changeset" in a else None
        install(a[1], android="--android" in a, mono="--mono" in a, player="--no-player" not in a, changeset=cs)
    elif a[0] == "info" and len(a) > 1:
        rel = release(a[1], refresh="--refresh" in a)
        comps, cs = windows_components(rel, a[1])
        print(json.dumps({"version": a[1], "changeset": cs, "profile": (profile_for(a[1]) or {}).get("id"),
                          "components": comps, "installed": installed(a[1])}, indent=1, ensure_ascii=False))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
