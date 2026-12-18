"""Android compatibility layer for one game (dur.bat jvm GAME):

  layer 1  a JDK 21 runtime inside the game folder runs UnityEngine.AndroidJNI
           in-process (recomp/jni); tools/jdk.py finds or downloads the JDK
  layer 2  the APK's own Java code: classes*.dex converted to jars with dex2jar
           (pxb1988/dex2jar release, GitHub), read from the original APK only
  layer 3  the Android framework for the JVM: Robolectric's android-all jar
           (AOSP framework classes, Maven Central)

Writes run/GAME/unityrecomp_java.cfg (read by the game at start) with the class path
in Android's order (framework, then the app), and a private user.home/tmp for
the VM inside run/GAME/java/home, so the test copy keeps its data to itself.

usage: python -I java_runtime.py GAME [--no-framework] [--no-apk]
"""
import json, os, shutil, subprocess, sys, tempfile, urllib.request, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from jdk import ensure_jdk, game_runtime

DEX2JAR = ("https://github.com/pxb1988/dex2jar/releases/download/v2.4/dex-tools-v2.4.zip", "dex-tools-v2.4")
ANDROID_ALL = ("https://repo1.maven.org/maven2/org/robolectric/android-all/14-robolectric-10818077/"
               "android-all-14-robolectric-10818077.jar")


# Robolectric 4.18.1 libandroidfw port + dependencies (Maven Central), for the resources natives
ROBOLECTRIC_DEPS = ("resources-4.18.1.jar", "utils-4.18.1.jar", "pluginapi-4.18.1.jar", "guava-33.7.2-jre.jar")
ASM_JAR = "asm-9.11.1.jar"


def download(url, dest):
    if os.path.exists(dest) and os.path.getsize(dest) > 0:
        return dest
    print("baixando", url)
    tmp = dest + ".part"
    with urllib.request.urlopen(url) as r, open(tmp, "wb") as o:
        shutil.copyfileobj(r, o, 1 << 20)
    os.replace(tmp, dest)
    return dest


def manifest_package(data):
    """package attribute of a binary AndroidManifest.xml (AXML)."""
    import struct
    strings, p = [], 8
    while p < len(data):
        ctype, hsize, size = struct.unpack_from("<HHI", data, p)
        if ctype == 0x0001:  # string pool
            count, _, flags, start = struct.unpack_from("<IIII", data, p + 8)
            offs = struct.unpack_from("<%dI" % count, data, p + hsize)
            base = p + start
            for o in offs:
                q = base + o
                if flags & 0x100:  # UTF-8: char count, byte count, bytes
                    q += 2 if data[q] & 0x80 else 1
                    n = data[q] & 0x7F
                    if data[q] & 0x80:
                        n = (n << 8) | data[q + 1]
                        q += 1
                    strings.append(data[q + 1:q + 1 + n].decode("utf-8", "replace"))
                else:
                    n = struct.unpack_from("<H", data, q)[0]
                    strings.append(data[q + 2:q + 2 + 2 * n].decode("utf-16-le", "replace"))
        elif ctype == 0x0102:  # start element
            name = struct.unpack_from("<I", data, p + 20)[0]
            astart, asize, acount = struct.unpack_from("<HHH", data, p + 24)
            if strings[name] == "manifest":
                for i in range(acount):
                    a = p + 16 + astart + i * asize
                    aname, raw = struct.unpack_from("<II", data, a + 4)
                    if strings[aname] == "package" and raw != 0xFFFFFFFF:
                        return strings[raw]
        p += size
    return None


