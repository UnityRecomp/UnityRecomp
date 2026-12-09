"""Commands of the universal Unity layer (called by dur.py):

  scan [FOLDER|FILE ...]        apk_scanner.py -> reports/unity_inventory.{json,csv,md}
  unity detect JOGO             exact Unity version, changeset, backend, ABIs, metadata
  unity doctor JOGO             incompatibilities: runtime, metadata vs sources, arch,
                                backend, native libs, Java SDKs, protections
  unity test VERSAO             tests of one Unity version (unity_tests.py)
  unity test-all                the whole matrix
  compat JOGO                   14-step compatibility matrix with evidence
  report                        reports/RELATORIO_GERAL.md (inventory + versions + matrix)

JOGO is a folder of jogos/, a package path, or a name/package matched against the
inventory (case and spacing ignored), e.g. "FreeFire", "com.dts.freefiremax", "Chungus".
"""
import glob, json, os, re, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
REPORTS = os.path.join(ROOT, "reports")


def _norm(s):
    return re.sub(r"[^a-z0-9]", "", (s or "").lower())


def inventory():
    p = os.path.join(REPORTS, "unity_inventory.json")
    return json.load(open(p, encoding="utf-8")).get("apps", []) if os.path.exists(p) else []


def resolve(target):
    """(name, path to package or extracted folder, game dir in jogos/ or None)."""
    if os.path.exists(target):
        return os.path.splitext(os.path.basename(target.rstrip("\\/")))[0], target, None
    g = os.path.join(ROOT, "jogos", target)
    if os.path.isdir(g):
        apk = os.path.join(g, "apk")
        if os.path.isdir(apk):
            return target, apk, g
        o = os.path.join(g, "origem.txt")
        if os.path.exists(o):
            src = open(o, encoding="utf-8").read().strip()
            if os.path.exists(src):
                return target, src, g
    n = _norm(target)
    aliases = {"freefire": "freefire", "ff": "freefire"}
    n = aliases.get(n, n)
    best = None
    for a in inventory():
        keys = [_norm(a.get("app_name")), _norm(a.get("package")), _norm(os.path.basename(a.get("file", "")))]
        if any(n and (n == k or n in k) for k in keys if k):
            if os.path.exists(a["file"]):
                best = a
                break
    if best:
        return target, best["file"], g if os.path.isdir(g) else None
    raise SystemExit("jogo não encontrado: %s (pasta de jogos/, caminho de APK/XAPK ou nome do inventário; rode dur.bat scan)"
                     % target)


def detect(target, quiet=False):
    import apk_scanner
    name, path, g = resolve(target)
    r = apk_scanner.scan_package(path)
    r["target"], r["game_dir"] = name, g
    import unity_versions as uv
    if r.get("unity_version"):
        rel = uv.release(r["unity_version"])
        r["official_changeset"] = rel.get("shortRevision") if rel else None
        if r.get("changeset") and r.get("official_changeset") and r["changeset"] != r["official_changeset"]:
            r.setdefault("warnings", []).append(["unity", "changeset do jogo %s difere do oficial %s" %
                                                 (r["changeset"], r["official_changeset"])])
        p = uv.profile_for(r["unity_version"])
        r["profile"] = p["id"] if p else None
    if not quiet:
        md = r.get("metadata") or {}
        print(json.dumps({k: r.get(k) for k in ("target", "app_name", "version_name", "package", "unity_version",
                                                "unity_generation", "profile", "changeset", "official_changeset",
                                                "changeset_note", "backend", "abis_with_engine", "unity_evidence")},
                         ensure_ascii=False, indent=1))
        if md:
            print("metadata:", md.get("status"), md.get("version"), "|", " ".join(md.get("evidence") or []))
    return r


# ---- doctor ------------------------------------------------------------------------

def _metadata_bytes(r):
    import zipfile, io
    path = r["file"]
    rel = "assets/bin/Data/Managed/Metadata/global-metadata.dat"
    if os.path.isdir(path):
        p = os.path.join(path, *rel.split("/"))
        return open(p, "rb").read() if os.path.exists(p) else None
    def find(z):
        for i in z.infolist():
            if i.filename == rel:
                return z.read(i)
            if i.filename.endswith(".apk"):
                d = find(zipfile.ZipFile(io.BytesIO(z.read(i))))
                if d:
                    return d
        return None
    return find(zipfile.ZipFile(path))


