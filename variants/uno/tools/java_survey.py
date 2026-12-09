"""Survey of the Android Java a Unity IL2CPP game reaches from C# (static).

For every managed method it finds the string literals it uses (IL2CPP metadata
usages) and the calls it makes into Unity's Java bridge (AndroidJavaObject,
AndroidJavaClass, AndroidJNI, AndroidJNIHelper, AndroidJavaProxy, including
generic instances such as CallStatic<T>). Literals that are Java class names
and JNI signatures identify what it calls; the method and field names come from
the same methods. Each Java class is classified against the dex files of the
original APK (read only):

  framework  android.* / java.* ... not in the APK: Android platform API
  apk        defined in the APK's classes*.dex (SDK or game Java code)
  missing    neither (optional / reflection / other build)

Output: jogos/GAME/java_survey.json and java_survey.md, grouped by the C# side
(SDK namespace) that makes the calls, with the size in classes of the Java
packages involved.

usage: python -I java_survey.py GAME_DIR
"""
import bisect, collections, json, os, re, struct, sys, zipfile
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from il2cpp_metadata import Metadata, RelocatedImage
from il2cpp_versions import layout

BRIDGE_CLASSES = {"AndroidJavaObject", "AndroidJavaClass", "AndroidJNI", "AndroidJNIHelper", "_AndroidJNIHelper",
                  "AndroidJavaProxy", "AndroidJavaRunnable", "AndroidJNISafe", "AndroidReflection"}
# package.Class (Java convention: lowercase packages, class starting uppercase); keeps
# domains (privacy.example.com) and product ids (com.game.coinpack.a) out
JAVA_CLASS = re.compile(r"^[a-z][a-z0-9_]*(\.[a-z_][a-z0-9_]*)+\.[A-Z][A-Za-z0-9_$]*$")
JAVA_CLASS_SLASH = re.compile(r"^[a-z][a-z0-9_]*(/[a-z_][a-z0-9_]*)+/[A-Z][A-Za-z0-9_$]*$")
# instructions that write no general register (stores, compares, branches, barriers)
NO_DEST_PREFIX = ("st", "cmp", "cmn", "tst", "cbz", "cbnz", "tbz", "tbnz", "prfm", "dmb", "dsb", "isb", "nop",
                  "fcmp", "ccmp", "ccmn", "brk", "hint")
JNI_SIG = re.compile(r"^\((\[*([VZBCSIJFD]|L[A-Za-z0-9_/$]+;))*\)\[*([VZBCSIJFD]|L[A-Za-z0-9_/$]+;)$")
IDENT = re.compile(r"^[A-Za-z_$][A-Za-z0-9_$]{1,63}$")
FILE_EXT = re.compile(r"\.(json|png|jpg|txt|xml|bundle|asset|prefab|dll|so|html|js|css|mp3|wav|ogg|unity3d|bytes)$", re.I)
FRAMEWORK = ("android.", "java.", "javax.", "dalvik.", "org.json.", "org.w3c.", "org.xml.", "org.apache.http.")


def uleb(d, p):
    r = s = 0
    while True:
        b = d[p]
        p += 1
        r |= (b & 0x7F) << s
        s += 7
        if b < 0x80:
            return r, p


def dex_classes(dex):
    """Class names defined in a dex file."""
    sids, sidoff, tsz, toff = struct.unpack_from("<IIII", dex, 0x38)
    csz, coff = struct.unpack_from("<II", dex, 0x60)

    def string(i):
        off = struct.unpack_from("<I", dex, sidoff + 4 * i)[0]
        n, p = uleb(dex, off)
        return dex[p:dex.index(b"\0", p)].decode("utf-8", "replace")
    out = set()
    for i in range(csz):
        cls = struct.unpack_from("<I", dex, coff + 32 * i)[0]
        desc = string(struct.unpack_from("<I", dex, toff + 4 * cls)[0])
        if desc.startswith("L") and desc.endswith(";"):
            out.add(desc[1:-1].replace("/", "."))
    return out


