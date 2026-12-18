"""Experimental partial mode (dur.bat parcial JOGO): runs the stages of the pipeline
that do not depend on the game's global-metadata.dat, and records which ones do.

It exists for games whose metadata cannot be read (protected or encrypted, such as
the current Free Fire). The metadata is never decrypted, guessed or replaced by a
fictitious one; protections are not disabled. Everything is written apart from the
normal pipeline:

  jogos/JOGO/parcial/            relatorio.json, runtime_names*.json, logs
  build/JOGO-parcial/            translated sample, runtime-only GameAssembly.dll
  reports/PARCIAL_JOGO.md        the report

Stages (each PASS / FAIL / BLOCKED / NOT TESTED, with evidence):
  1 elf          functions (FDE), exception tables (LSDA), sections, imports
  2 metadata     signature only: is the file readable as IL2CPP metadata?
  3 perfil       .NET profile measured by matching both references (3.5 / 4.x)
  4 runtime      runtime functions named by matching the reference libil2cpp
                 (exports, strings, call lists; -O2 and -Os); no metadata
  4b codigo      share of .text that is valid ARM64 in the file (control: an unprotected
                 build decodes 100%); measured, never investigated
  5 traducao     a sample of the game's functions translated ARM64 -> C++ and
                 compiled for x64 (coverage of the translator on this binary)
  6 runtime_win  the official Unity runtime (libil2cpp of the same version) built
                 for Windows x64 without game code (stub mode), exports checked
                 against what the official UnityPlayer.dll looks up
  7 nativas      the game's other native libraries, classified (protections are
                 listed, never translated or run)
  8 dados        serialized files: format, version, build target
  9 engine       the game's libunity.so against the official one (tools/engine_diff.py)
 10 componentes  translator self-test, JNI tests and the diagnostic executable
                 (results read from their own reports when present)

usage: python -I parcial.py JOGO [--amostra N] [--sem-build]   (via dur.bat: MSVC env)
"""
import collections
import glob
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = [sys.executable, "-I"]
sys.path.insert(0, HERE)
import toolchain  # noqa: E402

CLANG_CL = toolchain.clang_cl()

# libraries whose purpose is protection / integrity: inventoried only
PROTECTION = {"libGGP.so": "anti-cheat/anti-tamper (empacotada, autodecifrável)",
              "libgpdeku.so": "anti-cheat/anti-tamper"}
OPEN_SOURCE = {"libfreetype.so": "FreeType", "libharfbuzz.so": "HarfBuzz", "libmp3lame.so": "LAME (MP3)",
               "libjingle_peerconnection_so.so": "WebRTC (libjingle)"}