def doctor(target, r=None, quiet=False):
    import unity_versions as uv
    r = r or detect(target, quiet=True)
    checks = []  # (area, status, message)
    add = lambda a, s, m: checks.append({"area": a, "status": s, "msg": m})
    v = r.get("unity_version")
    if r.get("not_unity"):
        add("engine", "BLOCKED", "não é um aplicativo Unity")
        return _finish(r, checks, quiet)
    if not v:
        add("unity", "FAIL", "versão da Unity não identificada")
        return _finish(r, checks, quiet)
    prof = uv.profile_for(v)
    add("perfil", "PASS" if prof and not prof.get("extrapolated") else "WARN",
        "perfil %s%s" % (prof["id"] if prof else "?", " (extrapolado: versão posterior às conhecidas)" if prof and prof.get("extrapolated") else ""))
    if r.get("changeset_note"):
        add("changeset", "WARN", r["changeset_note"] + (" (oficial: %s)" % r.get("official_changeset")))
    elif r.get("official_changeset"):
        add("changeset", "PASS", "changeset %s confere com o serviço oficial" % (r.get("changeset") or r["official_changeset"]))
    st = uv.installed(v)
    backend = r.get("backend") or "?"
    need = "il2cpp" if backend.startswith("IL2CPP") else "mono"
    have_player = any(need in p for p in st["players"])
    if backend.startswith("IL2CPP"):
        add("runtime", "PASS" if st["il2cpp_sources"] and have_player else "FAIL",
            "fontes libil2cpp %s, player Windows IL2CPP %s em unity/%s%s" % (
                "presentes" if st["il2cpp_sources"] else "ausentes", "presente" if have_player else "ausente", v,
                "" if st["il2cpp_sources"] and have_player else " -> dur.bat unity install %s" % v))
    elif backend == "Mono":
        bcl = uv.mono_bcl(v)
        ok = have_player and bcl
        add("runtime", "PASS" if ok else "FAIL", "player Windows Mono %s, BCL Windows %s%s" % (
            "presente" if have_player else "ausente", os.path.basename(bcl) if bcl else "ausente",
            "" if ok else " -> dur.bat unity install %s --mono" % v))
        try:
            import mono_path
            ma = mono_path.analyze(r["file"])
            r["mono_analysis"] = {"assemblies": len(ma["assemblies"]), "unreadable": len(ma["unreadable"])}
            add("assemblies", "PASS" if ma["assemblies"] and not ma["unreadable"] else "FAIL",
                "%d assemblies CIL lidos (TypeRef/ModuleRef/ImplMap)%s" % (len(ma["assemblies"]),
                "; ilegíveis: %d" % len(ma["unreadable"]) if ma["unreadable"] else ""))
            for p_ in ma["problems"]:
                add("pinvoke", "FAIL", p_)
            for w in ma["warnings"]:
                add("pinvoke" if "P/Invoke" in w else "ponte_java", "WARN", w)
        except Exception as ex:
            add("assemblies", "FAIL", "análise CIL falhou: %s: %s" % (type(ex).__name__, ex))
    abis = set(r.get("abis_with_engine") or [])
    if "arm64-v8a" in abis:
        add("arquitetura", "PASS", "ARM64 presente (tradutor ARM64 -> x64)")
    elif abis & {"armeabi-v7a", "armeabi"}:
        if backend == "Mono":
            add("arquitetura", "PASS", "só ARMv7, mas o código do jogo é CIL (Mono): o nativo do engine é substituído pelo player Windows")
        else:
            add("arquitetura", "BLOCKED", "só ARMv7 com IL2CPP: falta o tradutor ARM32/Thumb-2 (e o código gerado assume "
                                         "ponteiros de 32 bits: alvo natural é o player Windows x86)")
    elif abis & {"x86", "x86_64"}:
        add("arquitetura", "WARN", "só x86/x86_64 Android: código já é x86 mas usa ABI/bionic Linux; exige camada própria")
    md = r.get("metadata")
    if md:
        stt = md.get("status")
        if stt == "encrypted":
            add("metadata", "BLOCKED", "metadata cifrada (proteção do jogo, não contornada): " + " ".join(md.get("evidence") or []))
        elif stt in ("modified", "invalid", "missing"):
            add("metadata", "FAIL", "metadata %s: %s" % (stt, " ".join(md.get("evidence") or [])))
        else:
            lay_p = os.path.join(st["dir"], "metadata_layout.json")
            if st["il2cpp_sources"]:
                import il2cpp_layouts
                lay = json.load(open(lay_p, encoding="utf-8")) if os.path.exists(lay_p) else \
                    il2cpp_layouts.from_sources(os.path.join(st["dir"], "editor_data", "il2cpp"))
                data = _metadata_bytes(r)
                ok, probs = il2cpp_layouts.validate(data, lay) if data else (False, ["metadata não lida"])
                add("metadata", "PASS" if ok else "FAIL",
                    ("v%s confere com as fontes libil2cpp de %s (cabeçalho, tabelas, linhas inteiras)" % (md.get("version"), v))
                    if ok else "v%s não confere com as fontes de %s: %s" % (md.get("version"), v, "; ".join(probs[:4])))
            else:
                add("metadata", "NOT TESTED", "v%s %s; validação estrutural exige as fontes (dur.bat unity install %s)"
                    % (md.get("version"), stt, v))
            import il2cpp_versions
            try:
                d = il2cpp_versions.source_layout(v)
            except Exception as ex:
                d = {"version": None, "problems": ["%s: %s" % (type(ex).__name__, ex)]}
            if d is not None:
                if d["problems"]:
                    add("pipeline", "FAIL", "layout de registro das fontes de %s incompleto: %s" % (v, "; ".join(d["problems"])))
                elif d["version"] != md.get("version"):
                    add("pipeline", "FAIL", "metadata v%s, as fontes de %s aceitam v%s" % (md.get("version"), v, d["version"]))
                else:
                    add("pipeline", "PASS", "layout do pipeline (linhas, CodeRegistration, CodeGenModule, Il2CppType, "
                        "InvokerMethod) derivado das fontes de %s" % v)
            elif md.get("version") in il2cpp_versions.LAYOUTS:
                add("pipeline", "WARN", "sem as fontes de %s o pipeline usaria o layout manual v%s, que pode errar os "
                    "offsets de registro dentro da mesma versão de metadata (dur.bat unity install %s)" % (v, md.get("version"), v))
            else:
                add("pipeline", "FAIL", "v%s sem layout: instale as fontes da versão (dur.bat unity install %s)"
                    % (md.get("version"), v))
    for e in (r.get("libil2cpp") or {}).values():
        if e and e.get("il2cpp_section") is False and e.get("machine") == "AArch64":
            add("fronteira", "WARN", "libil2cpp.so sem seção 'il2cpp': fronteira gerado/runtime por análise (refrontier/classify_frontier)")
        if e and e.get("packed_relocations"):
            add("elf", "FAIL", "relocações compactadas no libil2cpp.so: o carregador ELF precisa decodificá-las")
    for k, msg in r.get("blockers") or []:
        if k in ("protecao",):
            # only what stops the pipeline is BLOCKED (unreadable metadata); a protection library is
            # reported, never bypassed, and its effect is only known by running the game
            # (Subway Surfers ships libnms/libpglarmor and runs)
            add("protecao", "BLOCKED" if "metadata" in msg else "WARN",
                msg if "metadata" in msg else msg + "; efeito só conhecido na execução")
        elif k == "nativo":
            add("nativo", "FAIL", msg)
    for k, msg in r.get("warnings") or []:
        if k in ("nativo", "servicos", "graficos", "dados"):
            add(k, "WARN", msg)
    if r.get("game_dir"):
        g = r["game_dir"]
        b = os.path.join(ROOT, "build", os.path.basename(g))
        add("pipeline", "INFO", "jogo no pipeline: pipeline.json %s, GameAssembly.dll %s" % (
            "sim" if os.path.exists(os.path.join(g, "pipeline.json")) else "não",
            "sim" if os.path.exists(os.path.join(b, "GameAssembly.dll")) else "não"))
    return _finish(r, checks, quiet)


