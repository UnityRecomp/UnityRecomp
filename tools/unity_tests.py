"""Automated tests of the universal Unity layer.

  dur.bat unity test VERSAO      tests of one version
  dur.bat unity test-all         generic tests + every version installed, in the
                                 inventory or already tested
Options: --jni (also the JNI/Android host tests), --build (build the native runtime
of each installed IL2CPP version: slow).

Generic tests (no download): metadata classifier on synthetic files of each known
shape (v23/v24/v27/v29/v31 with 8-byte entries, v39 with 12-byte sections, truncated,
encrypted, compressed, unknown number, transformed names), the scanner on a
synthetic APK, version parsing and profile choice (3.x .. 6000.6, 6000.7, 7.x).

Per-version tests: profile; official changeset; install integrity (MD5 recorded,
SHA-256 of the cached installers recomputed); metadata layout derived from the
sources and, where the pipeline has a hand-written layout for the family, equal to
it; every inventory game of that version validated against the source layout.
Results: reports/tests/unity_tests.json (read by `dur.bat unity list`).
"""
import io, json, os, random, re, struct, sys, time, traceback, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
OUT = os.path.join(ROOT, "reports", "tests")


class Results:
    def __init__(self):
        self.items = []

    def add(self, group, name, status, evidence=""):
        self.items.append({"group": group, "test": name, "status": status, "evidence": evidence})
        print("  [%-10s] %-12s %s%s" % (status, group, name, (" — " + evidence) if evidence else ""), flush=True)

    def check(self, group, name, fn):
        try:
            ok, ev = fn()
            self.add(group, name, "PASS" if ok else "FAIL", ev)
        except Exception as ex:
            self.add(group, name, "FAIL", "%s: %s" % (type(ex).__name__, ex))


# ---- synthetic metadata --------------------------------------------------------------

