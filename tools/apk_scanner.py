"""Universal scanner of Android packages (APK, XAPK, APKS, APKM) for Unity games.

Reads every package in a folder straight from its zip (nested splits included),
never extracts to disk and never runs anything. For each app it reports: name,
version, package, Unity version and changeset (with the evidence of each source),
scripting backend (Mono / IL2CPP), ABIs, IL2CPP metadata classification
(il2cpp_metadata_check.py), SerializedFile format of the data, native libraries
by category, Java SDKs found in the dex files, graphics and audio stack, OBB and
splits, and the technical blockers that follow from them.

usage: python -I apk_scanner.py FOLDER_OR_FILE [...] [--out reports] [--no-cache]
writes reports/unity_inventory.{json,csv,md}; results are cached per file
(size + mtime) in reports/.scan_cache.json.
"""
import csv, io, json, os, re, struct, sys, time, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import il2cpp_metadata_check as mcheck

PACKAGE_EXT = (".apk", ".xapk", ".apks", ".apkm")
SCANNER_VERSION = 5

UNITY_RE = re.compile(rb"((?:[3-9]|20[1-3]\d|[6-9]\d{3})\.\d{1,2}\.\d{1,2}[abfpx]\d{1,3})(?: \(([0-9a-f]{12}|0)\))?")

# native library -> (category, description). Category drives the blocker report.
LIBS = [
    (r"libunity\.so", "engine", "Unity engine"),
    (r"libil2cpp\.so", "engine", "IL2CPP: código C# compilado + runtime"),
    (r"libmain\.so", "engine", "Unity launcher"),
    (r"libmono\.so|libmonobdwgc-2\.0\.so|libmonosgen-2\.0\.so", "engine", "Mono runtime"),
    (r"lib_burst_generated\.so", "engine", "Burst: código C# compilado (precisa de tradução própria)"),
    (r"libAkSoundEngine\.so|libAkUnitySoundEngine\.so|libAkHarmonizer.*", "audio", "Wwise (Audiokinetic)"),
    (r"libfmod.*\.so", "audio", "FMOD"),
    (r"libcri_.*\.so", "audio", "CRIWARE"),
    (r"libFirebase.*\.so", "sdk", "Firebase C++ SDK"),
    (r"libcrashlytics.*\.so", "sdk", "Crashlytics (só Android)"),
    (r"libapplovin.*|libAppLovin.*", "ads", "AppLovin"),
    (r"libunityads.*", "ads", "Unity Ads"),
    (r"libswappy.*|libgame-activity.*", "android", "Android Game SDK"),
    (r"libandroidx\..*|libdatastore_shared_counter\.so", "android", "AndroidX (só Android)"),
    (r"libc\+\+_shared\.so", "runtime", "libc++ do NDK"),
    (r"libfreetype\.so|libharfbuzz\.so|libmp3lame\.so|libpng.*|libjpeg.*|libz\.so|libsqlite.*|libssl.*|libcrypto.*|libcurl.*",
     "opensource", "biblioteca de código aberto (há build Windows)"),
    (r"libxlua\.so|libtolua\.so|libslua\.so|liblua.*", "script", "Lua (xLua/toLua)"),
    (r"libanort\.so|libanogs\.so|libtersafe.*|libtprt\.so|libtpnsSecurity\.so|libpglarmor\.so|libnms\.so|libNetHTProtect\.so|"
     r"libsecsdk\.so|libjiagu.*|libDexHelper.*|libshell.*\.so|libsgmain.*|libmsaoaidsec\.so|libBugly.*|libapminsighta\.so|libGGP\.so|libgpdeku\.so",
     "protection", "proteção / anti-cheat / anti-tamper (não é contornada)"),
    (r"libjingle_peerconnection_so\.so|libagora.*|libff_voice_engine\.so|libyoume.*|libGME.*|libgmesdk.*", "voice",
     "voz / WebRTC"),
    (r"libvuplex.*|libwebview.*", "webview", "WebView nativo"),
]