class Report:
    def __init__(self, game, out):
        self.game, self.out = game, out
        self.stages = []

    def add(self, key, title, status, evidence, depends_on_metadata=False, details=None):
        st = {"etapa": key, "titulo": title, "status": status, "depende_da_metadata": depends_on_metadata,
              "evidencias": evidence}
        if details is not None:
            st["detalhes"] = details
        self.stages.append(st)
        print("[%s] %s: %s" % (status, title, evidence[0] if evidence else ""), flush=True)
        self.save()

    def save(self):
        json.dump({"jogo": self.game, "gerado": time.strftime("%Y-%m-%d %H:%M:%S"), "etapas": self.stages},
                  open(os.path.join(self.out, "relatorio.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)


def sh(cmd, log=None, cwd=None):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", cwd=cwd)
    if log:
        with open(log, "w", encoding="utf-8") as f:
            f.write(r.stdout + r.stderr)
    return r


def entropy(b):
    if not b:
        return 0.0
    c = collections.Counter(b)
    n = len(b)
    return -sum(v / n * math.log2(v / n) for v in c.values())


# ----------------------------------------------------------------- stages

def stage_elf(rep, g, so):
    from elftools.elf.elffile import ELFFile
    from elftools.elf.dynamic import DynamicSection
    fj, lj = os.path.join(g, "functions.json"), os.path.join(g, "lsda.json")
    if not os.path.exists(fj):
        r = sh(PY + [os.path.join(HERE, "elf_functions.py"), so, fj])
        if r.returncode:
            rep.add("elf", "Análise ELF", "FAIL", ["elf_functions.py falhou"])
            return None
    if not os.path.exists(lj):
        sh(PY + [os.path.join(HERE, "recomp", "lsda_elf.py"), so, fj, lj])
    funcs = json.load(open(fj))["functions"]
    lsda = json.load(open(lj)) if os.path.exists(lj) else {}
    with open(so, "rb") as f:
        e = ELFFile(f)
        secs = {s.name: (s["sh_addr"], s["sh_size"]) for s in e.iter_sections()}
        needed, exports = [], 0
        for s in e.iter_sections():
            if isinstance(s, DynamicSection):
                needed = [t.needed for t in s.iter_tags() if t.entry.d_tag == "DT_NEEDED"]
        dyn = e.get_section_by_name(".dynsym")
        if dyn:
            exports = sum(1 for s in dyn.iter_symbols() if s["st_shndx"] != "SHN_UNDEF" and s["st_value"])
        t0, tsz = secs.get(".text", (0, 0))
    n_lsda = len(lsda.get("functions", lsda)) if isinstance(lsda, dict) else len(lsda)
    ev = ["%d funções (FDE) em %s" % (len(funcs), ", ".join(sorted({f["sec"] for f in funcs}))),
          "%d funções com LSDA (tabelas de exceção C++)" % n_lsda,
          "seção il2cpp: %s" % ("presente" if "il2cpp" in secs else "AUSENTE (a fronteira gerado/runtime depende só da análise)"),
          ".text: %.1f MB; %d exportações; DT_NEEDED: %s" % (tsz / 1e6, exports, ", ".join(needed))]
    rep.add("elf", "Análise ELF (funções, LSDA, seções)", "PASS", ev,
            details={"funcoes": len(funcs), "lsda": n_lsda, "secao_il2cpp": "il2cpp" in secs, "needed": needed,
                     "exportacoes": exports})
    return funcs


def stage_metadata(rep, meta):
    dependent = ["localizar: CodeRegistration/MetadataRegistration (pipeline.json, game_config.cpp)",
                 "il2cpp_metadata.py: métodos, tipos e tokens (methods.json)",
                 "generated_set.py: conjunto de código gerado pelas tabelas de registro",
                 "icall_names.py: nomes das icalls pelos métodos",
                 "gen_bridges.py: invokers, geradores de atributos, marshaling",
                 "sibling_names.py: nomes de jogos irmãos (mesma versão de metadata)",
                 "build do GameAssembly.dll com o código do jogo; dados -> run/JOGO jogável"]
    if not os.path.exists(meta):
        rep.add("metadata", "global-metadata.dat", "BLOCKED", ["arquivo ausente"], True, {"etapas_dependentes": dependent})
        return False
    head = open(meta, "rb").read(8)
    sanity = struct.unpack("<I", head[:4])[0]
    if sanity == 0xFAB11BAF:
        rep.add("metadata", "global-metadata.dat", "PASS", ["assinatura IL2CPP presente, versão %d" % struct.unpack("<i", head[4:])[0]], True)
        return True
    sample = open(meta, "rb").read(1 << 20)
    rep.add("metadata", "global-metadata.dat", "BLOCKED",
            ["sem a assinatura IL2CPP 0xFAB11BAF (lido: %#010x); %d bytes; entropia do primeiro MB %.2f bits/byte"
             % (sanity, os.path.getsize(meta), entropy(sample)),
             "o arquivo é protegido pelo publisher e NÃO é decifrado nem substituído (regra do projeto)"],
            True, {"etapas_dependentes": dependent})
    return False


def match(so, fj, ref, out, log):
    r = sh(PY + [os.path.join(HERE, "match_runtime_elf.py"), so, fj, ref, out], log)
    if r.returncode or not os.path.exists(out):
        return None
    return json.load(open(out))


def stage_profile_and_runtime(rep, g, P, so, ver, sem_build):
    L = os.path.join(ROOT, "unity", ver, "editor_data", "il2cpp")
    fj = os.path.join(g, "functions.json")
    results = {}
    for prof, suffix, extra in (("net35", "_net35", ["--net35"]), ("net4", "", [])):
        ref = os.path.join(ROOT, "build", "ref_arm64_" + ver + suffix)
        if not os.path.isdir(ref):
            if sem_build:
                continue
            r = sh(PY + [os.path.join(HERE, "build_ref_arm64.py"), "--unity-il2cpp", L, "--out", ref] + extra,
                   os.path.join(P, "ref_%s.log" % prof))
            if r.returncode:
                continue
        out = os.path.join(P, "runtime_names_%s.json" % prof)
        names = json.load(open(out)) if os.path.exists(out) else match(so, fj, ref, out, os.path.join(P, "match_%s.log" % prof))
        if names is not None:
            results[prof] = (ref, names)
    if not results:
        rep.add("perfil", "Perfil .NET", "FAIL", ["nenhuma referência ARM64 disponível"])
        rep.add("runtime", "Funções do runtime nomeadas", "NOT TESTED", ["sem referência"])
        return None, None
    counts = {p: len(n) for p, (_, n) in results.items()}
    best = max(counts, key=counts.get)
    if len(counts) == 2:
        other = [p for p in counts if p != best][0]
        margin = counts[best] - counts[other]
        status = "PASS" if margin > 0.05 * counts[best] else "WARN"
        ev = ["referência %s: %d funções casadas; %s: %d" % (best, counts[best], other, counts[other]),
              "perfil escolhido: %s (medido no ELF, sem a metadata)" % best]
    else:
        status, ev = "WARN", ["só a referência %s existe (%d funções); perfil não confirmado" % (best, counts[best])]
    rep.add("perfil", "Perfil .NET (3.5 x 4.x) pela comparação das referências", status, ev, details=counts)

    ref, names = results[best]
    # -Os reference: old NDK compilers emit code closer to -Os (as in Barbosa)
    ref_os = ref + "_Os"
    added = 0
    if not os.path.isdir(ref_os) and not sem_build:
        sh(PY + [os.path.join(HERE, "build_ref_arm64.py"), "--unity-il2cpp", L, "--out", ref_os, "--opt=-Os"]
           + (["--net35"] if best == "net35" else []), os.path.join(P, "ref_%s_Os.log" % best))
    if os.path.isdir(ref_os):
        out_os = os.path.join(P, "runtime_names_%s_Os.json" % best)
        more = json.load(open(out_os)) if os.path.exists(out_os) else match(so, fj, ref_os, out_os, os.path.join(P, "match_%s_Os.log" % best))
        if more:
            for k, v in more.items():
                if k not in names:
                    names[k] = dict(v, why="ref -Os: " + v.get("why", ""))
                    added += 1
    json.dump(names, open(os.path.join(P, "runtime_names.json"), "w"), indent=1)
    why = collections.Counter(v.get("why", "?").split(":")[0].strip()[:24] for v in names.values())
    ref_total = len(glob.glob(os.path.join(ref, "*.o")))
    rep.add("runtime", "Funções do runtime nomeadas sem metadata", "PASS" if names else "FAIL",
            ["%d funções do runtime libil2cpp identificadas no ELF (%d da referência -Os)" % (len(names), added),
             "origem: " + ", ".join("%s %d" % kv for kv in why.most_common(6)),
             "não disponíveis sem metadata: nomes por icall (tabela de métodos) e por jogos irmãos",
             "referência: %s (%d objetos)" % (os.path.relpath(ref, ROOT), ref_total)],
            details={"total": len(names), "por_origem": dict(why), "perfil": best})
    return best, names


def stage_code(rep, g, so, funcs, names):
    """How much of .text decodes as ARM64. Compiled code has no undecodable words
    (control: Barbosa, 0.000 in every MB); words that do not decode mean bytes that
    are not instructions in the file. Measured only: what they are is not
    investigated (that would be reverse-engineering the protection)."""
    import random
    import capstone
    from elftools.elf.elffile import ELFFile
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    with open(so, "rb") as f:
        e = ELFFile(f)
        sec = e.get_section_by_name(".text")
        a0, data = sec["sh_addr"], sec.data()
    text = [f for f in funcs if f["sec"] == ".text" and a0 <= f["addr"] < a0 + len(data)]
    rng = random.Random(7)
    sample = rng.sample(text, min(20000, len(text)))
    cls, nbytes, rt = collections.Counter(), collections.Counter(), collections.Counter()
    invalid_funcs = []
    for f in sample:
        b = data[f["addr"] - a0:f["addr"] - a0 + f["size"]]
        n = len(b) // 4
        bad = sum(1 for i in range(n) if not list(md.disasm(b[i * 4:i * 4 + 4], 0)))
        k = "valida" if bad == 0 else ("invalida" if n and bad / n > 0.05 else "poucas")
        cls[k] += 1
        nbytes[k] += f["size"]
        if names and "%#x" % f["addr"] in names:
            rt[k] += 1
        if k == "invalida":
            invalid_funcs.append(f["addr"])
    # per MB: share of undecodable words (1024 evenly spaced words per window)
    windows = []
    for off in range(0, len(data), 1 << 20):
        blk = data[off:off + (1 << 20)]
        step = max(4, (len(blk) // 1024) & ~3)
        idx = range(0, len(blk) - 4, step)
        windows.append(sum(1 for i in idx if not list(md.disasm(blk[i:i + 4], 0))) / max(1, len(idx)))
    tot = sum(nbytes.values()) or 1
    share = nbytes["invalida"] / tot
    ev = ["amostra de %d funções de .text: %d só com instruções válidas, %d com mais de 5%% de palavras que não são ARM64 (%.1f%% dos bytes)"
          % (len(sample), cls["valida"], cls["invalida"], 100 * share),
          "por MB de .text: %.1f%% a %.1f%% das palavras não decodificam, em todas as %d janelas (controle: Barbosa, mesmo jogo sem esta proteção, 0,0%%)"
          % (100 * min(windows), 100 * max(windows), len(windows)),
          "funções do runtime nomeado na amostra: %d válidas, %d com palavras inválidas" % (rt["valida"], rt["invalida"]),
          "consistente com código cifrado no arquivo e decifrado em execução pela proteção (libil2cpp.so tem DT_NEEDED libthor_utils.so); "
          "o mecanismo NÃO foi investigado",
          "essas funções não podem ser traduzidas estaticamente: o código delas só existe depois que a proteção roda"]
    rep.add("codigo", "Integridade do código de libil2cpp.so (instruções válidas no arquivo)", "BLOCKED" if share > 0.01 else "PASS",
            ev, False, {"amostra": dict(cls), "bytes": {k: v for k, v in nbytes.items()}, "janelas_mb_invalidas": windows,
                        "runtime_nomeado": dict(rt), "exemplos_invalidas": ["%#x" % a for a in invalid_funcs[:50]]})


def stage_translation(rep, g, B, so, funcs, names, amostra, sem_build):
    if not funcs:
        rep.add("traducao", "Tradução de amostra", "NOT TESTED", ["sem funções"])
        return
    out = os.path.join(B, "traducao_amostra")
    os.makedirs(out, exist_ok=True)
    text = [f for f in funcs if f["sec"] in (".text", "il2cpp")]
    runtime = {int(k, 16) for k in (names or {})}
    pick = {f["addr"]: f for f in text if f["addr"] in runtime}
    step = max(1, len(text) // max(1, amostra))
    for f in text[::step]:
        pick.setdefault(f["addr"], f)
    table = {"functions": [{"addr": f["addr"], "size": f["size"], "name": (names or {}).get("%#x" % f["addr"], {}).get("name", "f_%x" % f["addr"])}
                           for f in sorted(pick.values(), key=lambda x: x["addr"])]}
    tj = os.path.join(B, "amostra_table.json")
    json.dump(table, open(tj, "w"))
    log = os.path.join(B, "traducao_amostra.log")
    cmd = PY + [os.path.join(HERE, "recomp", "arm64_recomp.py"), so, tj, out, "--all-functions", os.path.join(g, "functions.json"),
                "--split", "24"]
    if os.path.exists(os.path.join(g, "lsda.json")):
        cmd += ["--lsda", os.path.join(g, "lsda.json")]
    t0 = time.time()
    r = sh(cmd, log)
    text_log = open(log, encoding="utf-8", errors="replace").read()
    m = re.search(r"functions: (\d+)\s+fully translated: (\d+)\s+instructions: (\d+)", text_log)
    if r.returncode or not m:
        rep.add("traducao", "Tradução ARM64 -> C++ de uma amostra", "FAIL", ["arm64_recomp.py falhou (%s)" % os.path.relpath(log, ROOT)])
        return
    unsupported = collections.Counter()
    for u in re.finditer(r"unsupported\s+(\d+)\s+(\S+)", text_log):
        unsupported[u.group(2)] += int(u.group(1))
    nf, full, ni = int(m.group(1)), int(m.group(2)), int(m.group(3))
    # which functions hold the instructions without translation (name, address, mnemonics)
    holders = []
    for src in sorted(glob.glob(os.path.join(out, "recomp_*.cpp"))):
        cur = None
        for line in open(src, encoding="utf-8", errors="replace"):
            if line.startswith("// ") and not line.startswith("//  "):
                cur = {"nome": line[3:].strip(), "endereco": None, "instrucoes": collections.Counter()}
            elif line.startswith("void f_") and cur is not None:
                cur["endereco"] = "0x" + line[7:].split("(")[0]
                holders.append(cur)
            elif "Unimplemented(c, " in line and holders:
                mn = re.search(r'Unimplemented\(c, 0x[0-9a-f]+, "([^" ]+)', line)
                holders[-1]["instrucoes"][mn.group(1) if mn else "?"] += 1
    holders = [dict(h, instrucoes=dict(h["instrucoes"])) for h in holders if h["instrucoes"]]
    runtime_named = {(names or {}).get(h["endereco"], {}).get("name") for h in holders} - {None}
    ev = ["%d funções (%d do runtime nomeado + amostra a cada %d de %d), %d totalmente traduzidas (%.2f%%), %d instruções, %.0fs"
          % (nf, len(runtime & set(pick)), step, len(text), full, 100.0 * full / max(1, nf), ni, time.time() - t0),
          "instruções sem tradução: " + (", ".join("%s %d" % kv for kv in unsupported.most_common(12)) or "nenhuma"),
          "funções com instruções sem tradução: %d (%d delas são do runtime nomeado): %s"
          % (len(holders), len(runtime_named),
             "; ".join("%s %s %s" % (h["endereco"], h["nome"][:60], ",".join(sorted(h["instrucoes"]))) for h in holders[:8]))]
    status = "PASS"
    # compile the translated C++ for x64 (what build_gameassembly does with recomp_gen)
    if not sem_build:
        flags = ["--target=x86_64-pc-windows-msvc", "/nologo", "/EHsc", "/MT", "/GS-", "/O1", "/std:c++17", "-Wno-everything",
                 "/DNOMINMAX", "/I" + os.path.join(ROOT, "recomp", "runtime"), "/I" + out, "-mcx16", "/c"]
        srcs = sorted(glob.glob(os.path.join(out, "recomp_*.cpp")))
        objdir = os.path.join(B, "traducao_obj")
        os.makedirs(objdir, exist_ok=True)
        import concurrent.futures
        fails = []

        def comp(s):
            return s, sh([CLANG_CL] + flags + [s, "/Fo" + os.path.join(objdir, os.path.basename(s)[:-4] + ".obj")])

        with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 4) - 2)) as ex:
            for s, rr in ex.map(comp, srcs):
                if rr.returncode:
                    fails.append((os.path.basename(s), (rr.stdout + rr.stderr)[-600:]))
        ev.append("C++ gerado compilado para x64: %d de %d arquivos" % (len(srcs) - len(fails), len(srcs)))
        if fails:
            status = "FAIL"
            ev.append("primeira falha: %s: %s" % fails[0])
    rep.add("traducao", "Tradução ARM64 -> C++ de uma amostra do jogo", status, ev,
            details={"funcoes": nf, "totalmente_traduzidas": full, "instrucoes": ni, "sem_traducao": dict(unsupported),
                     "funcoes_com_instrucoes_sem_traducao": holders})


def player_variation(ver):
    """win64 non-development IL2CPP player folder (2019.3+ names it win64_player_*)."""
    vr = os.path.join(ROOT, "unity", ver, "windowsstandalonesupport", "Variations")
    for v in ("win64_nondevelopment_il2cpp", "win64_player_nondevelopment_il2cpp"):
        if os.path.exists(os.path.join(vr, v, "UnityPlayer.dll")):
            return os.path.join(vr, v)
    return os.path.join(vr, "win64_nondevelopment_il2cpp")


def player_il2cpp_imports(ver):
    var = player_variation(ver)
    dll = os.path.join(var, "UnityPlayer.dll")
    if not os.path.exists(dll):
        return None, dll
    data = open(dll, "rb").read()
    found = {m.decode() for m in re.findall(rb"(?<![A-Za-z0-9_])(il2cpp_[a-z0-9_]+)\x00", data)}
    # only names of the official API (il2cpp-api-functions.h): the player also holds
    # other il2cpp_* strings, such as the folder Data/il2cpp_data
    api_h = os.path.join(ROOT, "unity", ver, "editor_data", "il2cpp", "libil2cpp", "il2cpp-api-functions.h")
    if os.path.exists(api_h):
        api = set(re.findall(r"DO_API(?:_NO_RETURN)?\s*\([^,]+,\s*(il2cpp_\w+)", open(api_h, encoding="utf-8", errors="replace").read()))
        if api:
            found &= api
    return sorted(found), dll


def stage_runtime_windows(rep, game, g, B, ver, profile, sem_build):
    out = os.path.join(B, "runtime")
    cfg = os.path.join(B, "cfg")
    os.makedirs(os.path.join(cfg, "apk", "assets", "bin", "Data"), exist_ok=True)
    boot = os.path.join(g, "apk", "assets", "bin", "Data", "boot.config")
    if os.path.exists(boot):  # incremental GC settings of the game's build (il2cpp_versions.gc_defines)
        shutil.copy2(boot, os.path.join(cfg, "apk", "assets", "bin", "Data", "boot.config"))
    gc_path = os.path.join(cfg, "game_config.cpp")
    with open(gc_path, "w") as f:
        f.write("// dur.bat parcial: runtime-only build (no game code, stub mode). The registration\n"
                "// tables come from the metadata, which is not readable for this game: all zero.\n"
                '#include "game_config.h"\nnamespace recomp\n{\n    const GameConfig g_game = { "%s (parcial)", 0, 0, 0, 0 };\n}\n' % game)
    from il2cpp_versions import source_layout
    d = source_layout(ver)
    mdv = d["version"] if d else 24
    dll = os.path.join(out, "GameAssembly.dll")
    if not sem_build:
        L = os.path.join(ROOT, "unity", ver, "editor_data", "il2cpp")
        t0 = time.time()
        r = sh(PY + [os.path.join(HERE, "build_gameassembly.py"), "--unity-il2cpp", L, "--game-config", gc_path, "--out", out,
                     "--metadata-version", str(mdv), "--net-profile", profile or "auto"], os.path.join(B, "runtime_build.log"))
        if r.returncode or not os.path.exists(dll):
            rep.add("runtime_win", "Runtime Unity %s para Windows x64" % ver, "FAIL",
                    ["build_gameassembly.py falhou (%s)" % os.path.relpath(os.path.join(B, "runtime_build.log"), ROOT)])
            return
        took = time.time() - t0
    else:
        took = 0
    if not os.path.exists(dll):
        rep.add("runtime_win", "Runtime Unity %s para Windows x64" % ver, "NOT TESTED", ["--sem-build"])
        return
    from native_analyze import pe_exports
    exported = pe_exports(dll)
    wanted, player = player_il2cpp_imports(ver)
    ev = ["%s: %.1f MB, %d exportações (libil2cpp %s, metadata v%d das fontes, perfil %s, %.0fs)"
          % (os.path.relpath(dll, ROOT), os.path.getsize(dll) / 1e6, len(exported), ver, mdv, profile, took)]
    status = "PASS"
    if wanted is None:
        ev.append("UnityPlayer.dll oficial ausente: exportações não conferidas")
        status = "WARN"
    else:
        missing = [n for n in wanted if n not in exported]
        ev.append("UnityPlayer.dll oficial procura %d funções il2cpp_*: %d exportadas, %d ausentes%s"
                  % (len(wanted), len(wanted) - len(missing), len(missing), (": " + ", ".join(missing[:12])) if missing else ""))
        if missing:
            status = "WARN"
    # load test: the DLL and its imports resolve in this process (no il2cpp_init: no game)
    # newer players ship baselib.dll next to GameAssembly.dll (the build links against it)
    r = sh([sys.executable, "-I", "-c",
            "import ctypes,os,sys; os.add_dll_directory(sys.argv[2]) if os.path.isdir(sys.argv[2]) else None; "
            "h=ctypes.WinDLL(sys.argv[1]); print('ok', hex(h._handle))", dll, player_variation(ver)])
    ev.append("carregamento (LoadLibrary): " + ("OK" if r.returncode == 0 else "FALHOU " + r.stderr.strip()[-200:]))
    if r.returncode:
        status = "FAIL"
    rep.add("runtime_win", "Runtime oficial Unity %s compilado para Windows x64 (sem código do jogo)" % ver, status, ev,
            details={"dll": dll, "exportacoes": len(exported), "metadata_version_fontes": mdv})


def stage_native_libs(rep, g):
    from elftools.elf.elffile import ELFFile
    lib = os.path.join(g, "apk", "lib", "arm64-v8a")
    rows = []
    for f in sorted(os.listdir(lib)):
        if not f.endswith(".so") or f in ("libil2cpp.so", "libunity.so", "libmain.so"):
            continue
        p = os.path.join(lib, f)
        try:
            with open(p, "rb") as fh:
                e = ELFFile(fh)
                text = e.get_section_by_name(".text")
                ent = entropy(text.data()[: 1 << 20]) if text else 0.0
                dyn = e.get_section_by_name(".dynsym")
                exports = [s.name for s in dyn.iter_symbols() if s["st_shndx"] != "SHN_UNDEF" and s["st_value"]] if dyn else []
        except Exception as ex:  # noqa: BLE001
            ent, exports = 0.0, []
        if f in PROTECTION:
            kind, action = "proteção", "não traduzida nem executada (regra do projeto)"
        elif f.startswith(("libFirebase", "libcrashlytics")):
            kind, action = "SDK Firebase/Crashlytics", "builds Windows oficiais (tabela PLUGINS) quando existirem"
        elif f in OPEN_SOURCE:
            kind, action = "código aberto (%s)" % OPEN_SOURCE[f], "candidata a dur native ou build Windows do upstream"
        else:
            kind, action = "biblioteca do jogo/SDK", "dur native (precisa das raízes P/Invoke: methods.json, depende da metadata)"
        packed = ent > 7.0
        rows.append({"lib": f, "mb": round(os.path.getsize(p) / 1e6, 2), "exportacoes": len(exports), "entropia_text": round(ent, 2),
                     "tipo": kind, "acao": action, "empacotada": packed})
    prot = [r_["lib"] for r_ in rows if r_["lib"] in PROTECTION]
    rep.add("nativas", "Outras bibliotecas nativas", "PASS",
            ["%d bibliotecas; proteções (inventariadas, não tocadas): %s" % (len(rows), ", ".join(prot) or "nenhuma"),
             "empacotadas (.text com entropia > 7): %s" % (", ".join(r_["lib"] for r_ in rows if r_["empacotada"]) or "nenhuma"),
             "as raízes P/Invoke de cada biblioteca vêm da metadata: a tradução delas fica bloqueada junto"],
            details=rows)


def stage_data(rep, g):
    data = os.path.join(g, "apk", "assets", "bin", "Data")
    if not os.path.isdir(data):
        rep.add("dados", "Dados serializados", "NOT TESTED", ["sem Data"])
        return
    files = [os.path.join(data, f) for f in os.listdir(data) if os.path.isfile(os.path.join(data, f))]
    fmt, ver, tgt, kinds = collections.Counter(), collections.Counter(), collections.Counter(), collections.Counter()
    for p in files:
        try:
            with open(p, "rb") as fh:
                h = fh.read(64)
        except OSError:
            continue
        if h.startswith(b"UnityFS"):
            kinds["UnityFS"] += 1
            continue
        if len(h) < 20:
            kinds["pequeno"] += 1
            continue
        # SerializedFile header (big endian): metadataSize, fileSize, version, dataOffset (v<22)
        mver = struct.unpack(">I", h[8:12])[0]
        if 9 <= mver <= 30:
            kinds["SerializedFile"] += 1
            fmt[mver] += 1
            off = 20 if mver < 22 else 48
            if mver >= 22:
                pass
            # Unity version string after the header (v9+: endianness byte + 3 reserved)
            try:
                with open(p, "rb") as fh:
                    fh.seek(off)
                    tail = fh.read(64)
                s = tail.split(b"\0")[0].decode("ascii", "replace")
                if re.match(r"\d{4}\.\d", s):
                    ver[s] += 1
                    t = struct.unpack("<I", tail[len(s) + 1:len(s) + 5])[0]
                    tgt[t] += 1
            except Exception:  # noqa: BLE001
                pass
        else:
            kinds["outro (.resource/.resS/dados)"] += 1
    status = "WARN" if any(k >= 22 for k in fmt) else "PASS"
    rep.add("dados", "Dados serializados (independem da metadata IL2CPP)", status,
            ["%d arquivos em Data: %s" % (len(files), ", ".join("%s %d" % kv for kv in kinds.most_common())),
             "formato do SerializedFile: %s; versão gravada: %s; build target: %s"
             % (dict(fmt), dict(ver), dict(tgt)),
             "formato 22 com versão 2018.4: engine modificado (a 2018.4 oficial grava 17); conversão necessária"
             if any(k >= 22 for k in fmt) else "formato do oficial"],
            details={"tipos": dict(kinds), "formatos": {str(k): v for k, v in fmt.items()}, "versoes": dict(ver),
                     "targets": {str(k): v for k, v in tgt.items()}})


def stage_engine(rep, g, ver, P):
    official = os.path.join(ROOT, "unity", ver, "androidplayer")
    if not os.path.isdir(official):
        rep.add("engine", "libunity.so do jogo x oficial", "NOT TESTED",
                ["player Android oficial %s não instalado (dur.bat unity install %s --android)" % (ver, ver)])
        return
    out = os.path.join(P, "engine_diff.json")
    r = sh(PY + [os.path.join(HERE, "engine_diff.py"), os.path.join(g, "apk", "lib", "arm64-v8a", "libunity.so"), official, out],
           os.path.join(P, "engine_diff.log"))
    if r.returncode or not os.path.exists(out):
        rep.add("engine", "libunity.so do jogo x oficial", "FAIL", ["engine_diff.py falhou (%s)" % os.path.relpath(os.path.join(P, "engine_diff.log"), ROOT)])
        return
    d = json.load(open(out, encoding="utf-8"))
    rep.add("engine", "libunity.so do jogo x oficial %s" % ver, "PASS", d["resumo"], details=d)


def stage_components(rep):
    ev, status = [], "PASS"
    res = os.path.join(ROOT, "build", "tradutor_teste", "resultado.json")
    if os.path.exists(res):
        d = json.load(open(res, encoding="utf-8"))
        ev.append("autoteste do tradutor (dur.bat test-tradutor): %d casos, %d execuções, %d PASS, %d FAIL"
                  % (d["casos"], d["execucoes"], d["pass"], d["fail"]))
        status = "PASS" if not d["fail"] else "FAIL"
    else:
        ev.append("autoteste do tradutor: não executado (dur.bat test-tradutor)")
        status = "WARN"
    diag = os.path.join(ROOT, "reports", "diag", "dur_diag.json")
    if os.path.exists(diag):
        d = json.load(open(diag, encoding="utf-8"))
        by = collections.Counter(t["status"] for t in d["testes"])
        ev.append("executável de diagnóstico (dur.bat diag, %s): %s" % (d.get("gerado", "?"), ", ".join("%s %d" % kv for kv in sorted(by.items()))))
        for t in d["testes"]:
            ev.append("  %s %s: %s" % (t["status"], t["nome"], t["detalhe"][:400]))
        if by.get("FAIL"):
            status = "FAIL"
        elif by.get("WARN") and status == "PASS":
            status = "WARN"
    else:
        ev.append("executável de diagnóstico: não executado (dur.bat diag)")
    rep.add("componentes", "Componentes independentes (tradutor, diagnóstico)", status, ev)


def write_md(rep, path, ver):
    L = []
    w = L.append
    w("# %s: compilação parcial experimental (sem metadata)\n" % rep.game)
    w("Gerado por `dur.bat parcial %s` em %s. Unity %s.\n" % (rep.game, time.strftime("%Y-%m-%d %H:%M"), ver))
    w("A metadata não foi decifrada, adivinhada nem substituída; nenhuma proteção foi desativada;")
    w("as bibliotecas de proteção foram só inventariadas.\n")
    w("| Etapa | Status | Depende da metadata | Evidência principal |\n|---|---|---|---|")
    for s in rep.stages:
        w("| %s | **%s** | %s | %s |" % (s["titulo"], s["status"], "sim" if s["depende_da_metadata"] else "não",
                                       (s["evidencias"][0] if s["evidencias"] else "").replace("|", "\\|")))
    w("")
    for s in rep.stages:
        w("## %s — %s\n" % (s["titulo"], s["status"]))
        for e in s["evidencias"]:
            w("* %s" % e)
        if s["etapa"] == "metadata" and s.get("detalhes"):
            w("\nEtapas que dependem da metadata (bloqueadas junto):\n")
            for e in s["detalhes"]["etapas_dependentes"]:
                w("* %s" % e)
        if s["etapa"] == "nativas" and s.get("detalhes"):
            w("\n| Biblioteca | MB | Exportações | Entropia .text | Tipo | Ação |\n|---|---|---|---|---|---|")
            for r_ in s["detalhes"]:
                w("| %s | %s | %s | %s | %s | %s |" % (r_["lib"], r_["mb"], r_["exportacoes"], r_["entropia_text"], r_["tipo"], r_["acao"]))
        w("")
    open(path, "w", encoding="utf-8").write("\n".join(L))


def main():
    a = sys.argv[1:]
    if not a:
        raise SystemExit(__doc__)
    game = a[0]
    amostra = int(a[a.index("--amostra") + 1]) if "--amostra" in a else 4000
    sem_build = "--sem-build" in a
    g = os.path.join(ROOT, "jogos", game)
    ver = open(os.path.join(g, "unity.txt"), encoding="utf-8-sig").read().strip()
    if "--versao" in a:  # engine forks: the version whose runtime the binary really matches
        ver = a[a.index("--versao") + 1]
    P = os.path.join(g, "parcial")
    B = os.path.join(ROOT, "build", game + "-parcial")
    os.makedirs(P, exist_ok=True)
    os.makedirs(B, exist_ok=True)
    so = os.path.join(g, "apk", "lib", "arm64-v8a", "libil2cpp.so")
    meta = os.path.join(g, "apk", "assets", "bin", "Data", "Managed", "Metadata", "global-metadata.dat")
    rep = Report(game, P)
    print("dur parcial %s (Unity %s): saída em %s e %s" % (game, ver, os.path.relpath(P, ROOT), os.path.relpath(B, ROOT)))
    funcs = stage_elf(rep, g, so)
    stage_metadata(rep, meta)
    profile, names = stage_profile_and_runtime(rep, g, P, so, ver, sem_build)
    if funcs:
        stage_code(rep, g, so, funcs, names)
    stage_translation(rep, g, B, so, funcs, names, amostra, sem_build)
    stage_runtime_windows(rep, game, g, B, ver, profile, sem_build)
    stage_native_libs(rep, g)
    stage_data(rep, g)
    stage_engine(rep, g, ver, P)
    stage_components(rep)
    md = os.path.join(ROOT, "reports", "PARCIAL_%s.md" % game)
    write_md(rep, md, ver)
    print("relatório: %s e %s" % (os.path.relpath(os.path.join(P, "relatorio.json"), ROOT), os.path.relpath(md, ROOT)))


if __name__ == "__main__":
    main()