def android_properties(jar_name, path):
    """SystemProperties of the compatibility layer: the AOSP framework version
    actually running (from the android-all jar) and the host's identity."""
    import re
    m = re.search(r"android-all-(\d+)-robolectric-(\d+)", jar_name)
    release, build = (m.group(1), m.group(2)) if m else ("14", "0")
    sdk = {"9": 28, "10": 29, "11": 30, "12": 31, "13": 33, "14": 34, "15": 35, "16": 36}.get(release, 34)
    props = {
        "ro.build.version.sdk": sdk, "ro.build.version.release": release,
        "ro.build.version.release_or_codename": release, "ro.build.version.codename": "REL",
        "ro.build.version.incremental": build, "ro.build.version.security_patch": "",
        "ro.build.version.all_codenames": "REL", "ro.build.version.known_codenames": "",
        "ro.build.version.preview_sdk": 0, "ro.build.version.preview_sdk_fingerprint": "REL",
        "ro.build.version.release_or_preview_display": release, "ro.build.version.base_os": "",
        "ro.build.version.min_supported_target_sdk": 23, "ro.product.first_api_level": sdk,
        "ro.build.id": "UNITYRECOMP." + build, "ro.build.display.id": "UnityRecomp AOSP " + release,
        "ro.build.type": "user", "ro.build.tags": "release-keys", "ro.build.user": "unityrecomp", "ro.build.host": "windows",
        "ro.build.fingerprint": "UnityRecomp/windows_host/windows_host:%s/UNITYRECOMP.%s/%s:user/release-keys" % (release, build, build),
        "ro.product.manufacturer": "UnityRecomp", "ro.product.brand": "UnityRecomp",
        "ro.product.model": "Windows host", "ro.product.device": "windows_host", "ro.product.name": "windows_host",
        "ro.product.board": "windows", "ro.hardware": "windows", "ro.bootloader": "none",
        # the ABI of the game's native code, which the layer runs translated
        "ro.product.cpu.abi": "arm64-v8a", "ro.product.cpu.abilist": "arm64-v8a", "ro.product.cpu.abilist64": "arm64-v8a",
        "ro.product.cpu.abilist32": "", "ro.debuggable": 0, "ro.secure": 1, "dur.app.uid": 10000,
    }
    with open(path, "w", encoding="utf-8") as f:
        f.write("# Android compatibility layer: what android.os.SystemProperties answers\n"
                "# (tools/java_runtime.py). Framework running: AOSP %s (Robolectric android-all %s);\n"
                "# the device is identified as this Windows host, not as any phone.\n" % (release, build))
        for k, v in props.items():
            f.write("%s=%s\n" % (k, v))


# Framework classes whose abstract methods the host implements or reports (generated
# by recomp/jni/java_gen StubGen against the android-all jar actually used)
GENERATED_BASES = (("android.content.Context", "android.content.DurUnimplementedContext"),
                   ("android.view.IWindowManager$Stub", "dur.android.gen.DurWindowManagerBase"),
                   ("android.app.IActivityClientController$Stub", "dur.android.gen.DurActivityClientBase"),
                   ("android.content.pm.PackageManager", "android.content.pm.DurPackageManagerBase"),
                   # WebView (android.webkit.DurWebView): settings and cookies of the WebView2 host
                   ("android.webkit.WebSettings", "android.webkit.DurWebSettingsBase"),
                   ("android.webkit.CookieManager", "android.webkit.DurCookieManagerBase"),
                   # binder services of the host (HostServiceManager): AIDL Stub classes
                   ("android.os.IServiceManager$Stub", "dur.android.gen.DurServiceManagerBase"),
                   ("android.os.storage.IStorageManager$Stub", "dur.android.gen.DurStorageManagerBase"),
                   ("android.app.usage.IStorageStatsManager$Stub", "dur.android.gen.DurStorageStatsManagerBase"),
                   ("android.app.INotificationManager$Stub", "dur.android.gen.DurNotificationManagerBase"),
                   ("android.content.pm.IPackageManager$Stub", "dur.android.gen.DurIPackageManagerBase"),
                   ("android.hardware.input.IInputManager$Stub", "dur.android.gen.DurIInputManagerBase"),
                   ("android.content.IContentService$Stub", "dur.android.gen.DurIContentServiceBase"))


# framework classes that read files of the device image by literal path (java_gen SystemPaths)
SYSTEM_PATH_CLASSES = ("android/graphics/fonts/SystemFonts", "android/graphics/FontListParser", "android/graphics/Typeface")

# Android native runtime for the JVM: Robolectric's Windows build of the AOSP graphics
# (hwui/Skia, minikin text) and SQLite JNI code, with the ICU data and the system fonts
# it was built for (Maven Central, org.robolectric:nativeruntime-dist-compat)
NATIVERUNTIME = ("https://repo1.maven.org/maven2/org/robolectric/nativeruntime-dist-compat/1.0.17/"
                 "nativeruntime-dist-compat-1.0.17.jar")