def _finish(r, checks, quiet):
    out = os.path.join(REPORTS, "doctor")
    os.makedirs(out, exist_ok=True)
    name = _norm(r.get("target") or r.get("app_name")) or "jogo"
    doc = {"target": r.get("target"), "app": r.get("app_name"), "unity": r.get("unity_version"),
           "backend": r.get("backend"), "checks": checks, "date": time.strftime("%Y-%m-%d %H:%M")}
    json.dump(doc, open(os.path.join(out, name + ".json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    if not quiet:
        print("diagnóstico: %s (Unity %s, %s)" % (r.get("app_name"), r.get("unity_version"), r.get("backend")))
        for c in checks:
            print("  [%-10s] %-11s %s" % (c["status"], c["area"], c["msg"]))
    return doc


# ---- compatibility matrix ------------------------------------------------------------

STEPS = ["APK extraído/lido", "Unity identificada", "Backend identificado", "Runtime disponível",
         "Metadados interpretados", "Código traduzido / assemblies preparados", "Executável gerado",
         "Runtime inicializado", "Primeira cena carregada", "Renderização", "Áudio", "Controles",
         "Menu acessível", "Jogabilidade"]


def game_results(name):
    """Runtime evidence recorded by tests (reports/tests/games/<name>.json)."""
    p = os.path.join(REPORTS, "tests", "games", _norm(name) + ".json")
    return json.load(open(p, encoding="utf-8")) if os.path.exists(p) else {}


def compat(target, quiet=False):
    r = detect(target, quiet=True)
    d = doctor(target, r, quiet=True)
    by = {}
    for c in d["checks"]:
        by.setdefault(c["area"], []).append(c)
    st = lambda area: (by.get(area) or [{"status": "NOT TESTED", "msg": "-"}])[0]
    rows = []
    def row(i, status, ev):
        rows.append({"step": i + 1, "name": STEPS[i], "status": status, "evidence": ev})
    row(0, "PASS" if not r.get("error") else "FAIL", "pacote lido (%d splits, %d arquivos de dados)" % (
        len(r.get("splits") or []), r.get("data_files") or 0) if not r.get("error") else r["error"])
    if r.get("not_unity"):
        for i in range(1, 14):
            row(i, "BLOCKED", "não é Unity")
        return _compat_out(r, rows, quiet)
    row(1, "PASS" if r.get("unity_version") else "FAIL", "%s ← %s" % (r.get("unity_version"), "; ".join(
        "%s: %s" % (v, ", ".join(s[:3])) for v, s in list((r.get("unity_evidence") or {}).items())[:1])))
    row(2, "PASS" if r.get("backend") in ("IL2CPP", "Mono") else "FAIL", str(r.get("backend")))
    rt = st("runtime")
    row(3, "PASS" if rt["status"] == "PASS" else "FAIL", rt["msg"])
    if r.get("backend") == "Mono":
        a_ = st("assemblies")
        row(4, a_["status"] if a_["status"] in ("PASS", "FAIL") else "NOT TESTED",
            "Mono (sem metadata IL2CPP): " + (a_["msg"] or "assemblies não analisados"))
    else:
        m = st("metadata")
        row(4, m["status"] if m["status"] in ("PASS", "FAIL", "BLOCKED") else "NOT TESTED", m["msg"])
    gr = game_results(r.get("target") or r.get("app_name"))
    g = r.get("game_dir")
    bname = os.path.basename(g) if g else None
    gen = os.path.join(ROOT, "build", bname, "recomp_gen") if bname else None
    mono_managed = os.path.join(ROOT, "run", bname, bname + "_Data", "Managed") if bname else None
    if gr.get("translated"):
        row(5, gr["translated"]["status"], gr["translated"]["evidence"])
    elif r.get("backend") == "Mono" and mono_managed and os.path.isdir(mono_managed):
        dlls = [f for f in os.listdir(mono_managed) if f.lower().endswith(".dll")]
        game_asm = [f for f in dlls if f.startswith("Assembly-")]
        row(5, "PASS" if game_asm else "FAIL", "Mono, sem tradução: %d assemblies em run/%s/%s_Data/Managed (%s; BCL Windows "
            "da mesma versão)" % (len(dlls), bname, bname, ", ".join(game_asm) or "sem Assembly-*.dll"))
    elif gen and glob.glob(os.path.join(gen, "recomp_*.cpp")):
        row(5, "PASS", "%d unidades traduzidas em build/%s/recomp_gen" % (len(glob.glob(os.path.join(gen, "recomp_*.cpp"))), bname))
    else:
        blocked = [c for c in d["checks"] if c["status"] == "BLOCKED"]
        row(5, "BLOCKED" if blocked else "NOT TESTED", blocked[0]["msg"] if blocked else "ainda não processado pelo pipeline")
    exe = gr.get("executable") or {}
    if exe:
        row(6, exe["status"], exe["evidence"])
    elif bname and os.path.exists(os.path.join(ROOT, "build", bname, "GameAssembly.dll")) and \
            os.path.exists(os.path.join(ROOT, "run", bname, bname + ".exe")):
        row(6, "PASS", "build/%s/GameAssembly.dll + run/%s/%s.exe" % (bname, bname, bname))
    else:
        row(6, "BLOCKED" if rows[5]["status"] == "BLOCKED" else "NOT TESTED", "-")
    for i, key in enumerate(["runtime_init", "first_scene", "render", "audio", "input", "menu", "gameplay"], start=7):
        e = gr.get(key)
        if e:
            row(i, e["status"], e["evidence"])
        else:
            row(i, "BLOCKED" if rows[6]["status"] == "BLOCKED" else "NOT TESTED", "-")
    return _compat_out(r, rows, quiet)


def _compat_out(r, rows, quiet):
    out = os.path.join(REPORTS, "compat")
    os.makedirs(out, exist_ok=True)
    name = _norm(r.get("target") or r.get("app_name"))
    doc = {"target": r.get("target"), "app": r.get("app_name"), "version": r.get("version_name"),
           "unity": r.get("unity_version"), "backend": r.get("backend"), "steps": rows, "date": time.strftime("%Y-%m-%d %H:%M")}
    json.dump(doc, open(os.path.join(out, name + ".json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    if not quiet:
        print("compatibilidade: %s %s (Unity %s, %s)" % (r.get("app_name"), r.get("version_name") or "", r.get("unity_version"),
                                                       r.get("backend")))
        for x in rows:
            print("  %2d. %-42s %-10s %s" % (x["step"], x["name"], x["status"], x["evidence"][:150]))
    return doc


# ---- report ------------------------------------------------------------------------

def report():
    import unity_versions as uv
    inv = inventory()
    tests = uv.test_status()
    lines = ["# UnityRecomp — relatório geral", "", "Gerado em %s por `dur.bat report`." % time.strftime("%Y-%m-%d %H:%M"), ""]
    lines += ["## Versões da Unity", "", "| Versão | Perfil | Fontes il2cpp | Players Windows | Testes |", "|---|---|---|---|---|"]
    vers = sorted({v for v in os.listdir(os.path.join(ROOT, "unity")) if uv.parse_version(v)} | set(tests),
                  key=lambda x: uv.parse_version(x))
    for v in vers:
        s = uv.installed(v)
        p = uv.profile_for(v)
        lines.append("| %s | %s | %s | %s | %s |" % (v, p["id"] if p else "?", "sim" if s["il2cpp_sources"] else "-",
                     ", ".join(s["players"]) or "-", tests.get(v, {}).get("summary", "não testada")))
    lines += ["", "## Matriz de compatibilidade (14 etapas)", "",
              "| App | Unity | Backend | " + " | ".join(str(i + 1) for i in range(14)) + " |",
              "|---|---|---|" + "---|" * 14]
    abbrev = {"PASS": "✅", "FAIL": "❌", "BLOCKED": "⛔", "NOT TESTED": "·"}
    details = []
    for a in inv:
        if not os.path.exists(a["file"]):
            continue
        try:
            c = compat(a["file"], quiet=True)
        except SystemExit as ex:
            continue
        lines.append("| %s | %s | %s | %s |" % (a.get("app_name"), a.get("unity_version"), a.get("backend"),
                                                " | ".join(abbrev.get(s["status"], s["status"]) for s in c["steps"])))
        details.append(c)
    for name in sorted(os.listdir(os.path.join(ROOT, "jogos"))):
        gr = game_results(name)
        if gr and not any(_norm(d.get("target")) == _norm(name) for d in details):
            try:
                c = compat(name, quiet=True)
                lines.append("| %s (jogos/) | %s | %s | %s |" % (name, c.get("unity"), c.get("backend"),
                             " | ".join(abbrev.get(s["status"], s["status"]) for s in c["steps"])))
                details.append(c)
            except SystemExit:
                pass
    lines += ["", "Legenda: ✅ PASS · ❌ FAIL · ⛔ BLOCKED · · NOT TESTED. Etapas: " +
              "; ".join("%d %s" % (i + 1, s) for i, s in enumerate(STEPS)), ""]
    for c in details:
        lines += ["### %s %s — Unity %s, %s" % (c["app"], c.get("version") or "", c["unity"], c["backend"]), ""]
        for s in c["steps"]:
            lines.append("%d. **%s** — %s: %s" % (s["step"], s["status"], s["name"], s["evidence"]))
        lines.append("")
    p = os.path.join(REPORTS, "RELATORIO_GERAL.md")
    open(p, "w", encoding="utf-8").write("\n".join(lines))
    print("relatório:", p)


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    a = sys.argv[1:]
    if not a:
        raise SystemExit(__doc__)
    cmd = a[0]
    if cmd == "scan":
        import subprocess
        sys.exit(subprocess.call([sys.executable, "-I", os.path.join(HERE, "apk_scanner.py")] + a[1:]))
    if cmd == "detect":
        detect(a[1])
    elif cmd == "doctor":
        doctor(a[1])
    elif cmd == "compat":
        compat(a[1])
    elif cmd == "report":
        report()
    elif cmd in ("test", "test-all"):
        import unity_tests
        sys.exit(unity_tests.main(a))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