def synth_metadata(version, pairs, entry=8, rows=None, names=True, total_tables=None):
    """A metadata file with `pairs` header entries; table 2 holds names."""
    header = 8 + entry * pairs
    body = bytearray()
    entries = []
    strings = b"\0".join([b"mscorlib", b"System", b"Object", b"<Module>", b"UnityEngine", b"Assembly-CSharp"] * 40) + b"\0"
    for i in range(pairs):
        off = header + len(body)
        if i == 2:
            data = strings if names else bytes(random.getrandbits(8) for _ in range(len(strings)))
        else:
            data = bytes((rows or {}).get(i, 24) * 3)
        body += data
        entries.append((off, len(data), len(data) // max(1, (rows or {}).get(i, 24))))
    h = struct.pack("<Ii", 0xFAB11BAF, version)
    for off, sz, cnt in entries:
        h += struct.pack("<ii", off, sz) + (struct.pack("<i", cnt) if entry == 12 else b"")
    return bytes(h) + bytes(body)


def generic_tests(R):
    import il2cpp_metadata_check as mc
    cases = [
        ("v24 2019 (32 tabelas)", synth_metadata(24, 32), "valid"),
        ("v24 2018.4 (33 tabelas)", synth_metadata(24, 33), "valid"),
        ("v23 (32 tabelas)", synth_metadata(23, 32), "valid"),
        ("v27 (31)", synth_metadata(27, 31), "valid"),
        ("v29 (31)", synth_metadata(29, 31), "valid"),
        ("v31 (31)", synth_metadata(31, 31), "valid"),
        ("v39 seções de 12 bytes", synth_metadata(39, 31, entry=12), "valid"),
        ("v107 coerente, não documentada", synth_metadata(107, 32, entry=12), "unknown"),
        ("v31 com 30 tabelas (estrutura alterada)", synth_metadata(31, 30), "modified"),
        ("nomes cifrados", synth_metadata(31, 31, names=False), "modified"),
    ]
    trunc = synth_metadata(31, 31)
    cases.append(("truncada", trunc[:len(trunc) // 2], "invalid"))
    rnd = bytes(random.getrandbits(8) for _ in range(2 << 20))
    cases.append(("cifrada (aleatória)", rnd, "encrypted"))
    xored = bytes(b ^ 0xE8 for b in synth_metadata(24, 33) * 2000)
    cases.append(("transformada byte a byte (XOR)", xored, "encrypted"))
    cases.append(("compactada zstd", b"\x28\xb5\x2f\xfd" + bytes(4096), "modified"))
    cases.append(("assinatura deslocada", bytes(64) + synth_metadata(24, 32), "modified"))
    for name, data, want in cases:
        R.check("metadata", name, lambda d=data, w=want: (mc.classify(d)["status"] == w,
                                                          "esperado %s, obtido %s" % (w, mc.classify(d)["status"])))
    import il2cpp_layouts
    lay = {"version": 31, "header": ["t%d" % i for i in range(31)], "header_entry_size": 8, "row_sizes": {"t0": 24}}
    R.check("layout", "validate() aceita linhas inteiras", lambda: (il2cpp_layouts.validate(synth_metadata(31, 31), lay)[0], ""))
    lay_bad = dict(lay, row_sizes={"t0": 40})
    R.check("layout", "validate() recusa linha de tamanho errado",
            lambda: (not il2cpp_layouts.validate(synth_metadata(31, 31), lay_bad)[0],
                     "; ".join(il2cpp_layouts.validate(synth_metadata(31, 31), lay_bad)[1])))
    import unity_versions as uv
    exp = {"3.5.7f6": "unity3", "4.3.4f1": "unity4", "5.4.0f3": "unity5", "2017.2.0f3": "2017", "2018.4.12f1": "2018",
           "2019.4.9f1": "2019", "2020.3.48f1": "2020", "2021.3.56f2": "2021", "2022.3.62f2": "2022", "2023.1.15f1": "2023",
           "2023.2.20f1": "2023", "6000.0.58f2": "unity6", "6000.6.4f1": "unity6", "6000.7.0a1": "future(unity6)",
           "7.0.0f1": "future(unity6)"}
    for v, pid in exp.items():
        R.check("perfil", v, lambda v=v, pid=pid: ((uv.profile_for(v) or {}).get("id") == pid,
                                                   "perfil %s" % (uv.profile_for(v) or {}).get("id")))
    # scanner on a synthetic APK
    def apk():
        import apk_scanner
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as z:
            z.writestr("lib/arm64-v8a/libunity.so", b"\x7fELF\x02\x01\x01" + bytes(9) + b"\x03\x00\xb7\x00" + bytes(64)
                       + b"junk 2018.4.12f1 (59ddc4c59b4f) junk 2018.3.0a1 junk")
            z.writestr("lib/arm64-v8a/libil2cpp.so", b"\x7fELF\x02\x01\x01" + bytes(9) + b"\x03\x00\xb7\x00" + bytes(64))
            z.writestr("assets/bin/Data/Managed/Metadata/global-metadata.dat", synth_metadata(24, 33))
            hdr = struct.pack(">IIII", 0, 0, 17, 0) + b"\0\0\0\0" + b"2018.4.12f1\0" + bytes(40)
            z.writestr("assets/bin/Data/globalgamemanagers", hdr)
        p = os.path.join(OUT, "fixture.apk")
        open(p, "wb").write(buf.getvalue())
        r = apk_scanner.scan_package(p)
        ok = (r["unity_version"] == "2018.4.12f1" and r["changeset"] == "59ddc4c59b4f" and r["backend"] == "IL2CPP"
              and r["metadata"]["status"] == "valid" and r["abis_with_engine"] == ["arm64-v8a"])
        return ok, "Unity %s %s %s metadata %s" % (r["unity_version"], r["changeset"], r["backend"], r["metadata"]["status"])
    R.check("scanner", "APK sintético 2018.4.12f1", apk)


# ---- per version --------------------------------------------------------------------

def unlisted_reason(uv, v):
    """Why the public release service has no entry for v (checked, not assumed)."""
    major = int(v.split(".")[0])
    if major < 5:
        return "anterior à Unity 5: só existe no arquivo antigo da Unity (sem API de releases)"
    stream = ".".join(v.split(".")[:2])
    try:
        pub = uv.search(stream, limit=200)
    except Exception as ex:
        return "serviço indisponível (%s)" % ex
    if pub:
        key = lambda s: [int(x) for x in re.findall(r"\d+", s)]
        top = max(pub, key=key)
        if key(v) > key(top):
            return ("posterior à última versão pública do ramo (%s): LTS de suporte estendido (Unity Enterprise), "
                    "não distribuída publicamente; changeset só pelo binário do jogo" % top)
    return "serviço não lista esta versão"


def version_tests(R, v, build=False):
    import unity_versions as uv, il2cpp_layouts, il2cpp_versions
    g = "v" + v
    p = uv.profile_for(v)
    R.add(g, "perfil", "PASS" if p and not p.get("extrapolated") else "FAIL" if not p else "WARN",
          p["id"] if p else "sem perfil")
    rel = uv.release(v)
    R.add(g, "changeset oficial", "PASS" if rel and rel.get("shortRevision") else "NOT TESTED",
          rel.get("shortRevision") if rel else unlisted_reason(uv, v))
    st = uv.installed(v)
    if not (st["il2cpp_sources"] or st["players"]):
        R.add(g, "instalação", "NOT TESTED", "não instalada (dur.bat unity install %s)" % v)
        return
    man = st["manifest"]
    comps = man.get("components", {})
    if comps:
        for cid, rec in comps.items():
            f = os.path.join(uv.DOWNLOADS, v, os.path.basename(rec["url"]))
            if os.path.exists(f):
                ok = uv.sha256(f) == rec["sha256"]
                R.add(g, "integridade %s" % cid, "PASS" if ok and rec.get("md5_checked") else "FAIL" if not ok else "WARN",
                      "SHA-256 recalculado %s; MD5 oficial %s" % ("confere" if ok else "DIFERENTE",
                                                                  "conferido" if rec.get("md5_checked") else "não publicado"))
            else:
                R.add(g, "integridade %s" % cid, "NOT TESTED", "instalador não está mais no cache (registrado: %s)" % rec["sha256"][:16])
    else:
        R.add(g, "integridade", "NOT TESTED", "instalação anterior ao gerenciador (sem install.json)")
    lay = None
    if st["il2cpp_sources"]:
        try:
            lay = il2cpp_layouts.from_sources(os.path.join(st["dir"], "editor_data", "il2cpp"))
            il2cpp_layouts.save(lay, os.path.join(st["dir"], "metadata_layout.json"))
            R.add(g, "layout das fontes", "PASS" if lay["version"] and lay["header"] else "FAIL",
                  "v%s, %d entradas de %d bytes, TypeDefinition %s B, MethodDefinition %s B" % (
                      lay["version"], len(lay["header"]), lay["header_entry_size"],
                      lay["structs"].get("Il2CppTypeDefinition", {}).get("size"),
                      lay["structs"].get("Il2CppMethodDefinition", {}).get("size")))
        except Exception as ex:
            R.add(g, "layout das fontes", "FAIL", str(ex))
    if lay:
        try:
            d = il2cpp_layouts.pipeline_layout(os.path.join(st["dir"], "editor_data", "il2cpp"), v)
            R.add(g, "layout do pipeline derivado das fontes", "FAIL" if d["problems"] else "PASS",
                  "; ".join(d["problems"]) or "registro %s, módulo %s, byref bit %s, invoker %s args" % (
                      sorted(k for k, x in d["code"].items() if x), sorted(k for k, x in d["module"].items() if x),
                      d.get("byref_bit"), d.get("invoker_args")))
        except Exception as ex:
            d = None
            R.add(g, "layout do pipeline derivado das fontes", "FAIL", "%s: %s" % (type(ex).__name__, ex))
        try:
            hand = il2cpp_versions.hand_layout(lay["version"], v)
        except SystemExit:
            hand = None
        if d and hand:
            diffs = il2cpp_layouts.compare_pipeline(d, hand)
            # the derived layout is what the pipeline uses; a difference means the hand layout
            # was wrong for this exact version (it is only a fallback without sources)
            R.add(g, "layout manual (fallback) = fontes", "PASS" if not diffs else "WARN",
                  "igual (cabeçalho, linhas, registro, módulo, byref, invoker)" if not diffs else
                  "o manual v%s erraria nesta versão: %s; o pipeline usa o derivado" % (lay["version"], "; ".join(diffs)))
    import unity_cli
    for a in unity_cli.inventory():
        if a.get("unity_version") != v or not os.path.exists(a["file"]) or not lay:
            continue
        md = a.get("metadata") or {}
        if md.get("status") == "encrypted":
            R.add(g, "metadata %s" % a["app_name"], "BLOCKED", "cifrada (proteção do jogo)")
            continue
        data = unity_cli._metadata_bytes(a)
        if not data:
            R.add(g, "metadata %s" % a["app_name"], "NOT TESTED", "sem global-metadata.dat")
            continue
        ok, probs = il2cpp_layouts.validate(data, lay)
        R.add(g, "metadata %s" % a["app_name"], "PASS" if ok else "FAIL", "; ".join(probs[:3]) or "confere com as fontes")
    if build and st["il2cpp_sources"]:
        R.add(g, "build do runtime nativo", "NOT TESTED", "use dur.bat unity build-runtime %s" % v)


def summarize(items):
    s = {}
    for x in items:
        s[x["status"]] = s.get(x["status"], 0) + 1
    return ", ".join("%d %s" % (n, k) for k, n in sorted(s.items()))


def main(argv):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    os.makedirs(OUT, exist_ok=True)
    import unity_versions as uv
    R = Results()
    t0 = time.time()
    random.seed(7)
    if argv[0] == "test-all":
        print("== testes genéricos")
        generic_tests(R)
        vers = {v for v in os.listdir(uv.UNITY) if uv.parse_version(v)}
        vers |= set(uv.inventory_versions())
    else:
        if len(argv) < 2:
            raise SystemExit("uso: dur.bat unity test VERSAO")
        vers = {argv[1]}
    for v in sorted(vers, key=uv.parse_version):
        print("== Unity", v)
        try:
            version_tests(R, v, build="--build" in argv)
        except Exception as ex:
            R.add("v" + v, "exceção", "FAIL", traceback.format_exc()[-400:])
    if "--jni" in argv:
        import subprocess
        rc = subprocess.call([sys.executable, "-I", os.path.join(HERE, "test_jni.py")])
        R.add("jni", "ponte AndroidJNI + host Android", "PASS" if rc == 0 else "FAIL", "test_jni.py rc=%d" % rc)
    p = os.path.join(OUT, "unity_tests.json")
    old = json.load(open(p, encoding="utf-8")) if os.path.exists(p) else {"versions": {}}
    for v in vers:
        its = [x for x in R.items if x["group"] == "v" + v]
        if its:
            old["versions"][v] = {"summary": summarize(its), "items": its, "date": time.strftime("%Y-%m-%d %H:%M")}
    gen = [x for x in R.items if not x["group"].startswith("v")]
    if gen:
        old["generic"] = {"summary": summarize(gen), "items": gen, "date": time.strftime("%Y-%m-%d %H:%M")}
    json.dump(old, open(p, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print("\nresumo: %s (%.0f s) -> %s" % (summarize(R.items), time.time() - t0, p))
    return 1 if any(x["status"] == "FAIL" for x in R.items) else 0
