"""Java/JNI dependencies of an APK's native libraries (dur.bat experimental, priority 9). Read only.

    python -I tools/jni_inventory.py GAME_DIR APK OUT.json

For every lib/arm64-v8a/*.so: exported JNI entry points (Java_* symbols and JNI_OnLoad) and the
Java classes it names in JNI form (a/b/C strings, as FindClass/GetMethodID use them). Each
class is classified against the APK's classes*.dex (type descriptors La/b/C;):
  apk        defined in the APK (game/SDK Java)
  framework  android.*, java.*, javax.*, dalvik.*, org.json... (platform API)
  missing    neither (optional / other build / reflection)
"""
import json
import os
import re
import struct
import sys
import zipfile

CLS = re.compile(rb"(?<![\w/$])((?:android|java|javax|dalvik|com|org|net|io|kotlin|androidx)/[A-Za-z0-9_$]+(?:/[A-Za-z0-9_$]+)+)\0")
FRAMEWORK = ("android/", "java/", "javax/", "dalvik/", "org/json/", "org/xmlpull/", "org/w3c/", "org/xml/", "org/apache/http/")


def dynsyms(d):
    if d[:4] != b"\x7fELF" or d[4] != 2:
        return []
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", d, 0x3A)
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize) for i in range(shnum)]
    out = []
    for s in secs:
        if s[1] == 11:  # SHT_DYNSYM
            strtab = secs[s[6]]
            for i in range(s[5] // 24):
                name, info, _, shndx, value, _ = struct.unpack_from("<IBBHQQ", d, s[4] + i * 24)
                if shndx and name:
                    e = d.index(b"\0", strtab[4] + name)
                    out.append(d[strtab[4] + name:e].decode("latin1"))
    return out


def dex_classes(apk):
    names = set()
    with zipfile.ZipFile(apk) as z:
        for n in z.namelist():
            if re.fullmatch(r"classes\d*\.dex", n):
                d = z.read(n)
                for m in re.finditer(rb"L([A-Za-z0-9_$/]+);", d):
                    names.add(m.group(1).decode("latin1"))
    return names


def main():
    game_dir, apk, out = sys.argv[1:4]
    libdir = os.path.join(game_dir, "apk", "lib", "arm64-v8a")
    dex = dex_classes(apk)
    rep = {"dex_tipos": len(dex), "libs": {}}
    allc = {}
    for f in sorted(os.listdir(libdir)):
        d = open(os.path.join(libdir, f), "rb").read()
        syms = dynsyms(d)
        jni = sorted(s for s in syms if s.startswith("Java_") or s in ("JNI_OnLoad", "JNI_OnUnload"))
        classes = sorted(set(m.group(1).decode("latin1") for m in CLS.finditer(d)))
        for c in classes:
            allc.setdefault(c, []).append(f)
        rep["libs"][f] = {"jni_exports": len(jni), "jni_onload": "JNI_OnLoad" in jni,
                          "java_exemplos": jni[:15], "classes_java": len(classes)}
    cls = {}
    for c, libs in sorted(allc.items()):
        kind = "apk" if c in dex else "framework" if c.startswith(FRAMEWORK) else "missing"
        cls[c] = {"tipo": kind, "libs": libs}
    rep["classes"] = cls
    rep["resumo"] = {k: sum(1 for v in cls.values() if v["tipo"] == k) for k in ("apk", "framework", "missing")}
    json.dump(rep, open(out, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps(rep["resumo"]))
    for f, r in rep["libs"].items():
        print("  %-36s JNI exports %4d  OnLoad %-5s  classes Java %4d" % (f, r["jni_exports"], r["jni_onload"], r["classes_java"]))


if __name__ == "__main__":
    main()
