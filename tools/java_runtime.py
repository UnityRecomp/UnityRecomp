"""Android compatibility layer for one game (dur.bat jvm GAME):

  layer 1  the installed JDK runs UnityEngine.AndroidJNI in-process (recomp/jni)
  layer 2  the APK's own Java code: classes*.dex converted to jars with dex2jar
           (pxb1988/dex2jar release, GitHub), read from the original APK only
  layer 3  the Android framework for the JVM: Robolectric's android-all jar
           (AOSP framework classes, Maven Central)

Writes run/GAME/unityrecomp_java.cfg (read by the game at start) with the class path
in Android's order (framework, then the app), and a private user.home/tmp for
the VM inside run/GAME/java/home, so the test copy keeps its data to itself.

usage: python -I java_runtime.py GAME [--no-framework] [--no-apk]
"""
import json, os, shutil, subprocess, sys, urllib.request, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from jdk import find_jdk

DEX2JAR = ("https://github.com/pxb1988/dex2jar/releases/download/v2.4/dex-tools-v2.4.zip", "dex-tools-v2.4")
ANDROID_ALL = ("https://repo1.maven.org/maven2/org/robolectric/android-all/14-robolectric-10818077/"
               "android-all-14-robolectric-10818077.jar")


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


def build_host_jar(jdk, android_jar, out_jar):
    """dur.android host classes (recomp/jni/java), compiled against android-all."""
    src = os.path.join(ROOT, "recomp", "jni", "java")
    javas = [os.path.join(dp, f) for dp, _, fs in os.walk(src) for f in fs if f.endswith(".java")]
    newest = max(os.path.getmtime(j) for j in javas)
    if os.path.exists(out_jar) and os.path.getmtime(out_jar) >= newest:
        return
    classes = os.path.join(ROOT, "build", "android_host_classes")
    shutil.rmtree(classes, ignore_errors=True)
    subprocess.run([os.path.join(jdk, "bin", "javac.exe"), "-encoding", "UTF-8", "-nowarn", "-cp", android_jar,
                    "-d", classes] + javas, check=True)
    subprocess.run([os.path.join(jdk, "bin", "jar.exe"), "cf", out_jar, "-C", classes, "."], check=True)
    print("host do framework Android compilado:", out_jar)


def apk_with_dex(game_dir):
    """The original APK that holds classes*.dex (the base APK next to a split)."""
    src = open(os.path.join(game_dir, "origem.txt"), encoding="utf-8").read().strip()
    cands = [src]
    if src.lower().endswith(".apk"):
        folder = os.path.dirname(src)
        cands += [os.path.join(folder, f) for f in sorted(os.listdir(folder)) if f.lower().endswith(".apk")]
    for c in cands:
        if os.path.exists(c) and zipfile.is_zipfile(c):
            with zipfile.ZipFile(c) as z:
                dex = sorted((n for n in z.namelist() if "/" not in n and n.startswith("classes") and n.endswith(".dex")),
                             key=lambda n: int(n[7:-4] or 1))
                if dex:
                    return c, dex
    raise SystemExit("nenhum APK com classes*.dex a partir de " + src)


def main():
    game = sys.argv[1]
    g = os.path.join(ROOT, "jogos", game)
    run = os.path.join(ROOT, "run", game)
    if not os.path.exists(os.path.join(run, game + ".exe")):
        raise SystemExit("rode antes: dur.bat dados " + game)
    jdk = find_jdk()
    if not jdk:
        raise SystemExit("JDK 17+ não encontrado (instale um ou defina DUR_JDK)")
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
        android_properties(os.path.basename(dst), os.path.join(jdir, "android.properties"))
        mf = os.path.join(g, "apk", "AndroidManifest.xml")
        if os.path.exists(mf):
            package = manifest_package(open(mf, "rb").read())
        if not package:
            apk, _ = apk_with_dex(g)
            with zipfile.ZipFile(apk) as zf:
                package = manifest_package(zf.read("AndroidManifest.xml"))
        print("pacote Android:", package)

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
        with zipfile.ZipFile(apk) as zf:
            for n in dexes:
                jar = os.path.join(out, n[:-4] + ".jar")
                classpath.append(os.path.relpath(jar, run))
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

    cfg = ["# Android compatibility layer (tools/java_runtime.py)",
           "jvm=" + os.path.join(jdk, "bin", "server", "jvm.dll"),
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