DEX_SDKS = [
    ("Lcom/google/firebase/", "Firebase"), ("Lcom/google/android/gms/ads/", "Google Mobile Ads"),
    ("Lcom/google/android/ump/", "Google UMP (consentimento)"), ("Lcom/google/android/gms/games/", "Play Games"),
    ("Lcom/android/billingclient/", "Google Play Billing"), ("Lcom/android/vending/billing", "Billing legado (AIDL)"),
    ("Lcom/google/android/play/core/", "Play Core"), ("Lcom/google/android/play/", "Play (assetdelivery/integrity)"),
    ("Lcom/google/android/play/core/integrity", "Play Integrity"), ("Lcom/applovin/", "AppLovin"),
    ("Lcom/unity3d/ads/", "Unity Ads"), ("Lcom/unity3d/services/", "Unity Services"),
    ("Lcom/ironsource/", "ironSource"), ("Lcom/facebook/", "Facebook"), ("Lcom/adjust/", "Adjust"),
    ("Lcom/appsflyer/", "AppsFlyer"), ("Lcom/chartboost/", "Chartboost"), ("Lcom/vungle/", "Vungle"),
    ("Lcom/mbridge/", "Mintegral"), ("Lcom/bytedance/", "Pangle/ByteDance"), ("Lcom/inmobi/", "InMobi"),
    ("Lcom/tencent/", "Tencent"), ("Lcom/garena/", "Garena"), ("Lcom/onesignal/", "OneSignal"),
    ("Lcom/gameanalytics/", "GameAnalytics"), ("Lcom/flurry/", "Flurry"), ("Lcom/tapjoy/", "Tapjoy"),
    ("Lcom/heyzap/", "Heyzap"), ("Lcom/prime31/", "Prime31"), ("Lcom/amazon/", "Amazon"),
    ("Lio/agora/", "Agora"), ("Lcom/vuplex/", "Vuplex"), ("Lcom/tencent/mmkv/", "MMKV"),
    ("Lcom/google/ar/core/", "ARCore"), ("Lcom/unity3d/player/UnityPlayerActivity", "UnityPlayerActivity"),
    ("Lcom/unity3d/player/UnityPlayerNativeActivity", "UnityPlayerNativeActivity (Unity 4/5)"),
    ("Lcom/unity3d/player/UnityPlayerGameActivity", "UnityPlayerGameActivity (GameActivity)"),
    ("Lcom/google/androidgamesdk/", "Android Game SDK"),
]

ABIS = ("armeabi", "armeabi-v7a", "arm64-v8a", "x86", "x86_64", "mips")


class FolderInfo:
    def __init__(self, root, rel):
        self.root, self.filename = root, rel.replace(os.sep, "/")
        self.file_size = os.path.getsize(os.path.join(root, rel))

    def is_dir(self):
        return False


class FolderZip:
    """zipfile-like view of an extracted APK folder (jogos/GAME/apk)."""

    def __init__(self, root):
        self.root = root
        self._infos = []
        for r, ds, fs in os.walk(root):
            for f in fs:
                self._infos.append(FolderInfo(root, os.path.relpath(os.path.join(r, f), root)))

    def infolist(self):
        return self._infos

    def namelist(self):
        return [i.filename for i in self._infos]

    def read(self, info):
        name = info.filename if hasattr(info, "filename") else info
        with open(os.path.join(self.root, *name.split("/")), "rb") as f:
            return f.read()

    def open(self, info):
        name = info.filename if hasattr(info, "filename") else info
        return open(os.path.join(self.root, *name.split("/")), "rb")


def _walk(z, prefix=""):
    """(container zip, info, display path) for every entry, nested splits included."""
    for i in z.infolist():
        n = i.filename
        if n.lower().endswith(".apk") and not i.is_dir() and isinstance(z, zipfile.ZipFile):
            try:
                with z.open(i) as f:
                    inner = zipfile.ZipFile(io.BytesIO(f.read()))
                yield from _walk(inner, prefix + n + "!")
                continue
            except zipfile.BadZipFile:
                pass
        yield z, i, prefix + n


def _unity_versions(blob):
    found = {}
    for m in UNITY_RE.finditer(blob):
        v, cs = m.group(1).decode(), (m.group(2) or b"").decode()
        found.setdefault(v, set()).add(cs)
    return found