def android_system_partition(jar, android_dir):
    """java/android/system (ANDROID_ROOT: fonts/, etc/fonts.xml) and java/android/nativeruntime
    (robolectric-nativeruntime.dll, icudt68l.dat) from the native runtime jar."""
    system, nrt = os.path.join(android_dir, "system"), os.path.join(android_dir, "nativeruntime")
    stamp = os.path.join(nrt, "source.txt")
    if os.path.exists(stamp) and open(stamp).read().strip() == os.path.basename(jar):
        return system, nrt
    for d in (os.path.join(system, "fonts"), os.path.join(system, "etc"), nrt):
        os.makedirs(d, exist_ok=True)
    n = 0
    with zipfile.ZipFile(jar) as z:
        for i in z.infolist():
            name = i.filename
            if name.endswith("/"):
                continue
            if name == "fonts/fonts.xml":
                dst = os.path.join(system, "etc", "fonts.xml")
            elif name.startswith("fonts/") and name.lower().endswith((".ttf", ".ttc", ".otf")):
                dst = os.path.join(system, "fonts", os.path.basename(name))
            elif name == "native/windows/x86_64/robolectric-nativeruntime.dll" or name == "icu/icudt68l.dat":
                dst = os.path.join(nrt, os.path.basename(name))
            else:
                continue
            with z.open(i) as src, open(dst, "wb") as out:
                shutil.copyfileobj(src, out)
            n += 1
    open(stamp, "w").write(os.path.basename(jar) + "\n")
    print("partição de sistema Android do host: %d arquivos (%s)" % (n, android_dir))
    return system, nrt


def build_host_jar(jdk, android_jar, out_jar):
    """dur.android host classes (recomp/jni/java), compiled against android-all,
    with the generated bases (every abstract framework method reports itself)."""
    src = os.path.join(ROOT, "recomp", "jni", "java")
    gen_src = os.path.join(ROOT, "recomp", "jni", "java_gen")
    os_constants = os.path.join(gen_src, "os-constants-android14.properties")
    javas = [os.path.join(dp, f) for dp, _, fs in os.walk(src) for f in fs if f.endswith(".java")]
    gens = [os.path.join(dp, f) for dp, _, fs in os.walk(gen_src) for f in fs if f.endswith(".java")]
    deps = [os.path.join(ROOT, "downloads", f) for f in ROBOLECTRIC_DEPS]
    asm = os.path.join(ROOT, "downloads", ASM_JAR)
    missing = [d for d in deps + [asm] if not os.path.isfile(d)]
    if missing:
        raise SystemExit("Dependências Java ausentes: " + ", ".join(missing))
    newest = max(os.path.getmtime(j) for j in javas + gens + deps + [asm, android_jar, os_constants, os.path.abspath(__file__)])
    if os.path.exists(out_jar) and os.path.getmtime(out_jar) >= newest:
        return
    javac = os.path.join(jdk, "bin", "javac.exe")
    java = os.path.join(jdk, "bin", "java.exe")
    jar = os.path.join(jdk, "bin", "jar.exe")
    with tempfile.TemporaryDirectory(prefix="android-host-", dir=os.path.dirname(out_jar)) as build:
        classes, gen_classes, generated = (os.path.join(build, d) for d in ("classes", "gen_classes", "generated"))
        subprocess.run([javac, "-encoding", "UTF-8", "-nowarn", "-cp", asm, "-d", gen_classes] + gens, check=True)
        args = [x for pair in GENERATED_BASES for x in pair]
        subprocess.run([java, "-cp", os.pathsep.join([gen_classes, android_jar]),
                        "dur.android.gen.StubGen", generated] + args, check=True)
        javas += [os.path.join(dp, f) for dp, _, fs in os.walk(generated) for f in fs if f.endswith(".java")]
        subprocess.run([javac, "-encoding", "UTF-8", "-nowarn", "-proc:none",
                        "-cp", os.pathsep.join([android_jar] + deps), "-d", classes] + javas, check=True)
        subprocess.run([java, "-cp", os.pathsep.join([gen_classes, asm]), "dur.android.gen.ResourceBindings",
                        android_jar, classes, os_constants], check=True)
        # the system font configuration under the host's Android root (ANDROID_ROOT)
        subprocess.run([java, "-cp", os.pathsep.join([gen_classes, asm]), "dur.android.gen.SystemPaths",
                        android_jar, classes] + list(SYSTEM_PATH_CLASSES), check=True)
        subprocess.run([java, "-cp", os.pathsep.join([gen_classes, asm]), "dur.android.gen.WindowBindings",
                        android_jar, classes], check=True)
        tmp = os.path.join(build, "host.jar")
        subprocess.run([jar, "cf", tmp, "-C", classes, "."], check=True)
        os.replace(tmp, out_jar)
    print("host do framework Android compilado:", out_jar)


