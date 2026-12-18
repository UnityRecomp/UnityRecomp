"""UnityRecomp pipeline driver.

  python -I dur.py analyze  GAME   function table, metadata, generated set, interface,
                                    runtime names (matching + icalls + manual), frontier
  python -I dur.py translate GAME  translation table + ARM64 -> C++ (build/GAME/recomp_gen)
  python -I dur.py glue GAME       bridges + runtime bindings (needs the MSVC env: run via dur.bat)
  python -I dur.py all GAME        analyze + translate + glue
  python -I dur.py native GAME LIB [--install DIR]
                                    a generic ARM64 library of the game (libxlua.so...)
                                    into a Windows x64 DLL (tools/native_build.py)

GAME is a folder in jogos/ with pipeline.json (so, apk_root, code_registration,
metadata_registration, codegen_options, wrapper_typeinfo, icall_resolver) and
unity.txt (Unity version, whose editor il2cpp sources are in unity/<ver>/).
"""
import json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = [sys.executable, "-I"]
sys.path.insert(0, HERE)


def run(*args):
    print(">", os.path.basename(args[0]), *[os.path.basename(str(a)) for a in args[1:4]], flush=True)
    r = subprocess.run(PY + [str(a) for a in args])
    if r.returncode:
        raise SystemExit("step failed: %s" % args[0])


def paths(game):
    g = os.path.join(ROOT, "jogos", game)
    cfg = json.load(open(os.path.join(g, "pipeline.json")))
    ver = open(os.path.join(g, "unity.txt")).read().strip()
    L = os.path.join(ROOT, "unity", ver, "editor_data", "il2cpp")
    b = os.path.join(ROOT, "build", game)
    os.makedirs(os.path.join(b, "glue"), exist_ok=True)
    return g, cfg, ver, L, b


