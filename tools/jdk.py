"""Finds an installed JDK (17+) for the in-process Java VM of the Android
compatibility layer: jvm.dll to load at run time, jni.h to build against.
Order: DUR_JDK, JAVA_HOME, java on PATH, the usual install folders."""
import glob, os, re, shutil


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
    for pat in (r"C:\Program Files\Microsoft\jdk-*", r"C:\Program Files\Eclipse Adoptium\jdk-*",
                r"C:\Program Files\Java\jdk*", r"C:\Program Files\Zulu\zulu-*", r"C:\Program Files\Android\Android Studio\jbr"):
        cands += sorted(glob.glob(pat), reverse=True)
    for c in cands:
        if _ok(c):
            return os.path.abspath(c)
    return None


if __name__ == "__main__":
    print(find_jdk() or "no JDK 17+ found")