def android_path_jars(jdk, apk_jars, out_dir):
    """The APK's dex JARs with java.io.File's separator-dependent members linked to
    dur.android.AndroidPaths ('/' as on Android: zip entry and asset names built
    with File stay valid on Windows), and with dex2jar's interface method references
    corrected. Returns the rewritten JARs, in the same order."""
    source = os.path.join(ROOT, "recomp", "jni", "java_gen", "dur", "android", "gen", "AndroidPathsRewriter.java")
    asm = os.path.join(ROOT, "downloads", ASM_JAR)
    os.makedirs(out_dir, exist_ok=True)
    outs = [os.path.join(out_dir, os.path.basename(j)) for j in apk_jars]
    newest = max(os.path.getmtime(p) for p in [*apk_jars, source, asm])
    stale = [(j, o) for j, o in zip(apk_jars, outs) if not os.path.exists(o) or os.path.getmtime(o) < newest]
    if stale:
        with tempfile.TemporaryDirectory(prefix="android-paths-") as work:
            subprocess.run([os.path.join(jdk, "bin", "javac.exe"), "-encoding", "UTF-8", "-cp", asm, "-d", work, source],
                           check=True)
            pairs = [path for pair in stale for path in pair]
            subprocess.run([os.path.join(jdk, "bin", "java.exe"), "-cp", os.pathsep.join([work, asm]),
                            "dur.android.gen.AndroidPathsRewriter", *pairs, "--", *apk_jars], check=True)
    return outs


def streaming_assets_of(run):
    """GAME_Data/StreamingAssets of a run folder (written by `dados`), or None."""
    for d in os.listdir(run):
        sa = os.path.join(run, d, "StreamingAssets")
        if d.endswith("_Data") and os.path.isdir(sa):
            return sa
    return None


def host_split(apk, streaming_assets, out):
    """A split APK as installed on this host. An install-time asset pack is a split
    whose assets/ the app reads in place (Play Core AssetPackManager.getAssetLocation:
    APK path + offset, then AssetBundle.LoadFromFile at that offset). Its Unity
    bundles carry the Android build target; `dados` converted each of them to the
    Windows target into StreamingAssets. This APK has the same entries, in the same
    order, with those bundles replaced by the converted copies, stored uncompressed
    like the original (readable at an offset). None when the split has no bundle."""
    if not streaming_assets:
        return None
    with zipfile.ZipFile(apk) as z:
        entries = z.infolist()
        converted = {}
        for i in entries:
            if not i.filename.startswith("assets/") or i.is_dir():
                continue
            p = os.path.join(streaming_assets, *i.filename[len("assets/"):].split("/"))
            if os.path.isfile(p):
                with z.open(i) as h:
                    if h.read(8) == b"UnityFS\0":
                        converted[i.filename] = p
        if not converted:
            return None
        newest = max([os.path.getmtime(apk), os.path.getmtime(os.path.abspath(__file__))] +
                     [os.path.getmtime(p) for p in converted.values()])
        if os.path.isfile(out) and os.path.getmtime(out) >= newest:
            return out
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with zipfile.ZipFile(out + ".part", "w", allowZip64=True) as w:
            for i in entries:
                if i.filename in converted:
                    w.write(converted[i.filename], i.filename, compress_type=zipfile.ZIP_STORED)
                else:
                    copy = zipfile.ZipInfo(i.filename, i.date_time)
                    copy.compress_type, copy.external_attr = i.compress_type, i.external_attr
                    w.writestr(copy, z.read(i))
    os.replace(out + ".part", out)
    print("split %s instalado com %d bundles convertidos para o Windows: %s" % (os.path.basename(apk), len(converted), out))
    return out