def serialized_file_header(b):
    """(format, unity version) of a Unity SerializedFile header, or None."""
    if len(b) < 48:
        return None
    try:
        msize, fsize, fmt, doff = struct.unpack_from(">IIII", b, 0)
    except struct.error:
        return None
    if fmt >= 22 and fmt < 100:
        s = b[48:96]
    elif 9 <= fmt < 22:
        s = b[20:68]
    else:
        return (fmt, None) if 5 <= fmt < 9 else None
    end = s.find(b"\0")
    if end <= 0:
        return None
    v = s[:end].decode("ascii", "replace")
    return (fmt, v) if re.fullmatch(r"\d+\.\d+\.\d+[a-z]*\d*.*", v) else None


def bundle_header(b):
    """UnityFS / UnityWeb / UnityRaw header: (kind, format, player version, engine version)."""
    for sig in (b"UnityFS\0", b"UnityWeb\0", b"UnityRaw\0"):
        if b.startswith(sig):
            p = len(sig)
            fmt = struct.unpack_from(">I", b, p)[0]
            p += 4
            a = b.index(b"\0", p); pv = b[p:a].decode("ascii", "replace")
            c = b.index(b"\0", a + 1); ev = b[a + 1:c].decode("ascii", "replace")
            return sig.strip(b"\0").decode(), fmt, pv, ev
    return None


def elf_info(blob):
    if blob[:4] != b"\x7fELF":
        return None
    ei_class = blob[4]
    little = blob[5] == 1
    e = "<" if little else ">"
    machine = struct.unpack_from(e + "H", blob, 18)[0]
    names = {40: "ARM (32)", 183: "AArch64", 3: "x86", 62: "x86-64", 8: "MIPS"}
    info = {"class": 64 if ei_class == 2 else 32, "machine": names.get(machine, str(machine)), "size": len(blob)}
    try:
        from elftools.elf.elffile import ELFFile
        f = ELFFile(io.BytesIO(blob))
        secs = [s.name for s in f.iter_sections()]
        info["il2cpp_section"] = "il2cpp" in secs
        info["sections_stripped"] = len(secs) <= 1
        dyn = f.get_section_by_name(".dynamic")
        needed, packed = [], False
        if dyn is not None:
            for t in dyn.iter_tags():
                if t.entry.d_tag == "DT_NEEDED":
                    needed.append(t.needed)
                elif t.entry.d_tag in ("DT_ANDROID_RELA", "DT_ANDROID_REL", 0x6000000f, 0x60000011, "DT_RELR", 36):
                    packed = True
        info["needed"] = needed
        info["packed_relocations"] = packed
    except Exception as ex:  # malformed or stripped section table
        info["elf_error"] = str(ex)[:120]
    return info


def classify_lib(name):
    for rx, cat, desc in LIBS:
        if re.fullmatch(rx, name):
            return cat, desc
    return "other", "biblioteca nativa do jogo/SDK (sem equivalente Windows conhecido)"


def generation(v):
    if not v:
        return None
    m = re.match(r"(\d+)\.(\d+)", v)
    major, minor = int(m.group(1)), int(m.group(2))
    if major < 2017:
        return "unity%d" % major if major < 6000 else None
    if major >= 6000:
        return "unity6.%d" % minor
    return str(major)


