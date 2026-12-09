"""Game setup steps of the UnityRecomp pipeline (see dur.py):

  novo GAME ARQUIVO   copies and unpacks an APK / XAPK / APKS / folder into jogos/GAME/apk,
                      checks it can be handled, detects Unity version and changeset
  unity GAME          downloads (official Unity CDN) and extracts the editor's il2cpp
                      sources and the Windows IL2CPP player of that exact version
  localizar GAME      finds the IL2CPP registration tables; writes pipeline.json and
                      game_config.cpp
  dados GAME          lays out run/GAME: official Windows player, our GameAssembly.dll,
                      the ARM64 libil2cpp.so (as data) and the Android data converted
                      (bundle unpacked, build target 13 -> 19) -- copies only
"""
import json, os, re, shutil, struct, subprocess, sys, urllib.request, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)


def gdir(game):
    return os.path.join(ROOT, "jogos", game)


# ---- novo ----------------------------------------------------------------------

def _safe_extract(zf, dest, only=None):
    for info in zf.infolist():
        name = info.filename.replace("\\", "/")
        parts = [p for p in name.split("/") if p not in ("", ".")]
        if not parts or ".." in parts or ":" in parts[0]:
            continue
        if only and not only(name):
            continue
        target = os.path.join(dest, *parts)
        if info.is_dir():
            os.makedirs(target, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with zf.open(info) as src, open(target, "wb") as out:
            shutil.copyfileobj(src, out)


def novo(game, source):
    g = gdir(game)
    apk = os.path.join(g, "apk")
    os.makedirs(apk, exist_ok=True)
    wanted = lambda n: n.startswith(("lib/arm64-v8a/", "assets/")) or n == "AndroidManifest.xml"
    if os.path.isdir(source):
        for sub in ("lib/arm64-v8a", "assets"):
            s = os.path.join(source, sub)
            if os.path.isdir(s):
                shutil.copytree(s, os.path.join(apk, sub), dirs_exist_ok=True)
    else:
        with zipfile.ZipFile(source) as z:
            inner = [n for n in z.namelist() if n.lower().endswith(".apk")]
            if inner:  # XAPK / APKS: merge every split
                for n in inner:
                    tmp = os.path.join(g, "_split.apk")
                    with z.open(n) as s, open(tmp, "wb") as o:
                        shutil.copyfileobj(s, o)
                    with zipfile.ZipFile(tmp) as zi:
                        _safe_extract(zi, apk, wanted)
                    os.remove(tmp)
            else:
                _safe_extract(z, apk, wanted)
    with open(os.path.join(g, "origem.txt"), "w", encoding="utf-8") as f:
        f.write(os.path.abspath(source) + "\n")
    return verificar(game)


def verificar(game):
    g = gdir(game)
    apk = os.path.join(g, "apk")
    lib = os.path.join(apk, "lib", "arm64-v8a")
    problems, info = [], {}
    so = os.path.join(lib, "libil2cpp.so")
    unity = os.path.join(lib, "libunity.so")
    if not os.path.exists(so):
        problems.append("sem lib/arm64-v8a/libil2cpp.so: não é Unity IL2CPP ARM64 (Mono, ARM32 só, ou outra engine)")
    if os.path.exists(unity):
        data = open(unity, "rb").read()
        # engines built from source carry the changeset "(0)" (dur.bat unity detect)
        m = re.search(rb"(\d{4}\.\d+\.\d+[abfp]\d+) \(([0-9a-f]{12}|0)\)", data)
        if m:
            info["unity"], info["changeset"] = m.group(1).decode(), m.group(2).decode()
            if info["changeset"] == "0":
                info["changeset"] = None
                info["engine_personalizado"] = True
    meta = os.path.join(apk, "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    if os.path.exists(meta):
        sanity, ver = struct.unpack("<Ii", open(meta, "rb").read(8))
        info["metadata"] = ver if sanity == 0xFAB11BAF else "cifrada/desconhecida"
        if sanity != 0xFAB11BAF:
            problems.append("global-metadata.dat não tem a assinatura IL2CPP (protegida ou cifrada)")
    else:
        problems.append("global-metadata.dat não encontrado (pode estar num pacote de assets não incluído)")
    if os.path.exists(so):
        from elftools.elf.elffile import ELFFile
        with open(so, "rb") as f:
            e = ELFFile(f)
            secs = {s.name for s in e.iter_sections()}
        info["secao_il2cpp"] = "il2cpp" in secs
        if "il2cpp" not in secs:
            problems.append("libil2cpp.so sem seção 'il2cpp' (versão de Unity ainda não suportada pela fronteira automática)")
    extras = sorted(f for f in os.listdir(lib) if f.endswith(".so") and f not in ("libil2cpp.so", "libunity.so", "libmain.so")) \
        if os.path.isdir(lib) else []
    info["libs_nativas_extras"] = extras
    from il2cpp_versions import LAYOUTS, source_layout
    avisos = []
    if isinstance(info.get("metadata"), int):
        d = source_layout(info.get("unity"))
        if d is not None:
            if d["problems"]:
                problems.append("layout das fontes da Unity %s incompleto: %s" % (info["unity"], "; ".join(d["problems"])))
            elif d["version"] != info["metadata"]:
                problems.append("metadata v%s, mas as fontes da Unity %s aceitam v%s" % (info["metadata"], info["unity"], d["version"]))
        elif info["metadata"] not in LAYOUTS:
            # the layout comes from that editor's sources, installed by `dur.bat unity JOGO`
            avisos.append("metadata v%s: o layout virá das fontes da Unity %s (dur.bat unity %s)"
                          % (info["metadata"], info.get("unity"), game))
    if info.get("unity"):
        open(os.path.join(g, "unity.txt"), "w").write(info["unity"])
    json.dump({"info": info, "problemas": problems}, open(os.path.join(g, "verificacao.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps(info, ensure_ascii=False))
    for p in problems:
        print("  [BLOQUEIO]", p)
    for x in avisos:
        print("  [AVISO]", x)
    for x in extras:
        print("  [AVISO] biblioteca nativa extra (precisa de equivalente no Windows ou tradução):", x)
    return not problems


# ---- unity ---------------------------------------------------------------------

def _download(url, dest):
    if os.path.exists(dest) and os.path.getsize(dest) > 0:
        return
    print("baixando", url)
    tmp = dest + ".part"
    with urllib.request.urlopen(url) as r, open(tmp, "wb") as o:
        shutil.copyfileobj(r, o, 1 << 20)
    os.replace(tmp, dest)


def unity(game):
    """Editor il2cpp sources + Windows IL2CPP players of the game's exact Unity version, through
    the version manager (official release service, official MD5 checked)."""
    info = json.load(open(os.path.join(gdir(game), "verificacao.json"), encoding="utf-8"))["info"]
    ver, cs = info["unity"], info.get("changeset")
    import unity_versions
    st = unity_versions.installed(ver)
    if st["il2cpp_sources"] and any("il2cpp" in p for p in st["players"]):
        print("Unity", ver, "já instalada em", st["dir"])
        return
    unity_versions.install(ver, changeset=cs)


def _extract(nsis_extract, installer, dest, only):
    inst = nsis_extract.Installer(installer)
    n = 0
    seen = set()
    for name, off in inst.files():
        if not any(s.lower() in name.lower() for s in only) or name in seen:
            continue
        seen.add(name)
        target = nsis_extract.safe_join(dest, name)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(target, "wb") as f:
            f.write(inst.data(off))
        n += 1
    print("  extraídos %d arquivos de %s" % (n, os.path.basename(installer)))


# ---- localizar -------------------------------------------------------------------

def localizar(game):
    import capstone
    from il2cpp_metadata import RelocatedImage
    g = gdir(game)
    so = os.path.join(g, "apk", "lib", "arm64-v8a", "libil2cpp.so")
    img = RelocatedImage(so)
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    from elf_functions import functions as fde_functions
    found = []
    for f in fde_functions(img):
        if f["size"] > 64:
            continue
        regs = {}
        for a, s, mn, op in md.disasm_lite(img.read(f["addr"], f["size"]), f["addr"]):
            ops = [x.strip() for x in op.split(",")]
            if mn == "adrp":
                regs[ops[0]] = int(ops[1][1:], 16)
            elif mn == "add" and len(ops) == 3 and ops[1] in regs and ops[2].startswith("#"):
                regs[ops[0]] = regs[ops[1]] + int(ops[2][1:], 16)
            elif mn == "ldr" and len(ops) == 3 and ops[1].startswith("[") and ops[1][1:] in regs and ops[2].endswith("]"):
                slot = regs[ops[1][1:]] + int(ops[2][1:-1], 16)
                regs[ops[0]] = img.ptr(slot)  # GOT slot -> its RELATIVE target
            elif mn in ("b", "bl") and all(r in regs for r in ("x0", "x1", "x2")):
                found.append((f["addr"], regs["x0"], regs["x1"], regs["x2"]))
                break
    from il2cpp_versions import layout, metadata_version
    uf = os.path.join(g, "unity.txt")
    if os.path.exists(uf):  # the registration offsets come from that editor's sources
        os.environ["UNITYRECOMP_LAYOUT_UNITY"] = open(uf).read().strip()
    L = layout(metadata_version(os.path.join(g, "apk", "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")))
    best = None
    for fn, cr, mr, opt in found:
        try:
            if L["code"].get("modules"):
                nmod = img.u32(cr + L["code"]["modules"][0])
                ok_code = 0 < nmod < 5000
            else:  # 2018.x before codeGenModules: one array of method pointers
                nmeth = img.u32(cr + L["code"]["methods"][0])
                ok_code = 0 < nmeth < 5_000_000 and img.u64(cr + L["code"]["methods"][1]) != 0
            types = struct.unpack("<i", img.read(mr + 48, 4))[0]
        except Exception:
            continue
        if ok_code and 100 < types < 10_000_000:
            best = (fn, cr, mr, opt)
            break
    if not best:
        raise SystemExit("tabelas de registro do IL2CPP não encontradas")
    fn, cr, mr, opt = best
    lsda_types = {}
    lsda = os.path.join(g, "lsda.json")
    cfgp = os.path.join(g, "pipeline.json")
    cfg = json.load(open(cfgp)) if os.path.exists(cfgp) else {}
    cfg.update({"so": so.replace("\\", "/"), "apk_root": os.path.join(g, "apk").replace("\\", "/"),
                "code_registration": "%#x" % cr, "metadata_registration": "%#x" % mr,
                "codegen_options": "%#x" % opt, "registration_function": "%#x" % fn})
    if os.path.exists(lsda):
        types = json.load(open(lsda))["types"]
        cfg["wrapper_typeinfo"] = max(types, key=lambda k: types[k]) if types else "0"
        cfg["wrapper_typeinfo"] = "%#x" % int(cfg["wrapper_typeinfo"])
    json.dump(cfg, open(cfgp, "w"), indent=1)
    escrever_config(game)
    print("registro em %#x: CodeRegistration %#x, MetadataRegistration %#x, CodeGenOptions %#x" % best)


def escrever_config(game):
    g = gdir(game)
    cfg = json.load(open(os.path.join(g, "pipeline.json")))
    with open(os.path.join(g, "game_config.cpp"), "w") as f:
        f.write("// Generated by tools/dur_setup.py from pipeline.json\n#include \"game_config.h\"\n")
        f.write('const recomp::GameConfig recomp::g_game = { "%s", %s, %s, %s, %s };\n' % (
            game, cfg["code_registration"], cfg["metadata_registration"], cfg["codegen_options"],
            cfg.get("wrapper_typeinfo", "0")))


# ---- plugins nativos ---------------------------------------------------------------
# Android native plugins whose vendor publishes the Windows x86-64 build of the
# same version: (regex on the .so name, package URL, file in the package, where
# it goes in run/GAME, regex of the entry points the game's code names). The game's DllImport name stays the same; only the
# platform build changes, as with UnityPlayer.dll.
PLUGINS = [
    (r"libFirebaseCppApp-(\d+)_(\d+)_(\d+)\.so",
     "https://dl.google.com/games/registry/unity/com.google.firebase.app/com.google.firebase.app-{1}.{2}.{3}.tgz",
     "package/Firebase/Plugins/x86_64/FirebaseCppApp-{1}_{2}_{3}.dll",
     "{data}/Plugins/x86_64/FirebaseCppApp-{1}_{2}_{3}.dll",
     rb"Firebase_[A-Za-z]+_CSharp_[A-Za-z0-9_]+|SWIGRegister[A-Za-z0-9_]+"),
]


def _pe_exports(data):
    pe = struct.unpack_from("<I", data, 0x3c)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt = pe + 24
    sec = opt + struct.unpack_from("<H", data, pe + 20)[0]
    secs = [struct.unpack_from("<8sIIII", data, sec + 40 * i) for i in range(nsec)]

    def off(rva):
        for _, vs, va, rs, ro in secs:
            if va <= rva < va + max(vs, rs):
                return rva - va + ro
    e = off(struct.unpack_from("<I", data, opt + 112)[0])
    n, names = struct.unpack_from("<I", data, e + 24)[0], struct.unpack_from("<I", data, e + 32)[0]
    out = set()
    for i in range(n):
        o = off(struct.unpack_from("<I", data, off(names) + 4 * i)[0])
        out.add(data[o:data.index(b"\0", o)].decode("ascii", "replace"))
    return out


def plugins(game, data_dir):
    """Puts the official Windows builds of known native plugins in place and
    checks they export every entry point the game's code names."""
    import tarfile
    g = gdir(game)
    lib = os.path.join(g, "apk", "lib", "arm64-v8a")
    code = open(os.path.join(lib, "libil2cpp.so"), "rb").read()
    for f in sorted(os.listdir(lib)):
        for rx, url, member, dest, entries in PLUGINS:
            m = re.fullmatch(rx, f)
            if not m:
                continue
            fmt = lambda s: s.format(None, *m.groups(), data=data_dir)
            pkg = os.path.join(ROOT, "downloads", os.path.basename(fmt(url)))
            _download(fmt(url), pkg)
            with tarfile.open(pkg) as t:
                dll = t.extractfile(fmt(member)).read()
            target = fmt(dest)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target, "wb") as o:
                o.write(dll)
            exports = _pe_exports(dll)
            used = {x.decode() for x in re.findall(entries, code)}
            missing = sorted(used - exports)
            print("  plugin %s -> %s (%d exports%s)" % (f, os.path.relpath(target, ROOT), len(exports),
                  "" if not missing else "; FALTAM %d: %s" % (len(missing), " ".join(missing[:5]))))


def launchers(run, game):
    """Shortcuts for the player's screen options (Unity standalone command line).
    The player remembers the last mode in the registry; these set it each run.
    Alt+Enter also toggles full screen while playing."""
    modes = {"Jogar - tela cheia.bat": "-screen-fullscreen 1 -window-mode borderless",
             "Jogar - janela.bat": "-screen-fullscreen 0 -window-mode windowed -screen-width 1280 -screen-height 720"}
    for name, args in modes.items():
        with open(os.path.join(run, name), "w", encoding="ascii") as f:
            f.write('@echo off\r\ncd /d "%%~dp0"\r\nstart "" "%s.exe" %s\r\n' % (game, args))


# ---- dados -----------------------------------------------------------------------

def dados(game, variation=None):
    import unity_data
    g = gdir(game)
    ver = open(os.path.join(g, "unity.txt")).read().strip()
    vroot = os.path.join(ROOT, "unity", ver, "windowsstandalonesupport", "Variations")
    variation = variation or next(v for v in ("win64_nondevelopment_il2cpp", "win64_player_nondevelopment_il2cpp")
                                  if os.path.isdir(os.path.join(vroot, v)))
    var = os.path.join(vroot, variation)
    run = os.path.join(ROOT, "run", game)
    data = os.path.join(run, game + "_Data")
    os.makedirs(data, exist_ok=True)

    def copy(s, d):
        os.makedirs(os.path.dirname(d), exist_ok=True)
        shutil.copy2(s, d)

    copy(os.path.join(var, "WindowsPlayer.exe"), os.path.join(run, game + ".exe"))
    # the app's own launcher icon in the executable (tools/exe_icon.py; Pillow, so no -I)
    icon_apk = os.path.join(run, "java", "app.apk")
    if not os.path.isfile(icon_apk) and os.path.isfile(os.path.join(g, "origem.txt")):
        icon_apk = open(os.path.join(g, "origem.txt"), encoding="utf-8").read().strip()
    if icon_apk.lower().endswith(".apk") and os.path.isfile(icon_apk):
        r = subprocess.run([sys.executable, os.path.join(HERE, "exe_icon.py"), icon_apk, os.path.join(run, game + ".exe")])
        if r.returncode:
            print("  [AVISO] exe_icon falhou: o executável fica com o ícone padrão da Unity")
    for f in os.listdir(var):
        if (f.lower().endswith((".dll", ".pdb")) or f.startswith("UnityCrashHandler")) and not f.startswith("WindowsPlayer"):
            copy(os.path.join(var, f), os.path.join(run, f))
    copy(os.path.join(var, "Data", "Resources", "unity default resources"),
         os.path.join(data, "Resources", "unity default resources"))
    copy(os.path.join(g, "apk", "lib", "arm64-v8a", "libil2cpp.so"), os.path.join(run, "GameAssembly_arm64.so"))
    src = os.path.join(g, "apk", "assets", "bin", "Data")
    for root, _, files in os.walk(src):
        rel = os.path.relpath(root, src)
        for f in files:
            parts = os.path.normpath(os.path.join(rel, f)).split(os.sep)
            if parts[0] == "Managed":
                if parts[1] not in ("Metadata", "Resources", "etc", "mono"):
                    continue
                d = os.path.join(data, "il2cpp_data", *parts[1:])
            elif parts == ["unity default resources"]:
                continue  # Android's; the Windows player brings its own
            elif parts == ["data.unity3d"]:
                unity_data.unpack(os.path.join(root, f), data)
                continue
            else:
                d = os.path.join(data, *parts)
            copy(os.path.join(root, f), d)
    # Android splits big files (name.splitN); the Windows player wants them whole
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
    if groups:
        print("  juntados %d arquivos divididos (.splitN)" % len(groups))
    files = []
    for root, _, fs in os.walk(data):
        for f in fs:
            p = os.path.join(root, f)
            if os.path.basename(p) != "unity default resources" and "il2cpp_data" not in p:
                files.append(p)
    unity_data.retarget(files, 19)
    # engine forks that add fields to built-in classes (checked byte for byte)
    unity_data.resource_manager_compat(files)
    # PlayerSettings the Windows player reads differently (resolution dialog); needs UnityPy
    r = subprocess.run([sys.executable, os.path.join(HERE, "player_settings_compat.py"), data])
    if r.returncode:
        print("  [AVISO] player_settings_compat falhou: o player pode abrir o diálogo de configuração")
    # AnimationClips written without their empty m_MuscleClip (Garena fork), verified
    # against the official type tree before and after (tools/animation_clip_compat.py)
    r = subprocess.run([sys.executable, os.path.join(HERE, "animation_clip_compat.py"), data])
    if r.returncode:
        print("  [AVISO] animation_clip_compat falhou: arquivos com AnimationClip do fork serão rejeitados")
    # Android-only textures with mipmaps (ETC/ETC2) render as flat colours on the
    # desktop player: recompress them to BC1/BC3 (tools/texture_compat.py; needs
    # UnityPy, so it runs without -I to see the user site)
    r = subprocess.run([sys.executable, os.path.join(HERE, "texture_compat.py"), data])
    if r.returncode:
        print("  [AVISO] texture_compat falhou (pip install --user UnityPy?): texturas ETC com mipmaps "
              "vão aparecer como cores chapadas")
    # everything else under assets/ is the app's StreamingAssets (Addressables
    # catalogs and bundles, service configs); bundles get the Windows target too
    sa_src, sa = os.path.join(g, "apk", "assets"), os.path.join(data, "StreamingAssets")
    converted, catalogs = {}, []
    for root, _, fs in os.walk(sa_src):
        rel = os.path.relpath(root, sa_src)
        if rel.split(os.sep)[0] == "bin":
            continue
        for f in fs:
            s, d = os.path.join(root, f), os.path.join(sa, rel, f)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            with open(s, "rb") as h:
                is_bundle = h.read(8) == b"UnityFS\0"
            if is_bundle and unity_data.retarget_bundle(s, d, 19) > 0:
                converted[f] = (s, d)
            elif not is_bundle:
                shutil.copy2(s, d)
            if re.fullmatch(r"catalog(_.*)?\.json", f):
                catalogs.append((s, d))
            elif re.fullmatch(r"catalog(_.*)?\.bin", f) and converted:
                print("  [AVISO] catálogo binário do Addressables 2.x (%s): CRCs não atualizados" % f)
    print("  StreamingAssets copiados (%d bundles com build target convertido)" % len(converted))
    for s, d in catalogs:  # after every bundle is converted
        k = unity_data.addressables_catalog(s, d, converted)
        if k:
            print("  %s: CRC e tamanho de %d bundles convertidos (originais conferidos com o CRC do catálogo)"
                  % (os.path.relpath(d, sa), k))
    # gzip-wrapped bundles with a hash manifest (Free Fire's fileinfo): tools/gzip_bundle_compat.py
    if os.path.isdir(sa):
        subprocess.run([sys.executable, "-I", os.path.join(HERE, "gzip_bundle_compat.py"), sa,
                        "--backup", os.path.join(ROOT, "backups", game + "_streaming_pre")])
    plugins(game, data)
    launchers(run, game)
    build = os.path.join(ROOT, "build", game)
    for f in ("GameAssembly.dll", "GameAssembly.pdb"):
        if os.path.exists(os.path.join(build, f)):
            copy(os.path.join(build, f), os.path.join(run, f))
    print("pasta do jogo pronta:", os.path.join(run, game + ".exe"))