def host_base_apk(apk, streaming_assets, out):
    """The base APK as this host installs it. On Android, assets/ outside bin/ is the
    app's StreamingAssets, and Java code (AssetManager) reads it from the APK; `dados`
    converted StreamingAssets for the Windows player (bundle build targets, bundles
    renamed after their new hashes with the game's manifest updated). The host APK
    mirrors that: changed entries are replaced, entries the conversion renamed away
    are left out, new ones added; assets/bin/ and everything else is copied as is.
    Returns out, or None when StreamingAssets matches the APK (the APK is used as is)."""
    if not streaming_assets:
        return None
    sa_files = {}
    for root, _, files in os.walk(streaming_assets):
        for f in files:
            p = os.path.join(root, f)
            sa_files["assets/" + os.path.relpath(p, streaming_assets).replace(os.sep, "/")] = p
    with zipfile.ZipFile(apk) as z:
        entries = [i for i in z.infolist() if not i.is_dir()]
        streaming = {i.filename: i for i in entries
                     if i.filename.startswith("assets/") and not i.filename.startswith("assets/bin/")}
        changed = {n for n, i in streaming.items()
                   if n in sa_files and (os.path.getsize(sa_files[n]) != i.file_size or open(sa_files[n], "rb").read() != z.read(i))}
        removed = {n for n in streaming if n not in sa_files}
        added = sorted(n for n in sa_files if n not in streaming)
        if not changed and not removed and not added:
            return None
        newest = max([os.path.getmtime(apk), os.path.getmtime(os.path.abspath(__file__))] +
                     [os.path.getmtime(p) for p in sa_files.values()])
        if os.path.isfile(out) and os.path.getmtime(out) >= newest:
            return out
        with zipfile.ZipFile(out + ".part", "w", allowZip64=True) as w:
            for i in entries:
                if i.filename in removed:
                    continue
                if i.filename in changed:
                    w.write(sa_files[i.filename], i.filename, compress_type=i.compress_type)
                else:
                    copy = zipfile.ZipInfo(i.filename, i.date_time)
                    copy.compress_type, copy.external_attr = i.compress_type, i.external_attr
                    w.writestr(copy, z.read(i))
            for n in added:
                w.write(sa_files[n], n, compress_type=zipfile.ZIP_DEFLATED)
    os.replace(out + ".part", out)
    print("APK do host: assets/ espelha o StreamingAssets convertido (%d substituídos, %d removidos, %d adicionados)"
          % (len(changed), len(removed), len(added)))
    return out


def write_app_json(g, path):
    """java/app.json: what the app's manifest declares (HostApp / HostPackageManager)."""
    import android_manifest
    apk, _ = apk_with_dex(g)
    info = android_manifest.apk_app_info(apk)
    package_dir = os.path.dirname(path)
    base = os.path.join(package_dir, "app.apk")
    try:
        mirror = json.load(open(os.path.join(g, "pipeline.json"), encoding="utf-8")).get("java_apk_mirrors_streaming_assets")
    except (OSError, ValueError):
        mirror = False
    # opt-in per game (pipeline.json) until the other games are regression-tested with it
    if not (mirror and host_base_apk(apk, streaming_assets_of(os.path.dirname(package_dir)), base)):
        if not os.path.isfile(base) or os.stat(base).st_size != os.stat(apk).st_size or os.stat(base).st_mtime_ns != os.stat(apk).st_mtime_ns:
            shutil.copy2(apk, base)
    info["apk"] = "java/app.apk"
    source = open(os.path.join(g, "origem.txt"), encoding="utf-8").read().strip()
    if source.lower().endswith(".xapk"):
        with zipfile.ZipFile(source) as archive:
            manifest = json.loads(archive.read("manifest.json"))
            splits = []
            for entry in manifest.get("split_apks", []):
                name, member = entry["id"], entry["file"]
                if name == "base":
                    continue
                filename = os.path.basename(member)
                local = os.path.join(package_dir, "splits", filename)
                os.makedirs(os.path.dirname(local), exist_ok=True)
                if not os.path.isfile(local) or os.path.getsize(local) != archive.getinfo(member).file_size:
                    with archive.open(member) as src, open(local + ".part", "wb") as dst:
                        shutil.copyfileobj(src, dst, 1 << 20)
                    os.replace(local + ".part", local)
                apk_path = "java/splits/" + filename
                installed = host_split(local, streaming_assets_of(os.path.dirname(package_dir)),
                                       os.path.join(package_dir, "splits-host", filename))
                if installed:
                    apk_path = "java/splits-host/" + filename
                splits.append({"name": name, "apk": apk_path})
            info["splits"] = splits
    native = install_native_libs([apk] + [os.path.join(package_dir, s["apk"][len("java/"):]) for s in info.get("splits", [])],
                                 os.path.join(package_dir, "lib", "arm64"))
    if native:
        info["nativeLibraryDir"] = "java/lib/arm64"
    json.dump(info, open(path, "w", encoding="utf-8"), indent=1, ensure_ascii=False, default=str)
    return info