def scan_package(path):
    t0 = time.time()
    if os.path.isdir(path):
        z = FolderZip(path)
        r = {"file": path, "file_size": sum(i.file_size for i in z.infolist()), "scanner": SCANNER_VERSION,
             "extracted_folder": True}
    else:
        r = {"file": path, "file_size": os.path.getsize(path), "scanner": SCANNER_VERSION}
        z = zipfile.ZipFile(path)
    names = z.namelist()
    if "manifest.json" in names:  # XAPK (APKPure)
        try:
            m = json.loads(z.read("manifest.json").decode("utf-8", "replace"))
            r["xapk"] = {k: m.get(k) for k in ("package_name", "name", "version_name", "version_code", "min_sdk_version",
                                               "target_sdk_version", "split_apks", "expansions") if k in m}
        except Exception as ex:
            r["xapk_error"] = str(ex)
    splits, libs, data_files, dex, obb, managed, unity_sources = [], {}, {}, [], [], [], {}
    manifest = None
    metadata = None
    libunity, libil2cpp = {}, {}
    for cz, info, disp in _walk(z):
        n = info.filename
        if "!" in disp:
            sp = disp.split("!")[0]
            if sp not in splits:
                splits.append(sp)
        low = n.lower()
        if n == "AndroidManifest.xml" and manifest is None:
            manifest = cz.read(info)
            r["base_split"] = disp.split("!")[0] if "!" in disp else "(apk)"
        elif low.endswith(".obb") or low.startswith("android/obb/"):
            obb.append({"name": disp, "size": info.file_size})
        elif re.fullmatch(r"classes\d*\.dex", n):
            dex.append(cz.read(info))
        elif n.startswith("lib/"):
            parts = n.split("/")
            if len(parts) == 3 and parts[2].endswith(".so"):
                abi, so = parts[1], parts[2]
                libs.setdefault(abi, {})[so] = info.file_size
                if so == "libunity.so":
                    libunity[abi] = cz.read(info)
                elif so == "libil2cpp.so":
                    libil2cpp[abi] = (cz, info)
        elif n.startswith("assets/bin/Data/"):
            rel = n[len("assets/bin/Data/"):]
            data_files[rel] = info.file_size
            if rel == "Managed/Metadata/global-metadata.dat":
                metadata = cz.read(info)
            elif rel.startswith("Managed/") and rel.endswith(".dll"):
                managed.append(rel[len("Managed/"):])
            elif rel in ("globalgamemanagers", "mainData", "data.unity3d", "unity default resources", "level0",
                         "sharedassets0.assets", "globalgamemanagers.assets") or re.fullmatch(r"\w+\.split0", rel):
                with cz.open(info) as f:
                    head = f.read(256)
                unity_sources[rel] = head
            elif rel == "boot.config":
                r["boot_config"] = cz.read(info).decode("utf-8", "replace")
        elif n.startswith("assets/") and info.file_size > 0 and len(data_files) < 200000:
            data_files.setdefault("../" + n[len("assets/"):], info.file_size)
    r["splits"] = splits
    r["obb"] = obb
    # ---- manifest
    if manifest:
        try:
            import android_manifest
            ai = android_manifest.app_info(manifest)
            r["package"] = ai.get("package")
            r["version_name"] = ai.get("versionName")
            r["version_code"] = ai.get("versionCode")
            r["min_sdk"], r["target_sdk"] = ai.get("minSdkVersion"), ai.get("targetSdkVersion")
            acts = [a.get("name") for a in ai.get("activities", []) if isinstance(a, dict)]
            r["activities"] = acts[:12]
            r["permissions"] = ai.get("permissions", [])[:60]
            gles = ai.get("glEsVersion") or ai.get("reqGlEsVersion")
            if gles:
                r["manifest_gles"] = gles
        except Exception as ex:
            r["manifest_error"] = str(ex)[:200]
    if "xapk" in r:
        r.setdefault("package", r["xapk"].get("package_name"))
        r["app_name"] = r["xapk"].get("name")
        r["version_name"] = r.get("version_name") or r["xapk"].get("version_name")
    if not r.get("app_name"):
        b = os.path.basename(path)
        b = re.sub(r"_APKPure|\.(xapk|apk|apks|apkm)$", "", b, flags=re.I).replace("+", " ")
        r["app_name"] = re.sub(r"_[\d.]+$", "", b).strip()
    # ---- Unity version
    ev = {}
    for abi, blob in libunity.items():
        for v, css in _unity_versions(blob).items():
            ev.setdefault(v, {"sources": set(), "changesets": set()})
            ev[v]["sources"].add("libunity.so[%s]" % abi)
            ev[v]["changesets"] |= {c for c in css if c}
    serialized = {}
    for rel, head in unity_sources.items():
        bh = bundle_header(head)
        h = None if bh else serialized_file_header(head)
        if h:
            serialized[rel] = {"format": h[0], "unity": h[1]}
            if h[1]:
                ev.setdefault(h[1], {"sources": set(), "changesets": set()})["sources"].add(rel)
        elif bh:
            serialized[rel] = {"bundle": bh[0], "format": bh[1], "player": bh[2], "unity": bh[3]}
            if re.match(r"\d", bh[3]):
                ev.setdefault(bh[3], {"sources": set(), "changesets": set()})["sources"].add(rel)
    r["serialized_files"] = serialized
    # the engine's own string wins; data files tell the editor that built them
    # "unity default resources" is copied from the editor install and may come from
    # another release than the build: weak evidence, used only when nothing else exists
    weak = "unity default resources"
    for v in list(ev):
        if ev[v]["sources"] == {weak} and len(ev) > 1:
            ev[v]["weak_only"] = True
    def score(item):
        v, e = item
        strong = e["sources"] - {weak}
        return (not e.get("weak_only"),
                any(s.startswith("globalgamemanagers") or s in ("mainData", "data.unity3d") or s.startswith("level") for s in strong),
                any(s.startswith("libunity") for s in strong), len(strong))
    cands = sorted(ev.items(), key=score, reverse=True)
    # libunity carries strings of older versions too (deprecation messages):
    # prefer a version confirmed by both engine and data, else the data's one
    best = None
    for v, e in cands:
        both = any(s.startswith("libunity") for s in e["sources"]) and len(e["sources"] - {weak}) > 1
        if both:
            best = v
            break
    if not best and cands:
        data_c = [v for v, e in cands if not e.get("weak_only") and not all(s.startswith("libunity") for s in e["sources"])]
        best = data_c[0] if data_c else None
        if not best:
            # engine only: the version that carries a changeset is the build's
            with_cs = [v for v, e in cands if e["changesets"]]
            best = with_cs[0] if with_cs else cands[0][0]
    r["unity_version"] = best
    r["unity_generation"] = generation(best)
    r["unity_evidence"] = {v: sorted(e["sources"]) for v, e in cands[:6]}
    if best and best in ev:
        cs = ev[best]["changesets"]
        real = sorted(c for c in cs if c != "0")
        r["changeset"] = real[0] if real else None
        r["changeset_note"] = ("o engine traz o changeset zerado '(0)': compilado a partir do código-fonte da Unity "
                               "(engine personalizado); o oficial vem do serviço de releases") if "0" in cs and not real else None
    # ---- backend and ABIs
    r["abis"] = {abi: sorted(sos) for abi, sos in libs.items()}
    r["abis_with_engine"] = sorted(a for a, s in libs.items() if "libunity.so" in s)
    has_il2cpp = any("libil2cpp.so" in s for s in libs.values()) or metadata is not None
    has_mono = any(x in s for s in libs.values() for x in ("libmono.so", "libmonobdwgc-2.0.so", "libmonosgen-2.0.so")) \
        or "Assembly-CSharp.dll" in managed
    r["backend"] = "IL2CPP" if has_il2cpp and not has_mono else "Mono" if has_mono and not has_il2cpp else \
        ("IL2CPP+Mono?" if has_il2cpp else None)
    r["managed_assemblies"] = sorted(managed)[:80] if has_mono else []
    r["managed_count"] = len(managed)
    # ---- IL2CPP metadata and ELF
    if has_il2cpp:
        r["metadata"] = mcheck.classify(metadata) if metadata is not None else {"status": "missing", "evidence": [
            "libil2cpp.so presente, global-metadata.dat ausente nos pacotes (asset pack não incluído ou caminho próprio)"]}
        r["libil2cpp"] = {}
        for abi, (cz, info) in libil2cpp.items():
            blob = cz.read(info)
            r["libil2cpp"][abi] = elf_info(blob)
            del blob
    r["libunity"] = {abi: elf_info(b) for abi, b in libunity.items()}
    # ---- libraries by category
    cats = {}
    for abi, sos in libs.items():
        for so in sos:
            c, d = classify_lib(so)
            cats.setdefault(c, {}).setdefault(so, {"desc": d, "abis": []})["abis"].append(abi)
    r["native_libs"] = cats
    # ---- Java side
    sdks = set()
    for d in dex:
        for pat, name in DEX_SDKS:
            if pat.encode() in d:
                sdks.add(name)
    r["dex_count"] = len(dex)
    r["java_sdks"] = sorted(sdks)
    # ---- graphics / audio
    g = []
    for abi, blob in libunity.items():
        if b"vkCreateInstance" in blob or b"libvulkan.so" in blob:
            g.append("Vulkan (suportado pelo engine)")
        if b"libGLESv3" in blob or b"glDispatchCompute" in blob:
            g.append("OpenGL ES 3")
        if b"libGLESv2.so" in blob:
            g.append("OpenGL ES 2")
        if b"libGLESv1_CM" in blob:
            g.append("OpenGL ES 1.x")
        break
    r["graphics"] = sorted(set(g))
    audio = sorted({d for c in ("audio",) for so, x in cats.get(c, {}).items() for d in [x["desc"]]})
    r["audio"] = audio or ["áudio interno da Unity (FMOD embutido no engine)"]
    # ---- data / assets
    r["data_files"] = len(data_files)
    r["data_unity3d"] = "data.unity3d" in data_files
    r["split_data"] = sorted({re.sub(r"\.split\d+$", "", k) for k in data_files if re.search(r"\.split\d+$", k)})[:20]
    r["streaming_assets"] = sum(1 for k in data_files if k.startswith("../"))
    r["bundles_dir_aa"] = any(k.startswith("../aa/") for k in data_files)
    r["blockers"], r["warnings"] = blockers(r)
    r["scan_seconds"] = round(time.time() - t0, 1)
    return r