def apk_java_classes(source):
    """Defined Java classes of the original APK / XAPK / APKS (all splits)."""
    classes = set()
    if not source or not os.path.exists(source):
        return None
    with zipfile.ZipFile(source) as z:
        names = z.namelist()
        dexes = [n for n in names if re.fullmatch(r"classes\d*\.dex", n)]
        for n in dexes:
            classes |= dex_classes(z.read(n))
        for n in names:
            if n.lower().endswith(".apk"):
                import io
                with zipfile.ZipFile(io.BytesIO(z.read(n))) as zi:
                    for m in zi.namelist():
                        if re.fullmatch(r"classes\d*\.dex", m):
                            classes |= dex_classes(zi.read(m))
    if not classes and source.lower().endswith(".apk"):
        # a split APK (config.*.apk) has no dex: the base APK sits next to it
        folder = os.path.dirname(source)
        for f in sorted(os.listdir(folder)):
            p = os.path.join(folder, f)
            if f.lower().endswith(".apk") and p != source:
                with zipfile.ZipFile(p) as z:
                    for n in z.namelist():
                        if re.fullmatch(r"classes\d*\.dex", n):
                            classes |= dex_classes(z.read(n))
    return classes


def main():
    g = os.path.abspath(sys.argv[1])
    cfg = json.load(open(os.path.join(g, "pipeline.json")))
    so = cfg["so"]
    meta_path = os.path.join(cfg["apk_root"], "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    img = RelocatedImage(so)
    md = Metadata(meta_path)
    L = md.L
    cr, mr = int(cfg["code_registration"], 16), int(cfg["metadata_registration"], 16)

    # string literals
    lits_tab = md.table("stringLiteral", "<Ii")
    lbase = md.h["stringLiteralData"][0]

    def literal(i):
        n, off = lits_tab[i]
        return md.d[lbase + off:lbase + off + n].decode("utf-8", "replace")

    # metadata usage slots holding string literals
    slots = {}
    if md.version >= 27:
        # encoded token in place: (type << 29) | (index << 1) | 1, type 5 = string literal
        for sec in (".data", ".data.rel.ro"):
            if sec not in img.sections:
                continue
            a0, a1 = img.sections[sec]
            raw = img.read(a0, a1 - a0)
            for k in range(0, len(raw) - 7, 8):
                v = struct.unpack_from("<Q", raw, k)[0]
                if v & 1 and v < 1 << 32 and (v >> 29) == 5:
                    idx = (v & 0x1FFFFFFE) >> 1
                    if idx < len(lits_tab):
                        slots[a0 + k] = idx
    else:
        # v24: metadataUsagePairs (destination slot index, encoded source), slots in MetadataRegistration
        nus, usp = img.u32(mr + 112), img.ptr(mr + 120)
        for dest, enc in md.table("metadataUsagePairs", "<II"):
            if (enc >> 29) == 5 and dest < nus:
                slots[img.ptr(usp + 8 * dest)] = enc & 0x1FFFFFFF
    print("string literals: %d, literal slots in the image: %d" % (len(lits_tab), len(slots)))

    # managed methods and Java bridge entry points (incl. generic instances)
    methods = json.load(open(os.path.join(g, "methods.json")))
    funcs = {f["addr"]: f["size"] for f in json.load(open(os.path.join(g, "functions.json")))["functions"]}
    bridge = {m["addr"] for m in methods if m["name"].split("::")[0].split(".")[-1] in BRIDGE_CLASSES}
    tdfmt, TD = L["typedef"]
    mdfmt, MD = L["method"]
    typedefs = md.table("typeDefinitions", tdfmt)
    mdefs = md.table("methods", mdfmt)
    gm_n, gm_p = img.u32(cr + L["code"]["generic"][0]), img.ptr(cr + L["code"]["generic"][1])
    gt_n, gt_p = struct.unpack("<i", img.read(mr + 32, 4))[0], img.ptr(mr + 40)
    ms_p = img.ptr(mr + 72)
    gstride = 16 if md.version >= 27 else 12
    generic_names = {}
    for i in range(gt_n):
        spec, midx = struct.unpack("<ii", img.read(gt_p + gstride * i, 8))
        if not 0 <= midx < gm_n:
            continue
        p = img.ptr(gm_p + 8 * midx)
        mdef = struct.unpack("<i", img.read(ms_p + 12 * spec, 4))[0]
        if not p or not 0 <= mdef < len(mdefs):
            continue
        cls = md.string(typedefs[mdefs[mdef][1]][TD["name"]])
        generic_names[p] = cls + "::" + md.string(mdefs[mdef][MD["name"]]) + "<>"
        if cls in BRIDGE_CLASSES:
            bridge.add(p)
    print("Java bridge entry points: %d (generic instances included)" % len(bridge))

    # scan every managed method: literal slots used, bridge calls
    cs = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    pages = {s & ~0xFFF for s in slots}
    # literal globals with default visibility are reached through the GOT:
    # adrp + ldr of the GOT entry gives the literal slot's address
    got = {}
    for sec in (".got", ".got.plt"):
        if sec in img.sections:
            g0, g1 = img.sections[sec]
            for a in range(g0, g1, 8):
                v = img.ptr(a)
                if v in slots:
                    got[a] = v
    pages |= {a & ~0xFFF for a in got}
    per_method = []
    for m in methods:
        a = m["addr"]
        size = funcs.get(a)
        if not size or m["name"].split("::")[0].split(".")[-1] in BRIDGE_CLASSES:
            continue
        regs, used, calls = {}, [], 0
        for _, _, mn, op in cs.disasm_lite(img.read(a, size), a):
            ops = [x.strip("[]! ") for x in op.split(",")]
            dest = ops[0].replace("w", "x", 1) if ops and ops[0][:1] == "w" else (ops[0] if ops else "")
            if mn == "adrp":
                v = int(ops[1][1:], 16)
                if v in pages:
                    regs[dest] = v
                else:
                    regs.pop(dest, None)
                continue
            if mn in ("ldr", "add") and regs and len(ops) >= 3 and ops[1] in regs and ops[2].startswith("#"):
                s = regs[ops[1]] + int(ops[2][1:], 16)
                if mn == "ldr" and s in got:
                    s = got[s]
                if s in slots:
                    used.append(slots[s])
            elif mn in ("bl", "b") and op.startswith("#0x") and int(op[1:], 16) in bridge:
                calls += 1
            if mn in ("bl", "blr"):
                for r in [r for r in regs if r[1:].isdigit() and int(r[1:]) <= 18]:
                    regs.pop(r)  # caller-saved registers do not survive a call
            elif not (mn.startswith(NO_DEST_PREFIX) or mn in ("b", "br", "ret") or mn.startswith("b.")):
                regs.pop(dest, None)
                if mn in ("ldp", "ldpsw") and len(ops) > 1:
                    regs.pop(ops[1].replace("w", "x", 1), None)
        lits = [literal(i) for i in dict.fromkeys(used)]
        jc = [x for x in lits if (JAVA_CLASS.match(x) or JAVA_CLASS_SLASH.match(x)) and not FILE_EXT.search(x)]
        sigs = [x for x in lits if JNI_SIG.match(x)]
        if calls or jc or sigs:
            idents = [x for x in lits if IDENT.match(x) and x not in jc]
            per_method.append({"method": m["sig"], "bridge_calls": calls,
                               "java_classes": [x.replace("/", ".") for x in jc], "signatures": sigs,
                               "names": idents})
    print("managed methods reaching Java: %d" % len(per_method))

    # classify Java classes against the APK
    src = open(os.path.join(g, "origem.txt"), encoding="utf-8").read().strip() if os.path.exists(os.path.join(g, "origem.txt")) else None
    apk = apk_java_classes(src)
    print("Java classes defined in the APK dex files: %s" % (len(apk) if apk is not None else "APK original não encontrado"))

    def kind(c):
        base = c.split("$")[0]
        if apk is not None and (c in apk or base in apk):
            return "apk"
        if c.startswith(FRAMEWORK):
            return "framework"
        return "missing" if apk is not None else "?"

    def group(sig):
        cls = sig.split("::")[0]
        parts = cls.split(".")
        if len(parts) == 1:
            n = parts[0].split("/")[0]
            for pre in ("MaxSdk", "MaxCmp", "AppLovin", "Firebase", "GoogleMobileAds", "Imangi", "Unity", "Android"):
                if n.startswith(pre):
                    return pre + "*"
            return "(jogo, sem namespace)"
        return ".".join(parts[:2]) if parts[0] in ("UnityEngine", "Unity", "Firebase", "Google", "GoogleMobileAds") else parts[0]

    groups = collections.defaultdict(lambda: {"methods": [], "classes": collections.Counter(), "names": collections.Counter()})
    for pm in per_method:
        gr = groups[group(pm["method"])]
        gr["methods"].append(pm)
        for c in pm["java_classes"]:
            gr["classes"][c] += 1
        if pm["java_classes"] or pm["signatures"] or pm["bridge_calls"]:
            for n in pm["names"]:
                gr["names"][n] += 1
    all_classes = sorted({c for pm in per_method for c in pm["java_classes"]})
    pkg_size = collections.Counter()
    if apk:
        for c in apk:
            pkg_size[".".join(c.split(".")[:3])] += 1
    packages = collections.Counter()
    for c in all_classes:
        if kind(c) == "apk":
            packages[".".join(c.split(".")[:3])] += 1

    out = {"apk_classes": len(apk) if apk is not None else None,
           "java_classes": {c: kind(c) for c in all_classes},
           "apk_packages_reached": {p: {"referenced": n, "classes_in_apk": pkg_size.get(p, 0)} for p, n in packages.most_common()},
           "groups": {k: {"methods": [pm["method"] for pm in v["methods"]], "java_classes": dict(v["classes"]),
                          "names": [n for n, _ in v["names"].most_common(60)]} for k, v in groups.items()},
           "methods": per_method}
    json.dump(out, open(os.path.join(g, "java_survey.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)

    k = collections.Counter(kind(c) for c in all_classes)
    lines = ["# Levantamento Java — %s" % os.path.basename(g), "",
             "Métodos C# que chegam ao Java: **%d**. Classes Java citadas: **%d** "
             "(framework Android: %d, no APK: %d, ausentes: %d). Classes no dex do APK: %s." % (
                 len(per_method), len(all_classes), k["framework"], k["apk"], k["missing"],
                 len(apk) if apk is not None else "?"), ""]
    lines += ["## Por origem no C#", "", "| Origem (C#) | métodos | classes Java | exemplos de classes | nomes chamados (amostra) |",
              "|---|---|---|---|---|"]
    for name, v in sorted(groups.items(), key=lambda kv: -len(kv[1]["methods"])):
        cl = ", ".join("`%s` (%s)" % (c, kind(c)) for c, _ in v["classes"].most_common(4))
        nm = ", ".join("`%s`" % n for n, _ in v["names"].most_common(10))
        lines.append("| %s | %d | %d | %s | %s |" % (name, len(v["methods"]), len(v["classes"]), cl, nm))
    lines += ["", "## Pacotes Java do APK alcançados", "", "| pacote | classes citadas | classes do pacote no APK |", "|---|---|---|"]
    for p, n in packages.most_common(40):
        lines.append("| `%s` | %d | %d |" % (p, n, pkg_size.get(p, 0)))
    lines += ["", "## APIs do framework Android citadas", ""]
    lines += ["* `%s`" % c for c in all_classes if kind(c) == "framework"]
    lines += ["", "## Classes ausentes do APK", ""]
    lines += ["* `%s`" % c for c in all_classes if kind(c) == "missing"]
    open(os.path.join(g, "java_survey.md"), "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("-> %s, %s" % (os.path.join(g, "java_survey.md"), os.path.join(g, "java_survey.json")))


if __name__ == "__main__":
    main()