def analyze(game):
    g, cfg, ver, L, b = paths(game)
    so = cfg["so"]
    meta = os.path.join(cfg["apk_root"], "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    cr, mr = cfg["code_registration"][2:], cfg["metadata_registration"][2:]
    T = lambda n: os.path.join(HERE, n)
    J = lambda n: os.path.join(g, n)
    run(T("elf_functions.py"), so, J("functions.json"))
    run(T("il2cpp_metadata.py"), so, meta, cr, mr, J("methods.json"))
    from il2cpp_versions import metadata_version
    ver_md = str(metadata_version(meta))
    run(T("generated_set.py"), so, cr, mr, J("functions.json"), J("methods.json"), J("generated.json"), "--version", ver_md)
    run(T("elf_interface.py"), so, J("interface.json"), J("functions.json"), J("generated.json"))
    # the reference is built like the game's runtime: .NET 4.x or the legacy 3.5 profile
    from il2cpp_versions import net_defines
    net35 = not net_defines(g)
    ref = os.path.join(ROOT, "build", "ref_arm64_" + ver + ("_net35" if net35 else ""))
    if not os.path.isdir(ref):
        run(*([T("build_ref_arm64.py"), "--unity-il2cpp", L, "--out", ref] + (["--net35"] if net35 else [])))
    blocks = cfg.get("codegen_block")
    args = [T("match_runtime_elf.py"), so, J("functions.json"), ref, J("runtime_names.json"), "--report", J("interface.json")]
    if blocks:
        args += ["--blocks", "codegen__il2cpp-codegen-il2cpp.o@" + blocks]
    run(*args)
    names = json.load(open(J("runtime_names.json")))
    if not blocks:
        # the out-of-line codegen helpers sit together, in source order:
        # their range comes from the helpers already named; rerun with it
        helpers = [int(k, 16) for k, v in names.items() if "il2cpp_codegen_" in v["name"] and v["name"].startswith("_Z")]
        if helpers:
            cfg["codegen_block"] = "%x-%x" % (min(helpers) & ~0xFF, (max(helpers) + 0x200) & ~0xFF)
            run(*(args + ["--blocks", "codegen__il2cpp-codegen-il2cpp.o@" + cfg["codegen_block"]]))
            names = json.load(open(J("runtime_names.json")))
    # pipeline.json "ref_extra_opts" (e.g. ["-Os"]): references built with other
    # optimisation levels name functions the main one misses (old NDK compilers
    # emit code closer to -Os); they only fill names still missing
    for opt in cfg.get("ref_extra_opts", []):
        ref2 = ref + "_" + opt.lstrip("-")
        if not os.path.isdir(ref2):
            run(*([T("build_ref_arm64.py"), "--unity-il2cpp", L, "--out", ref2, "--opt=" + opt] + (["--net35"] if net35 else [])))
        extra = J("runtime_names_%s.json" % opt.lstrip("-"))
        run(T("match_runtime_elf.py"), so, J("functions.json"), ref2, extra, "--report", J("interface.json"))
        more = json.load(open(extra))
        added = {k: dict(v, why="ref %s: %s" % (opt, v.get("why", ""))) for k, v in more.items() if k not in names}
        names.update(added)
        json.dump(names, open(J("runtime_names.json"), "w"), indent=1)
        print("  reference %s: %d names added (only where the main reference had none)" % (opt, len(added)))
    if not cfg.get("icall_resolver"):
        r = [k for k, v in names.items() if v["name"] in ("_Z28il2cpp_codegen_resolve_icallPKc",)]
        if not r:  # Unity 2018: il2cpp_codegen_resolve_icall is inline, calling InternalCalls::Resolve
            r = [k for k, v in names.items() if v["name"] == "_ZN6il2cpp2vm13InternalCalls7ResolveEPKc"]
        if r:
            cfg["icall_resolver"] = r[0]
    json.dump(cfg, open(J("pipeline.json"), "w"), indent=1)
    run(T("icall_names.py"), so, J("methods.json"), os.path.join(L, "libil2cpp", "libil2cpp.icalls"), J("runtime_names.json"))
    # games already resolved with the same Unity family (YYYY.N) and metadata
    # version: identical function bodies take their names (sibling_names.py)
    family = ".".join(ver.split(".")[:2])
    sibs = []
    for other in sorted(os.listdir(os.path.join(ROOT, "jogos"))):
        o = os.path.join(ROOT, "jogos", other)
        if other == game or not all(os.path.exists(os.path.join(o, n)) for n in
                                    ("unity.txt", "runtime_names.json", "generated.json", "pipeline.json")):
            continue
        overs = open(os.path.join(o, "unity.txt")).read().strip()
        try:
            ometa = json.load(open(os.path.join(o, "verificacao.json"), encoding="utf-8"))["info"].get("metadata")
        except Exception:
            ometa = None
        if overs.startswith(family + ".") and str(ometa) == ver_md:
            sibs.append(o)
    if sibs:
        run(T("sibling_names.py"), g, *sibs, J("sibling_names.json"))
        run(T("merge_names.py"), J("sibling_names.json"), J("runtime_names.json"))
    # what is still unnamed and has an unmistakable body (runtime_signatures.py)
    run(T("runtime_signatures.py"), so, J("functions.json"), J("generated.json"), J("runtime_names.json"))
    if os.path.exists(J("manual_names.json")):
        run(T("merge_names.py"), J("manual_names.json"), J("runtime_names.json"))
    # Generated code also lives in .text outside every table (Unity 2021+:
    # per-signature delegate invoke stubs and the like), reached only through
    # addresses the generated code takes. Unnamed address-taken functions are
    # generated code; the generated set grows until no new ones appear.
    for _ in range(4):
        names = json.load(open(J("runtime_names.json")))
        gdoc = json.load(open(J("generated.json")))
        gen = set(gdoc["generated"])
        new = [t["addr"] for t in json.load(open(J("interface.json")))["targets"]
               if t.get("taken") and t["where"] == "text" and "%#x" % t["addr"] not in names and t["addr"] not in gen]
        if not new:
            break
        gdoc["generated"] = sorted(gen | set(new))
        for a in new:
            gdoc["outside_section"][str(a)] = "address_taken"
        json.dump(gdoc, open(J("generated.json"), "w"))
        print("  %d address-taken .text functions added to the generated code" % len(new))
        run(T("elf_interface.py"), so, J("interface.json"), J("functions.json"), J("generated.json"))
    for last in (False, False, False, True):
        # generated functions in .text are not runtime
        gen = set(json.load(open(J("generated.json")))["generated"])
        f = json.load(open(J("functions.json")))
        for x in f["functions"]:
            if x["addr"] in gen and x["sec"] == ".text":
                x["sec"] = "gen.text"
        json.dump(f, open(J("functions_gen.json"), "w"))
        run(T("runtime_frontier.py"), so, J("functions_gen.json"), J("interface.json"), J("runtime_names.json"),
            J("frontier.json"), "--exclude", J("imports_excluded.txt"))
        if last:
            break
        # generated helpers outside every table and not address-taken (finally
        # lambdas and the like): translated with the rest of the game's code
        run(T("classify_frontier.py"), game, "--apply", "--no-backup")
        if set(json.load(open(J("generated.json")))["generated"]) == gen:
            break
        run(T("elf_interface.py"), so, J("interface.json"), J("functions.json"), J("generated.json"))


def translate(game):
    g, cfg, ver, L, b = paths(game)
    J = lambda n: os.path.join(g, n)
    run(os.path.join(HERE, "make_table.py"), J("functions.json"), J("frontier.json"), J("methods.json"),
        J("table.json"), J("generated.json"))
    out = os.path.join(b, "recomp_gen")
    # files are rewritten only when they change (arm64_recomp.KeepIfSame), so
    # the build recompiles just the translation units that differ
    run(os.path.join(HERE, "recomp", "arm64_recomp.py"), cfg["so"], J("table.json"), out,
        "--all-functions", J("functions.json"), "--methods", J("methods.json"),
        "--native-resolvers", cfg["icall_resolver"], "--lsda", J("lsda.json"),
        "--wrapper-typeinfo", cfg["wrapper_typeinfo"], "--split", "96")
    targets = {}
    for n in os.listdir(out):
        if n.endswith(".cpp"):
            for a in re.findall(r"CallImport\(c, (0x[0-9a-f]+)\)", open(os.path.join(out, n)).read()):
                targets[a] = targets.get(a, 0) + 1
    # functions called through pointers (address taken) need handlers too:
    # every frontier function gets one
    for fr in json.load(open(J("frontier.json")))["frontier"]:
        targets.setdefault("%#x" % fr["addr"], 0)
    with open(os.path.join(b, "callimport_targets.txt"), "w") as o:
        for a, n in sorted(targets.items(), key=lambda x: -x[1]):
            o.write("%7d CallImport(c, %s)\n" % (n, a))
    print("CallImport targets:", len(targets))


def lsda(game):
    g, cfg, ver, L, b = paths(game)
    run(os.path.join(HERE, "recomp", "lsda_elf.py"), cfg["so"], os.path.join(g, "functions.json"), os.path.join(g, "lsda.json"))


def glue(game):
    g, cfg, ver, L, b = paths(game)
    from il2cpp_versions import metadata_version
    meta = os.path.join(cfg["apk_root"], "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    run(os.path.join(HERE, "gen_bridges.py"), cfg["so"], cfg["code_registration"][2:], os.path.join(g, "table.json"),
        os.path.join(b, "glue", "bridges_gen.cpp"), "--version", str(metadata_version(meta)),
        "--reverse", os.path.join(g, "reverse_wrappers.json"))
    flags = ("/nologo /EHsc /MT /GS- /W0 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /D_WIN32_WINNT=0x0A00 /O1 "
             "/std:c++17 /DNDEBUG /DGC_NOT_DLL /DRUNTIME_IL2CPP /DHAVE_BDWGC_GC /DUNICODE /D_UNICODE /bigobj").split()
    from il2cpp_versions import gc_defines
    flags += gc_defines(g)
    from il2cpp_versions import net_defines
    flags += net_defines(g)
    gc = "bdwgc" if os.path.isdir(os.path.join(L, "external", "bdwgc")) else "boehmgc"  # 2018: boehmgc
    zlib = "external/zlib" if os.path.isdir(os.path.join(L, "external", "zlib")) else "libil2cpp/external/zlib"  # 2018
    for inc in ("libil2cpp", "libil2cpp/pch", "external/%s/include" % gc, "external/xxHash", zlib,
                "external/mono", "external/google", "libil2cpp/icalls"):
        flags.append("/I" + os.path.join(L, inc))
    for inc in ("recomp/winbuild/compat", "recomp/runtime", "recomp/winbuild", "recomp/xlat"):
        flags.append("/I" + os.path.join(ROOT, inc))
    if os.path.isdir(os.path.join(L, "external", "baselib")):  # Unity 2021+
        flags += ["/I" + os.path.join(L, "external", "baselib", "Include"),
                  "/I" + os.path.join(L, "external", "baselib", "Platforms", "Windows", "Include"),
                  "/DBASELIB_INLINE_NAMESPACE=il2cpp_baselib", "/DWINDOWS_SDK_BUILD_VERSION=19041"]
    from il2cpp_versions import metadata_version as _mv
    flags.append("/DDUR_METADATA_VERSION=%d" % _mv(os.path.join(cfg["apk_root"], "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")))
    # supplemental functions (classify_frontier generated helpers) are translated
    # apart (build); the runtime functions they call need bindings as well
    targets_file = os.path.join(b, "callimport_targets.txt")
    supplemental = os.path.join(g, "supplemental_functions.json")
    if os.path.isfile(supplemental):
        extra_dir = os.path.join(b, "recomp_extra")
        run(os.path.join(HERE, "recomp", "arm64_recomp.py"), cfg["so"], supplemental, extra_dir,
            "--extra-table", "--all-functions", os.path.join(g, "functions.json"), "--methods", os.path.join(g, "methods.json"),
            "--native-resolvers", cfg["icall_resolver"], "--lsda", os.path.join(g, "lsda.json"),
            "--wrapper-typeinfo", cfg["wrapper_typeinfo"])
        known = set(re.findall(r"CallImport\(c, (0x[0-9a-f]+)\)", open(targets_file).read()))
        extra = set()
        for n in os.listdir(extra_dir):
            if n.endswith(".cpp"):
                extra |= set(re.findall(r"CallImport\(c, (0x[0-9a-f]+)\)", open(os.path.join(extra_dir, n)).read()))
        # translated functions are found by FindFunction; an import handler
        # would take precedence over them (recomp_runtime.cpp CallImport)
        translated = {"%#x" % f["addr"] for f in json.load(open(os.path.join(g, "table.json")))["functions"]}
        translated |= {"%#x" % f["addr"] for f in json.load(open(supplemental))["functions"]}
        new = sorted(extra - known - translated)
        # supplemental functions are translated now: no import handler for them
        lines = open(targets_file).read().splitlines(True)
        kept = [l for l in lines if not any(a in translated for a in re.findall(r"0x[0-9a-f]+", l))]
        if len(kept) != len(lines):
            open(targets_file, "w").writelines(kept)
            print("CallImport targets now translated (supplemental):", len(lines) - len(kept))
        if new:
            with open(targets_file, "a") as o:
                for a in new:
                    o.write("%7d CallImport(c, %s)\n" % (0, a))
            print("CallImport targets from supplemental functions:", len(new))
    run(os.path.join(HERE, "fix_imports_loop.py"), cfg["so"], os.path.join(g, "runtime_names.json"),
        os.path.join(b, "callimport_targets.txt"), os.path.join(L, "libil2cpp"),
        os.path.join(b, "glue", "runtime_imports_gen.cpp"), os.path.join(g, "imports_excluded.txt"), "--", *flags)


def build(game):
    g, cfg, ver, L, b = paths(game)
    # native signatures of P/Invokes with float/struct arguments (recomp/xlat/pinvoke_typed.cpp)
    run(os.path.join(HERE, "gen_pinvoke_abi.py"), game)
    extra_translation = []
    supplemental = os.path.join(g, "supplemental_functions.json")
    if os.path.isfile(supplemental):
        extra_dir = os.path.join(b, "recomp_extra")
        run(os.path.join(HERE, "recomp", "arm64_recomp.py"), cfg["so"], supplemental, extra_dir,
            "--extra-table", "--all-functions", os.path.join(g, "functions.json"), "--methods", os.path.join(g, "methods.json"),
            "--native-resolvers", cfg["icall_resolver"], "--lsda", os.path.join(g, "lsda.json"),
            "--wrapper-typeinfo", cfg["wrapper_typeinfo"])
        extra_translation = ["--recomp", extra_dir, "--extra-function-table"]
    r = subprocess.run(["cmd", "/c", os.path.join(ROOT, "build.bat"), game, "--recomp", os.path.join(b, "recomp_gen"),
                        "--extra", os.path.join(b, "glue", "runtime_imports_gen.cpp"),
                        "--extra", os.path.join(b, "glue", "bridges_gen.cpp"),
                        "--extra", os.path.join(b, "glue", "pinvoke_abi_gen.cpp"), "--recomp-jobs", "8", *extra_translation])
    if r.returncode:
        raise SystemExit("build failed (build/%s/build.log)" % game)


def locate(game):
    import dur_setup
    g = os.path.join(ROOT, "jogos", game)
    so = os.path.join(g, "apk", "lib", "arm64-v8a", "libil2cpp.so")
    run(os.path.join(HERE, "elf_functions.py"), so, os.path.join(g, "functions.json"))
    run(os.path.join(HERE, "recomp", "lsda_elf.py"), so, os.path.join(g, "functions.json"), os.path.join(g, "lsda.json"))
    dur_setup.localizar(game)


USAGE = """usage: dur.bat COMANDO JOGO [ARQUIVO]
  novo JOGO ARQUIVO   copia/descompacta o APK, XAPK ou APKS e verifica se dá
  unity JOGO          baixa e extrai a Unity da versão do jogo (CDN oficial)
  localizar JOGO      acha as tabelas de registro do IL2CPP (pipeline.json)
  all JOGO            análise + tradução ARM64->C++ + ligações (analyze, translate, glue)
  build JOGO          compila build/JOGO/GameAssembly.dll
  dados JOGO          monta run/JOGO com o player oficial e os dados convertidos
  deps JOGO [--listar]
                      detecta no pacote o que o jogo usa além do IL2CPP (MMKV, xLua, WebView,
                      Firebase, Wwise...) e compila/instala o lado Windows em run/JOGO;
                      --listar só detecta -> jogos/JOGO/dependencias.json (depois de `dados`)
  tudo JOGO ARQUIVO   todos os passos acima, em ordem, e `jvm` se uma dependência precisar
  java JOGO           levantamento do Java Android que o C# do jogo chama (java_survey.md),
                      classificado contra o dex do APK original (depois de `all`)
  jvm JOGO            camada de compatibilidade Android: runtime Java 21 próprio do jogo +
                      código Java do APK (dex2jar) + framework Android; escreve
                      run/JOGO/unityrecomp_java.cfg (depois de `dados`). Sem esse arquivo o jogo
                      nunca inicia a JVM
  native JOGO LIB [--install PASTA]
                      recompila uma biblioteca ARM64 genérica do jogo (ex.: libxlua.so) numa
                      DLL Windows x64 (jogos/JOGO/native/LIB/native.json; tools/native_build.py)
  test-jni            testes automáticos da ponte AndroidJNI -> JVM (sem jogo)
  test-tradutor       autoteste do tradutor ARM64 -> x64 com funções próprias (tests/translator),
                      comparadas bit a bit com o mesmo código compilado nativamente
  test-hibrido [--so-medir] [--ms N]
                      tier híbrido: tradução estática + dinâmica (Unicorn) no mesmo módulo,
                      validada com os casos do tradutor -> reports/hibrido/
  test-hibrido-android [--so T1,T2]
                      biblioteca Android própria (NDK) no tier híbrido: relocações, TLS,
                      threads, callbacks, arquivos, JNI (JVM real), EGL/GLES, AAudio, entrada
  diag                executável de diagnóstico dos componentes (ETC/EAC, GLES, exceções,
                      tradutor) -> reports/diag/
  parcial JOGO [--amostra N] [--sem-build]
                      EXPERIMENTAL: etapas que não dependem da metadata (jogos com metadata
                      protegida); nada é decifrado -> jogos/JOGO/parcial, reports/PARCIAL_JOGO.md
                      --versao V: referência de runtime de outra versão (motores modificados)
  experimental JOGO [--reusar] [--so ETAPAS] [--versoes V1,V2] [--segundos N]
                      EXPERIMENTAL forçado: todas as etapas independentes da metadata
                      (dados, conversor 22->17, layout x versões oficiais, camada de
                      compatibilidade do fork, tradutor, parcial, player de diagnóstico
                      com o runtime oficial da versão base, JNI, rede); falhas
                      recuperáveis ficam registradas -> reports/EXPERIMENTAL_JOGO.md

Unity universal (não precisam de jogos/JOGO; JOGO pode ser caminho de APK/XAPK ou nome do inventário):
  scan PASTA          inventário de APKs/XAPKs -> reports/unity_inventory.{json,csv,md}
  unity list [--remote 2018.4]   versões instaladas / testadas / exigidas pelo inventário
  unity install VERSAO [--android] [--mono] [--no-player]   editor (fontes il2cpp) + players
                      Windows pelos canais oficiais, com MD5 oficial conferido
  unity info VERSAO   changeset e componentes oficiais
  unity detect JOGO   versão, changeset, backend, ABIs, metadata, perfil
  unity doctor JOGO   diagnóstico PASS/WARN/FAIL/BLOCKED -> reports/doctor/
  unity test VERSAO   testes da versão (perfil, integridade, layout das fontes, jogos)
  unity test-all      testes genéricos + todas as versões instaladas
  mono JOGO [APK]     caminho Mono (sem tradução): análise CIL (P/Invoke, ponte Java), player Windows
                      Mono + BCL Windows da mesma versão e dados convertidos -> run/JOGO
  compat JOGO         matriz de 14 etapas com evidências -> reports/compat/
  report              reports/RELATORIO_GERAL.md"""


UNITY_SUB = {"list": "unity_versions.py", "install": "unity_versions.py", "info": "unity_versions.py",
             "detect": "unity_cli.py", "doctor": "unity_cli.py", "test": "unity_cli.py", "test-all": "unity_cli.py"}


def universal(argv):
    """Universal Unity commands (scanner, version manager, doctor, compat).
    Returns True when argv was one of them. `unity JOGO` (legacy) stays with the pipeline
    unless JOGO is a subcommand name and no jogos/JOGO folder exists."""
    if not argv:
        return False
    if argv[0] in ("scan", "report", "compat"):
        r = subprocess.call(PY + [os.path.join(HERE, "unity_cli.py")] + argv)
    elif argv[0] == "mono" and len(argv) >= 2:
        # Mono path (no translation): jogos/JOGO from the APK, then run/JOGO on the Windows Mono player
        mp = os.path.join(HERE, "mono_path.py")
        r = subprocess.call(PY + [mp, "setup", argv[1], argv[2]]) if len(argv) >= 3 else 0
        r = r or subprocess.call(PY + [mp, "dados", argv[1]])
    elif argv[0] == "unity" and (len(argv) == 1 or (argv[1] in UNITY_SUB
                                                  and not os.path.isdir(os.path.join(ROOT, "jogos", argv[1])))):
        sub = argv[1] if len(argv) > 1 else "list"
        r = subprocess.call(PY + [os.path.join(HERE, UNITY_SUB[sub])] + [sub] + argv[2:])
    else:
        return False
    if r:
        raise SystemExit(r)
    return True


def main():
    if universal(sys.argv[1:]):
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "test-jni":
        run(os.path.join(HERE, "test_jni.py"))
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "test-tradutor":
        run(os.path.join(HERE, "translator_selftest.py"), *sys.argv[2:])
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "test-hibrido-android":
        run(os.path.join(HERE, "hybrid_android_test.py"), *sys.argv[2:])
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "test-hibrido":
        run(os.path.join(HERE, "hybrid_selftest.py"), *sys.argv[2:])
        return
    if len(sys.argv) >= 2 and sys.argv[1] == "diag":
        run(os.path.join(HERE, "dur_diag.py"), *sys.argv[2:])
        return
    if len(sys.argv) >= 3 and sys.argv[1] == "parcial":
        # experimental, apart from the normal pipeline: never writes pipeline.json,
        # methods.json or build/GAME (tools/parcial.py)
        os.environ['UNITYRECOMP_LAYOUT_UNITY'] = (sys.argv[sys.argv.index("--versao") + 1] if "--versao" in sys.argv else
                                                  open(os.path.join(ROOT, 'jogos', sys.argv[2], 'unity.txt'),
                                                       encoding='utf-8-sig').read().strip())
        run(os.path.join(HERE, "parcial.py"), *sys.argv[2:])
        return
    if len(sys.argv) >= 3 and sys.argv[1] == "experimental":
        # forced experimental compilation (tools/experimental.py): every metadata-independent
        # stage, recoverable failures recorded and skipped; never touches build/GAME or run/GAME
        run(os.path.join(HERE, "experimental.py"), *sys.argv[2:])
        return
    if len(sys.argv) < 3:
        raise SystemExit(USAGE)
    cmd, game = sys.argv[1], sys.argv[2]
    if cmd == "native":
        # dur.bat native GAME LIB [--install DIR]: a generic ARM64 library of
        # the game into a Windows x64 DLL (tools/native_build.py)
        run(os.path.join(HERE, "native_build.py"), *sys.argv[2:])
        return
    import dur_setup
    if cmd in ("novo", "tudo"):
        if len(sys.argv) < 4:
            raise SystemExit(USAGE)
        if not dur_setup.novo(game, sys.argv[3]):
            raise SystemExit("o jogo tem bloqueios (jogos/%s/verificacao.json)" % game)
    # UnityRecomp: version-specific registration layout
    # Set after extraction so subprocesses inherit the correct game version.
    os.environ.pop('UNITYRECOMP_LAYOUT_UNITY', None)
    unity_file = os.path.join(ROOT, 'jogos', game, 'unity.txt')
    if os.path.isfile(unity_file):
        with open(unity_file, encoding='utf-8-sig') as vf:
            os.environ['UNITYRECOMP_LAYOUT_UNITY'] = vf.read().strip()
    if cmd in ("unity", "tudo"):
        dur_setup.unity(game)
    if cmd in ("localizar", "tudo"):
        locate(game)
    if cmd in ("analyze", "all", "tudo"):
        analyze(game)
        if not os.path.exists(os.path.join(ROOT, "jogos", game, "lsda.json")):
            lsda(game)
    if cmd in ("translate", "all", "tudo"):
        translate(game)
    if cmd in ("glue", "all", "tudo"):
        glue(game)
    if cmd in ("build", "tudo"):
        build(game)
    if cmd in ("dados", "tudo"):
        dur_setup.dados(game)
    if cmd == "verificar":
        dur_setup.verificar(game)
    if cmd in ("deps", "tudo"):
        import native_deps
        found = native_deps.main(game, "--listar" in sys.argv[3:])
        # a dependency in the game's Java code (MMKV...) needs the Android host
        if cmd == "tudo" and native_deps.needs_jvm(game, found):
            run(os.path.join(HERE, "java_runtime.py"), game)
    if cmd == "java":
        run(os.path.join(HERE, "java_survey.py"), os.path.join(ROOT, "jogos", game))
    if cmd == "jvm":
        run(os.path.join(HERE, "java_runtime.py"), game, *sys.argv[3:])


if __name__ == "__main__":
    main()