def install_native_libs(apks, dest, abi="arm64-v8a"):
    """What the package installer does with an app's native code (extractNativeLibs): the
    lib/<abi>/*.so entries of the base APK and its splits, copied unchanged into the app's
    native library directory (ApplicationInfo.nativeLibraryDir, <app>/lib/arm64 on a device).
    The files are the original ARM64 libraries, for code that lists or reads them; the game
    runs from its translated build. Returns the number of libraries present."""
    count = 0
    for apk in apks:
        if not os.path.isfile(apk):
            continue
        with zipfile.ZipFile(apk) as z:
            for e in z.infolist():
                if not (e.filename.startswith("lib/%s/" % abi) and e.filename.endswith(".so")) or e.filename.count("/") != 2:
                    continue
                out = os.path.join(dest, os.path.basename(e.filename))
                if not os.path.isfile(out) or os.path.getsize(out) != e.file_size:
                    os.makedirs(dest, exist_ok=True)
                    with z.open(e) as src, open(out + ".part", "wb") as dst:
                        shutil.copyfileobj(src, dst, 1 << 20)
                    os.replace(out + ".part", out)
                count += 1
    return count


def _dex_names(z):
    return sorted((n for n in z.namelist() if "/" not in n and n.startswith("classes") and n.endswith(".dex")),
                  key=lambda n: int(n[7:-4] or 1))


def apk_with_dex(game_dir):
    """The original APK that holds classes*.dex: the APK itself, the base APK next
    to a split, or the base APK inside an XAPK/APKS bundle (extracted, read only,
    to build/GAME/apks)."""
    src = open(os.path.join(game_dir, "origem.txt"), encoding="utf-8").read().strip()
    cands = [src]
    if src.lower().endswith(".apk"):
        folder = os.path.dirname(src)
        cands += [os.path.join(folder, f) for f in sorted(os.listdir(folder)) if f.lower().endswith(".apk")]
    for c in cands:
        if not (os.path.exists(c) and zipfile.is_zipfile(c)):
            continue
        with zipfile.ZipFile(c) as z:
            dex = _dex_names(z)
            if dex:
                return c, dex
            inner = [n for n in z.namelist() if n.lower().endswith(".apk")]
            # the base APK first (the split configs carry no code)
            inner.sort(key=lambda n: (os.path.basename(n).startswith("config."), -z.getinfo(n).file_size))
            out = os.path.join(ROOT, "build", os.path.basename(game_dir), "apks")
            for n in inner:
                dst = os.path.join(out, os.path.basename(n))
                if not (os.path.exists(dst) and os.path.getsize(dst) == z.getinfo(n).file_size):
                    os.makedirs(out, exist_ok=True)
                    with z.open(n) as i, open(dst + ".part", "wb") as o:
                        shutil.copyfileobj(i, o, 1 << 20)
                    os.replace(dst + ".part", dst)
                with zipfile.ZipFile(dst) as zi:
                    dex = _dex_names(zi)
                if dex:
                    return dst, dex
    raise SystemExit("nenhum APK com classes*.dex a partir de " + src)


def build_multidex_overlay(jdk, apk_jars, destination):
    """Overlay the AndroidX probe after all dex JARs have been built."""
    entry = "androidx/multidex/MultiDex.class"
    for apk_jar in apk_jars:
        with zipfile.ZipFile(apk_jar) as archive:
            if entry not in archive.namelist():
                continue
            original = archive.read(entry)
        source = os.path.join(ROOT, "recomp", "jni", "java_gen", "dur", "android", "gen", "MultiDexBinding.java")
        asm = os.path.join(ROOT, "downloads", ASM_JAR)
        with tempfile.TemporaryDirectory(prefix="multidex-") as work:
            target = os.path.join(work, "MultiDex.class")
            with open(target, "wb") as output:
                output.write(original)
            subprocess.run([os.path.join(jdk, "bin", "javac.exe"), "-cp", asm, "-d", work, source], check=True)
            subprocess.run([os.path.join(jdk, "bin", "java.exe"), "-cp", os.pathsep.join([work, asm]),
                            "dur.android.gen.MultiDexBinding", target], check=True)
            with zipfile.ZipFile(destination + ".part", "w", zipfile.ZIP_DEFLATED) as overlay:
                overlay.write(target, entry)
            os.replace(destination + ".part", destination)
        print("MultiDex: HotSpot version probe enabled for %d dex JARs" % len(apk_jars))
        return True
    return False