def blockers(r):
    b, w = [], []
    if not r.get("abis_with_engine"):
        if not r.get("unity_evidence") and not r.get("managed_count"):
            r["not_unity"] = True
            b.append(("engine", "não é um aplicativo Unity: sem libunity.so, sem dados Unity (assets/bin/Data) e sem assemblies"))
            return b, w
        b.append(("engine", "nenhum libunity.so: faltam os splits de arquitetura do engine"))
    v = r.get("unity_version")
    if not v:
        b.append(("unity", "versão da Unity não identificada"))
    abis = set(r.get("abis_with_engine") or [])
    if abis and "arm64-v8a" not in abis:
        kinds = ", ".join(sorted(abis))
        b.append(("arquitetura", "sem ARM64 (só %s): o tradutor atual cobre só ARM64->x64" % kinds))
    if r.get("backend") == "Mono":
        b.append(("backend", "Mono: precisa do caminho Mono (assemblies CIL no player Windows Mono), não do IL2CPP"))
    md = r.get("metadata")
    if md:
        st = md.get("status")
        if st == "encrypted":
            b.append(("protecao", "global-metadata.dat cifrada: não interpretável sem a chave do jogo (não contornado)"))
        elif st in ("modified", "unknown", "invalid", "missing"):
            b.append(("il2cpp", "metadata %s: %s" % (st, (md.get("evidence") or [""])[0])))
        elif st == "valid" and md.get("version") not in (24, 31):
            b.append(("il2cpp", "metadata v%s ainda sem layout validado no pipeline (hoje: v24 2018.4/2019.4, v31 2021.3/2022.3)"
                      % md.get("version")))
    for abi, e in (r.get("libil2cpp") or {}).items():
        if e and abi == "arm64-v8a" and e.get("il2cpp_section") is False:
            w.append(("il2cpp", "libil2cpp.so sem seção 'il2cpp': a fronteira código gerado/runtime vem da análise, não da seção"))
        if e and e.get("packed_relocations"):
            w.append(("elf", "relocações compactadas (APS2/RELR) em libil2cpp.so[%s]: o carregador atual recusa" % abi))
    for so, x in (r.get("native_libs") or {}).get("protection", {}).items():
        b.append(("protecao", "%s: %s" % (so, x["desc"])))
    for c in ("audio", "voice", "script", "other", "webview"):
        for so, x in (r.get("native_libs") or {}).get(c, {}).items():
            w.append(("nativo", "%s: %s" % (so, x["desc"])))
    if "lib_burst_generated.so" in str(r.get("native_libs")):
        b.append(("nativo", "Burst: código gerenciado compilado fora do IL2CPP, sem tradutor"))
    if r.get("obb"):
        w.append(("dados", "%d arquivo(s) OBB: precisam ir para o host Android" % len(r["obb"])))
    for s in r.get("java_sdks", []):
        if s in ("Play Integrity", "Garena", "Tencent"):
            w.append(("servicos", "SDK %s: depende de serviços externos/verificações do Google ou do publisher" % s))
    g = r.get("unity_generation") or ""
    if g.startswith("unity6"):
        w.append(("graficos", "Unity 6: o player Windows não tem OpenGL ES; os dados precisam de shaders Vulkan/D3D"))
    return [list(x) for x in b], [list(x) for x in w]


