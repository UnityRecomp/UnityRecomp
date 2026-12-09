"""JDK for the in-process Java VM of the Android compatibility layer
(recomp/jni): jni.h to build GameAssembly against, javac/jar/jlink for the
host classes, and a private Java runtime copied into each game folder.

find_jdk()    an installed JDK 17+: DUR_JDK, JAVA_HOME, java on PATH, the usual
              install folders, then the project's own ext/ (see ensure_jdk)
ensure_jdk()  find_jdk(), or downloads the official Microsoft Build of OpenJDK 21
              (zip, no installer, nothing written outside the project) into ext/
game_runtime(jdk, dest)
              a Java runtime image for one game (jlink, Java SE modules + what
              the Android host uses), so the game folder runs with no Java
              installed on the machine; rebuilt only when the JDK changes

usage: python -I jdk.py [--ensure]
"""
import glob, os, re, shutil, subprocess, urllib.request, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXT = os.path.join(ROOT, "ext")
# official Microsoft Build of OpenJDK (https://learn.microsoft.com/java/openjdk/download)
JDK_URL = "https://aka.ms/download-jdk/microsoft-jdk-21-windows-x64.zip"
# Java SE (what Android's libcore offers: java.*, javax.*, org.w3c/xml) plus the JDK
# modules the Android host classes and converted APK code reach (sun.misc.Unsafe,
# com.sun.management, charsets, locale data for java.util.Locale, zip file system, EC crypto)
RUNTIME_MODULES = ("java.se", "jdk.unsupported", "jdk.management", "jdk.charsets", "jdk.localedata",
                   "jdk.zipfs", "jdk.crypto.ec", "jdk.crypto.mscapi", "jdk.net", "jdk.naming.dns",
                   "jdk.xml.dom", "jdk.httpserver")


def _version(home):
    try:
        m = re.search(r'JAVA_VERSION="(\d+)', open(os.path.join(home, "release"), encoding="utf-8", errors="replace").read())
        return int(m.group(1)) if m else 0
    except OSError:
        return 0


def _ok(home):
    return (home and os.path.exists(os.path.join(home, "bin", "server", "jvm.dll"))
            and os.path.exists(os.path.join(home, "include", "jni.h")) and _version(home) >= 17)


def find_jdk():
    cands = [os.environ.get("DUR_JDK"), os.environ.get("JAVA_HOME")]
    j = shutil.which("java")
    if j:
        cands.append(os.path.dirname(os.path.dirname(os.path.realpath(j))))
    program_files = os.environ.get("ProgramW6432") or os.environ.get("ProgramFiles")
    if program_files:
        for pattern in ("Microsoft/jdk-*", "Eclipse Adoptium/jdk-*", "Java/jdk*", "Zulu/zulu-*",
                        "Android/Android Studio/jbr"):
            cands += sorted(glob.glob(os.path.join(program_files, pattern)), reverse=True)
    cands += sorted(glob.glob(os.path.join(EXT, "jdk-*")), reverse=True)
    for c in cands:
        if _ok(c):
            return os.path.abspath(c)
    return None


def ensure_jdk():
    jdk = find_jdk()
    if jdk:
        return jdk
    dl = os.path.join(ROOT, "downloads")
    os.makedirs(dl, exist_ok=True)
    z = os.path.join(dl, "microsoft-jdk-21-windows-x64.zip")
    if not (os.path.exists(z) and zipfile.is_zipfile(z)):
        print("baixando o JDK 21 oficial da Microsoft:", JDK_URL)
        tmp = z + ".part"
        with urllib.request.urlopen(JDK_URL) as r, open(tmp, "wb") as o:
            shutil.copyfileobj(r, o, 1 << 20)
        os.replace(tmp, z)
    os.makedirs(EXT, exist_ok=True)
    with zipfile.ZipFile(z) as zf:
        top = {n.split("/")[0] for n in zf.namelist()}
        zf.extractall(EXT)
    jdk = find_jdk()
    if not jdk:
        raise SystemExit("o JDK baixado (%s) não tem jvm.dll/jni.h" % ", ".join(sorted(top)))
    print("JDK pronto:", jdk)
    return jdk


def game_runtime(jdk, dest):
    """Java runtime image for one game folder; returns its jvm.dll."""
    jvm = os.path.join(dest, "bin", "server", "jvm.dll")
    stamp = os.path.join(dest, "unityrecomp_jdk.txt")
    want = "%s|%s" % (os.path.normcase(jdk), ",".join(RUNTIME_MODULES))
    if os.path.exists(jvm) and os.path.exists(stamp) and open(stamp, encoding="utf-8").read() == want:
        return jvm
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    jmods = os.path.join(jdk, "jmods")
    if os.path.isdir(jmods):
        mods = [m for m in RUNTIME_MODULES if os.path.exists(os.path.join(jmods, m + ".jmod"))]
        subprocess.run([os.path.join(jdk, "bin", "jlink.exe"), "--module-path", jmods,
                        "--add-modules", ",".join(mods), "--strip-debug", "--no-man-pages",
                        "--no-header-files", "--output", dest], check=True)
    else:  # a JDK without jmods: copy its runtime as is
        shutil.copytree(jdk, dest, ignore=shutil.ignore_patterns("jmods", "include", "src.zip", "demo", "man"))
    open(stamp, "w", encoding="utf-8").write(want)
    print("runtime Java do jogo:", dest)
    return jvm


if __name__ == "__main__":
    import sys
    print((ensure_jdk() if "--ensure" in sys.argv else find_jdk()) or "no JDK 17+ found")
