"""Automated tests of the Android compatibility layer (recomp/jni), without any
game: compiles tests/jni/*.java with javac and the bridge with a fake managed
side, runs every AndroidJNI icall by the name games resolve.
usage: python -I tools/test_jni.py      (run from tools\vsenv.cmd, or dur.bat test-jni)"""
import glob, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from jdk import find_jdk


def main():
    jdk = find_jdk()
    if not jdk:
        raise SystemExit("JDK 17+ não encontrado (defina DUR_JDK)")
    out = os.path.join(ROOT, "build", "tests", "jni")
    classes = os.path.join(out, "classes")
    os.makedirs(classes, exist_ok=True)
    tests = os.path.join(ROOT, "tests", "jni")
    javas = sorted(glob.glob(os.path.join(tests, "*.java")))
    subprocess.run([os.path.join(jdk, "bin", "javac.exe"), "-encoding", "UTF-8", "-d", classes] + javas, check=True)
    jni = os.path.join(ROOT, "recomp", "jni")
    srcs = [os.path.join(tests, "jni_bridge_test.cpp"), os.path.join(tests, "managed_fake.cpp"),
            os.path.join(jni, "jni_icalls.cpp"), os.path.join(jni, "jvm_host.cpp")]
    exe = os.path.join(out, "jni_bridge_test.exe")
    r = subprocess.run(["cl.exe", "/nologo", "/EHsc", "/std:c++17", "/utf-8", "/O1", "/MT", "/DNOMINMAX",
                        "/I" + os.path.join(jdk, "include"), "/I" + os.path.join(jdk, "include", "win32"), "/I" + jni,
                        "/Fo" + out + os.sep, "/Fe" + exe] + srcs, capture_output=True, text=True)
    if r.returncode:
        print(r.stdout[-4000:], r.stderr[-2000:])
        raise SystemExit("compilação dos testes falhou")
    names = os.path.join(tests, "icalls_used_by_games.txt")
    print("== camada 1: AndroidJNI -> JVM")
    run = subprocess.run([exe, os.path.join(jdk, "bin", "server", "jvm.dll"), classes, names])
    failed = run.returncode != 0

    # layer 3: AOSP framework (android-all) on the host natives + dur.android host
    import java_runtime
    android_all = os.path.join(ROOT, "downloads", os.path.basename(java_runtime.ANDROID_ALL))
    if not os.path.exists(android_all):
        print("== camada 3: pulada (rode dur.bat jvm JOGO uma vez para baixar o android-all)")
        sys.exit(1 if failed else 0)
    print("== camada 3: framework Android no host")
    import native_deps
    native_deps.webview2_sdk()  # WebView2.h for android_webview.cpp
    host_jar = os.path.join(out, "unityrecomp-android-host.jar")
    java_runtime.build_host_jar(jdk, android_all, host_jar)
    probe_classes = os.path.join(out, "probe_classes")
    os.makedirs(probe_classes, exist_ok=True)
    subprocess.run([os.path.join(jdk, "bin", "javac.exe"), "-encoding", "UTF-8", "-nowarn", "-cp",
                    android_all + os.pathsep + host_jar, "-d", probe_classes,
                    os.path.join(tests, "android", "AndroidHostProbe.java"),
                    os.path.join(tests, "android", "LocalFrameworkProbe.java")], check=True)
    props = os.path.join(out, "android.properties")
    java_runtime.android_properties(os.path.basename(android_all), props)
    exe3 = os.path.join(out, "android_host_test.exe")
    r = subprocess.run(["cl.exe", "/nologo", "/EHsc", "/std:c++17", "/utf-8", "/O1", "/MT", "/DNOMINMAX",
                        "/I" + os.path.join(jdk, "include"), "/I" + os.path.join(jdk, "include", "win32"), "/I" + jni,
                        "/Fo" + out + os.sep, "/Fe" + exe3, os.path.join(tests, "android_host_test.cpp"),
                        os.path.join(tests, "managed_fake.cpp"), os.path.join(jni, "android_natives.cpp"),
                        os.path.join(jni, "jvm_host.cpp"),
                        # Android native runtime glue merged from UNO (graphics, software dialog window,
                        # WebView -> WebView2); linked as in build_gameassembly.py
                        os.path.join(jni, "android_graphics.cpp"), os.path.join(jni, "android_dialog_window.cpp"),
                        os.path.join(jni, "android_webview.cpp"),
                        os.path.join(jni, "local_parcel.cpp"),
                        "user32.lib", "gdi32.lib", "advapi32.lib", "ole32.lib", "oleaut32.lib", "shell32.lib"],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stdout[-4000:], r.stderr[-2000:])
        raise SystemExit("compilação do teste da camada 3 falhou")
    import re
    m = re.search(r"android-all-(\d+)-", android_all)
    release = m.group(1) if m else "14"
    sdk = {"9": 28, "10": 29, "11": 30, "12": 31, "13": 33, "14": 34, "15": 35, "16": 36}.get(release, 34)
    data = os.path.join(out, "android_data")
    cp = os.pathsep.join([host_jar, android_all, probe_classes])
    run3 = subprocess.run([exe3, os.path.join(jdk, "bin", "server", "jvm.dll"), cp, props, data, str(sdk), release,
                           "--local-parcel"])
    failed = failed or run3.returncode != 0
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