def find_packages(args):
    out = []
    for a in args:
        if os.path.isdir(a):
            for r, _, fs in os.walk(a):
                for f in fs:
                    if f.lower().endswith(PACKAGE_EXT) and not f.lower().endswith(".crdownload"):
                        out.append(os.path.join(r, f))
        elif os.path.isfile(a):
            out.append(a)
    return sorted(set(out), key=lambda p: os.path.basename(p).lower())


def _jsonable(o):
    if isinstance(o, set):
        return sorted(o)
    if isinstance(o, bytes):
        return o.hex()
    raise TypeError(type(o))


def write_reports(results, out):
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "unity_inventory.json"), "w", encoding="utf-8") as f:
        json.dump({"generated": time.strftime("%Y-%m-%d %H:%M:%S"), "scanner": SCANNER_VERSION, "apps": results},
                  f, ensure_ascii=False, indent=1, default=_jsonable)
    cols = ["app_name", "version_name", "package", "unity_version", "changeset", "backend", "abis_with_engine",
            "metadata_status", "metadata_version", "serialized_format", "libil2cpp_il2cpp_section", "graphics", "audio",
            "java_sdks", "obb", "splits", "blockers", "file"]
    with open(os.path.join(out, "unity_inventory.csv"), "w", encoding="utf-8-sig", newline="") as f:
        w = csv.writer(f, delimiter=";")
        w.writerow(cols)
        for r in results:
            md = r.get("metadata") or {}
            sf = next((x.get("format") for x in (r.get("serialized_files") or {}).values() if x.get("format")), "")
            sec = next((e.get("il2cpp_section") for a, e in (r.get("libil2cpp") or {}).items() if e), "")
            w.writerow([r.get("app_name"), r.get("version_name"), r.get("package"), r.get("unity_version"), r.get("changeset"),
                        r.get("backend"), " ".join(r.get("abis_with_engine") or []), md.get("status", ""),
                        md.get("version", ""), sf, sec, " | ".join(r.get("graphics") or []),
                        " | ".join(r.get("audio") or []), " | ".join(r.get("java_sdks") or []), len(r.get("obb") or []),
                        len(r.get("splits") or []), " || ".join("%s: %s" % tuple(x) for x in r.get("blockers") or []),
                        r.get("file")])
    with open(os.path.join(out, "unity_inventory.md"), "w", encoding="utf-8") as f:
        f.write("# Inventário Unity dos pacotes Android\n\nGerado por `tools/apk_scanner.py` em %s. Leitura estática dos "
                "pacotes (nada foi executado). Metadata classificada por `tools/il2cpp_metadata_check.py`.\n\n"
                % time.strftime("%Y-%m-%d %H:%M"))
        f.write("| App | Versão | Unity (detectada) | Changeset | Backend | ABIs com engine | Metadata | Formato dados | Bloqueios |\n")
        f.write("|---|---|---|---|---|---|---|---|---|\n")
        for r in results:
            md = r.get("metadata") or {}
            mds = ("%s v%s" % (md.get("status"), md.get("version")) if md.get("version") is not None else md.get("status", "—")) if md else "—"
            sf = next((str(x.get("format")) for x in (r.get("serialized_files") or {}).values() if x.get("format")), "—")
            cs = r.get("changeset") or ("(0) engine próprio" if r.get("changeset_note") else "—")
            f.write("| %s | %s | %s | %s | %s | %s | %s | %s | %s |\n" % (
                r.get("app_name"), r.get("version_name") or "—", r.get("unity_version") or "?", cs, r.get("backend") or "?",
                ", ".join(r.get("abis_with_engine") or []) or "—", mds, sf, len(r.get("blockers") or [])))
        for r in results:
            f.write("\n## %s %s\n\n" % (r.get("app_name"), r.get("version_name") or ""))
            f.write("* Arquivo: `%s` (%.1f MB, %d splits, %d OBB)\n" % (r["file"], r["file_size"] / 1e6, len(r.get("splits") or []),
                                                                     len(r.get("obb") or [])))
            f.write("* Pacote: `%s` · minSdk %s · targetSdk %s\n" % (r.get("package"), r.get("min_sdk"), r.get("target_sdk")))
            f.write("* Unity: **%s** (geração %s) · evidência: %s\n" % (r.get("unity_version"), r.get("unity_generation"),
                    "; ".join("%s ← %s" % (v, ", ".join(s)) for v, s in (r.get("unity_evidence") or {}).items())))
            if r.get("changeset_note"):
                f.write("* Changeset: %s\n" % r["changeset_note"])
            f.write("* Backend: %s · ABIs: %s\n" % (r.get("backend"), ", ".join("%s (%d libs)" % (a, len(s)) for a, s in
                                                                            (r.get("abis") or {}).items())))
            md = r.get("metadata")
            if md:
                f.write("* Metadata IL2CPP: **%s**%s — %s\n" % (md.get("status"), " v%s" % md["version"] if md.get("version") is not None else "",
                                                             " ".join(md.get("evidence") or [])))
            for abi, e in (r.get("libil2cpp") or {}).items():
                if e:
                    f.write("* libil2cpp.so [%s]: %s %d bits, %.1f MB, seção il2cpp: %s, DT_NEEDED: %s\n" % (
                        abi, e.get("machine"), e.get("class"), e.get("size", 0) / 1e6, e.get("il2cpp_section"),
                        ", ".join(e.get("needed") or [])))
            if r.get("serialized_files"):
                f.write("* Dados: %s\n" % "; ".join("%s: %s" % (k, ", ".join("%s=%s" % kv for kv in v.items()))
                                                    for k, v in r["serialized_files"].items()))
            f.write("* Gráficos: %s · Áudio: %s\n" % (", ".join(r.get("graphics") or ["?"]), ", ".join(r.get("audio") or [])))
            if r.get("java_sdks"):
                f.write("* SDKs Java: %s\n" % ", ".join(r["java_sdks"]))
            for c, libs in (r.get("native_libs") or {}).items():
                if c != "engine":
                    f.write("* Nativas [%s]: %s\n" % (c, ", ".join(sorted(libs))))
            for k, msg in r.get("blockers") or []:
                f.write("* **BLOQUEIO [%s]** %s\n" % (k, msg))
            for k, msg in r.get("warnings") or []:
                f.write("* aviso [%s] %s\n" % (k, msg))
            if r.get("error"):
                f.write("* **ERRO do scanner**: %s\n" % r["error"])


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    out = os.path.join(ROOT, "reports")
    if "--out" in sys.argv:
        out = sys.argv[sys.argv.index("--out") + 1]
        args = [a for a in args if a != out]
    pkgs = find_packages(args or [os.path.join(os.path.expanduser("~"), "Downloads")])
    cache_p = os.path.join(out, ".scan_cache.json")
    cache = {} if "--no-cache" in sys.argv or not os.path.exists(cache_p) else json.load(open(cache_p, encoding="utf-8"))
    results = []
    for p in pkgs:
        try:
            key = "%s|%d|%d" % (os.path.abspath(p), os.path.getsize(p), int(os.path.getmtime(p)))
        except OSError:
            print("  (sumiu durante a varredura, ignorado):", p)
            continue
        if key in cache and cache[key].get("scanner") == SCANNER_VERSION:
            r = cache[key]
        else:
            print("analisando", os.path.basename(p), flush=True)
            try:
                r = scan_package(p)
            except Exception as ex:
                import traceback
                r = {"file": p, "file_size": os.path.getsize(p), "scanner": SCANNER_VERSION, "error": repr(ex),
                     "trace": traceback.format_exc()[-1500:], "blockers": [["scanner", repr(ex)]], "warnings": []}
            r = json.loads(json.dumps(r, default=_jsonable))
            cache[key] = r
        results.append(r)
        md = r.get("metadata") or {}
        print("  %-40s Unity %-12s %-6s %-22s metadata %s %s" % ((r.get("app_name") or "?")[:40], r.get("unity_version"),
              r.get("backend"), ",".join(r.get("abis_with_engine") or []), md.get("status", "-"), md.get("version", "")))
    os.makedirs(out, exist_ok=True)
    json.dump(cache, open(cache_p, "w", encoding="utf-8"))
    write_reports(results, out)
    print("relatórios em", out)


if __name__ == "__main__":
    main()
