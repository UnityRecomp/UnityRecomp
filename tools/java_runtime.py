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
                   ("android.content.pm.PackageManager", "android.content.pm.DurPackageManagerBase"),
                   # binder services of the host (HostServiceManager): AIDL Stub classes
                   ("android.os.IServiceManager$Stub", "dur.android.gen.DurServiceManagerBase"),
                   ("android.os.storage.IStorageManager$Stub", "dur.android.gen.DurStorageManagerBase"),
                   ("android.app.usage.IStorageStatsManager$Stub", "dur.android.gen.DurStorageStatsManagerBase"),
                   ("android.content.pm.IPackageManager$Stub", "dur.android.gen.DurIPackageManagerBase"))


def build_host_jar(jdk, android_jar, out_jar):
    """dur.android host classes (recomp/jni/java), compiled against android-all,
    with the generated bases (every abstract framework method reports itself)."""
    src = os.path.join(ROOT, "recomp", "jni", "java")
    gen_src = os.path.join(ROOT, "recomp", "jni", "java_gen")
    javas = [os.path.join(dp, f) for dp, _, fs in os.walk(src) for f in fs if f.endswith(".java")]
    gens = [os.path.join(dp, f) for dp, _, fs in os.walk(gen_src) for f in fs if f.endswith(".java")]
    deps = [os.path.join(ROOT, "downloads", f) for f in ROBOLECTRIC_DEPS]
    asm = os.path.join(ROOT, "downloads", ASM_JAR)
    missing = [d for d in deps + [asm] if not os.path.isfile(d)]
    if missing:
        raise SystemExit("Dependências Java ausentes: " + ", ".join(missing))
    newest = max(os.path.getmtime(j) for j in javas + gens + deps + [asm, android_jar, os.path.abspath(__file__)])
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
                        android_jar, classes], check=True)
        tmp = os.path.join(build, "host.jar")
        subprocess.run([jar, "cf", tmp, "-C", classes, "."], check=True)
        os.replace(tmp, out_jar)
    print("host do framework Android compilado:", out_jar)


def android_path_jars(jdk, apk_jars, out_dir):
    """The APK's dex JARs with java.io.File's separator-dependent members linked to
    dur.android.AndroidPaths ('/' as on Android: zip entry and asset names built
    with File stay valid on Windows). java_gen AndroidPathsRewriter; the dex2jar
    output is kept as is. Returns the rewritten JARs, in the same order."""
    source = os.path.join(ROOT, "recomp", "jni", "java_gen", "dur", "android", "gen", "AndroidPathsRewriter.java")
    asm = os.path.join(ROOT, "downloads", ASM_JAR)
    os.makedirs(out_dir, exist_ok=True)
    outs = [os.path.join(out_dir, os.path.basename(j)) for j in apk_jars]
    stale = [(j, o) for j, o in zip(apk_jars, outs) if not os.path.exists(o) or
             os.path.getmtime(o) < max(os.path.getmtime(j), os.path.getmtime(source), os.path.getmtime(asm))]
    if stale:
        with tempfile.TemporaryDirectory(prefix="android-paths-") as work:
            subprocess.run([os.path.join(jdk, "bin", "javac.exe"), "-encoding", "UTF-8", "-cp", asm, "-d", work, source],
                           check=True)
            for j, o in stale:
                subprocess.run([os.path.join(jdk, "bin", "java.exe"), "-cp", os.pathsep.join([work, asm]),
                                "dur.android.gen.AndroidPathsRewriter", j, o], check=True)
    return outs


def write_app_json(g, path):
    """java/app.json: what the app's manifest declares (HostApp / HostPackageManager)."""
    import android_manifest
    apk, _ = apk_with_dex(g)
    info = android_manifest.apk_app_info(apk)
    info["apk"] = os.path.abspath(apk)
    json.dump(info, open(path, "w", encoding="utf-8"), indent=1, ensure_ascii=False, default=str)
    return info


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
        classpath += [os.path.relpath(host, run), os.path.relpath(dst, run)]
        for dep in ROBOLECTRIC_DEPS:
            local = os.path.join(jdir, "android", dep)
            source = os.path.join(dl, dep)
            if not os.path.isfile(local) or os.path.getmtime(local) != os.path.getmtime(source):
                shutil.copy2(source, local)
            classpath.append(os.path.relpath(local, run))
        android_properties(os.path.basename(dst), os.path.join(jdir, "android.properties"))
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
        # with the framework host only: the rewritten classes call dur.android.AndroidPaths
        loaded = android_path_jars(jdk, apk_jars, os.path.join(jdir, "apk-android")) if package else apk_jars
        classpath += [os.path.relpath(j, run) for j in loaded]

    cfg = ["# Android compatibility layer (tools/java_runtime.py)",
           # the game folder's own Java runtime (jlink of the JDK): no Java install needed to play
           "jvm=" + os.path.relpath(game_runtime(jdk, os.path.join(jdir, "runtime")), run),
           "classpath=" + ";".join(classpath),
           "home=java\\home"] + ([
           "properties=java\\android.properties",
           # the app's private storage, inside the game folder (isolated per copy)
           "android_data=userdata\\android\\" + package,
           "package=" + package] if package else []) + [
           "option=-Xrs",
           "option=-Dfile.encoding=UTF-8",
           "option=-Djava.awt.headless=true"]
    if "--no-apk" not in sys.argv:
        # bytecode converted from dex is not always accepted by the verifier
        cfg += ["option=-XX:+UnlockDiagnosticVMOptions", "option=-XX:-BytecodeVerificationRemote"]
    open(os.path.join(run, "unityrecomp_java.cfg"), "w", encoding="utf-8").write("\n".join(cfg) + "\n")
    print("camada de compatibilidade Android pronta: %s (%d entradas no classpath)" % (os.path.join(run, "unityrecomp_java.cfg"), len(classpath)))


if __name__ == "__main__":
    main()