def main():
    game = sys.argv[1]
    g = os.path.join(ROOT, "jogos", game)
    run = os.path.join(ROOT, "run", game)
    if not os.path.exists(os.path.join(run, game + ".exe")):
        raise SystemExit("rode antes: dur.bat dados " + game)
    jdk = ensure_jdk()  # an installed JDK 17+, or the official OpenJDK 21 zip into ext/
    dl = os.path.join(ROOT, "downloads")
    jdir = os.path.join(run, "java")
    os.makedirs(jdir, exist_ok=True)
    classpath = []

    package = None
    if "--no-framework" not in sys.argv:
        jar = download(ANDROID_ALL, os.path.join(dl, os.path.basename(ANDROID_ALL)))
        os.makedirs(os.path.join(jdir, "android"), exist_ok=True)
        dst = os.path.join(jdir, "android", os.path.basename(jar))
        if not os.path.exists(dst):
            shutil.copy2(jar, dst)
        host = os.path.join(jdir, "unityrecomp-android-host.jar")
        build_host_jar(jdk, dst, host)
        # android.webkit.WebView of the host is a WebView2 browser (recomp/jni/android_webview.cpp):
        # the game loads WebView2Loader.dll from its own folder (the WebView2 SDK, x64)
        import native_deps
        native_deps.install_file(os.path.join(native_deps.webview2_sdk(), "WebView2Loader.dll"), run)
        classpath += [os.path.relpath(host, run), os.path.relpath(dst, run)]
        for dep in ROBOLECTRIC_DEPS:
            local = os.path.join(jdir, "android", dep)
            source = os.path.join(dl, dep)
            if not os.path.isfile(local) or os.path.getmtime(local) != os.path.getmtime(source):
                shutil.copy2(source, local)
            classpath.append(os.path.relpath(local, run))
        android_properties(os.path.basename(dst), os.path.join(jdir, "android.properties"))
        nrt_jar = download(NATIVERUNTIME, os.path.join(dl, os.path.basename(NATIVERUNTIME)))
        system_dir, nrt_dir = android_system_partition(nrt_jar, os.path.join(jdir, "android"))
        # the manifest of the APK that has the code (a split's own manifest declares no app)
        info = write_app_json(g, os.path.join(jdir, "app.json"))
        package = info["package"]
        print("pacote Android: %s %s (%s), minSdk %s, targetSdk %s, %d meta-data, %d permissões" % (
            package, info["versionName"], info["versionCode"], info["minSdk"], info["targetSdk"],
            len(info["meta"]), len(info["permissions"])))

    if "--no-apk" not in sys.argv:
        url, name = DEX2JAR
        z = download(url, os.path.join(dl, os.path.basename(url)))
        tool = os.path.join(ROOT, "ext", name)
        if not os.path.isdir(tool):
            with zipfile.ZipFile(z) as zf:
                zf.extractall(os.path.join(ROOT, "ext"))
        bat = next(os.path.join(dp, f) for dp, _, fs in os.walk(tool) for f in fs if f == "d2j-dex2jar.bat")
        apk, dexes = apk_with_dex(g)
        apk_jars = []
        out = os.path.join(jdir, "apk")
        os.makedirs(out, exist_ok=True)
        work = os.path.join(ROOT, "build", game, "dex")
        os.makedirs(work, exist_ok=True)
        env = dict(os.environ, JAVA_HOME=jdk, PATH=os.path.join(jdk, "bin") + os.pathsep + os.environ.get("PATH", ""))
        apk_jars = []
        with zipfile.ZipFile(apk) as zf:
            for n in dexes:
                jar = os.path.join(out, n[:-4] + ".jar")
                apk_jars.append(jar)
                if os.path.exists(jar):
                    continue
                dex = os.path.join(work, n)
                with open(dex, "wb") as o:
                    o.write(zf.read(n))
                print("dex2jar", n)
                r = subprocess.run(["cmd", "/c", bat, "-f", "-o", jar, dex],
                                   env=env, capture_output=True, text=True)
                if r.returncode or not os.path.exists(jar):
                    print(r.stdout[-2000:], r.stderr[-2000:])
                    raise SystemExit("dex2jar falhou em " + n)
                errs = [l for l in (r.stdout + r.stderr).splitlines() if "error" in l.lower()]
                if errs:
                    print("  avisos do dex2jar: %d (detalhes em %s.log)" % (len(errs), jar))
                    open(jar + ".log", "w", encoding="utf-8").write(r.stdout + r.stderr)
            # dex2jar drops ACC_SYNTHETIC (fields) and synthetic/bridge/varargs (methods):
            # put back the dex's flags (Gson skips synthetic this$0 on Android)
            import dex_flags_restore
            dex_files = []
            for n in dexes:
                dex = os.path.join(work, n)
                if not os.path.exists(dex):
                    with open(dex, "wb") as o:
                        o.write(zf.read(n))
                dex_files.append(dex)
            for jar in apk_jars:
                fixed = dex_flags_restore.restore(jar, dex_files)
                if fixed:
                    print("flags do dex restauradas em %s: %d membros" % (os.path.basename(jar), fixed))

        # with the framework host only: the rewritten classes call dur.android.AndroidPaths
        loaded = android_path_jars(jdk, apk_jars, os.path.join(jdir, "apk-android")) if package else apk_jars
        classpath += [os.path.relpath(j, run) for j in loaded]
        if package and len(apk_jars) > 1:
            overlay = os.path.join(jdir, "unityrecomp-multidex.jar")
            if build_multidex_overlay(jdk, apk_jars, overlay):
                classpath.insert(0, os.path.relpath(overlay, run))

    cfg = ["# Android compatibility layer (tools/java_runtime.py)",
           # the game folder's own Java runtime (jlink of the JDK): no Java install needed to play
           "jvm=" + os.path.relpath(game_runtime(jdk, os.path.join(jdir, "runtime")), run),
           "classpath=" + ";".join(classpath),
           "home=java\\home"] + ([
           "properties=java\\android.properties",
           # the app's private storage, inside the game folder (isolated per copy)
           "android_data=userdata\\android\\" + package,
           "package=" + package,
           # the system partition (fonts) and the graphics/SQLite natives of the framework
           "android_root=" + os.path.relpath(system_dir, run),
           "android_nativeruntime=" + os.path.relpath(nrt_dir, run)] if package else []) + [
           "option=-Xrs",
           "option=-Dfile.encoding=UTF-8",
           "option=-Djava.awt.headless=true"]
    if "--no-apk" not in sys.argv:
        # bytecode converted from dex is not always accepted by the verifier
        cfg += ["option=-XX:+UnlockDiagnosticVMOptions", "option=-XX:-BytecodeVerificationRemote"]
    pipeline = os.path.join(g, "pipeline.json")
    if package and os.path.isfile(pipeline):
        with open(pipeline, encoding="utf-8") as f:
            game_config = json.load(f)
        # UnityMain is a Looper thread on every device, so Java code called from C# may create
        # Handlers on it (HostRuntime.prepareGameThread). "java_game_looper": false turns it off.
        if game_config.get("java_game_looper", True) and not game_config.get("java_unity_looper"):
            cfg.append("option=-Ddur.java.gameLooper=true")
        if game_config.get("java_activity_oncreate"):
            cfg.append("option=-Ddur.java.activityOnCreate=true")  # HostRuntime.runActivityOnCreate
        if game_config.get("java_unity_looper"):
            cfg.append("option=-Ddur.java.unityLooper=true")
        if game_config.get("android_application_data_path"):
            cfg.append("application_data_path=" + info["apk"].replace(os.sep, "/"))
    open(os.path.join(run, "unityrecomp_java.cfg"), "w", encoding="utf-8").write("\n".join(cfg) + "\n")
    print("camada de compatibilidade Android pronta: %s (%d entradas no classpath)" % (os.path.join(run, "unityrecomp_java.cfg"), len(classpath)))


if __name__ == "__main__":
    main()
