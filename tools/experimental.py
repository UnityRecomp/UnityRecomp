"""dur.bat experimental JOGO - forced experimental compilation of a game that the normal
pipeline refuses (encrypted metadata, engine fork...). Every stage that does not depend on the
metadata runs; a recoverable failure is recorded and the next stage still runs.

    dur.bat experimental JOGO [--reusar] [--so ETAPA,ETAPA] [--versoes V1,V2,...] [--segundos N]

Stages (outputs in jogos/JOGO/experimental/, report in reports/EXPERIMENTAL_JOGO.md):
  identificacao  APK, Unity version claimed by the files, engine changeset, ABIs, sizes
  dados          every file of assets/bin/Data identified and parsed (serialized_analyzer scan),
                 compared with the other games' scans present in the same folder
  conversor      sf_convert self test (own synthetic files) + format 22 -> 17 of all data (Data17)
  layout         object contents vs the official class layouts of several Unity versions;
                 the best match is the real engine base (used by the next stages)
  campos         newer-version fields named in the fork's libunity.so (engine_fields)
  compat         fork_compat dry run on Data17 with the best version
  tradutor       ARM64 -> x64 translator self test (dur.bat test-tradutor)
  parcial        code stages (dur.bat parcial JOGO --versao BEST)
  player         diagnostic player: official Windows Mono player of BEST + the game's data
                 (relabelled, retargeted, fork_compat, ETC->BC), our own DurDiag script:
                 resources from the game's ResourceManager + scenes, captures
  jni            Java/JNI dependencies of the native libraries
  rede           legitimate connectivity (DNS/TCP/TLS) of the endpoints readable in the APK
Never: inventing metadata, bypassing protections, disabling anti-cheat, faking authentication.
"""
import datetime
import glob
import json
import os
import subprocess
import sys
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
PY = [sys.executable]


def _find_unitypy_py():
    """Interpretador com UnityPy: o atual, senão as versões do lançador py (3.15 primeiro)."""
    cands = [[sys.executable]] + [["py", "-%s" % v] for v in ("3.15", "3.14", "3.13", "3.12")]
    for c in cands:
        try:
            r = subprocess.run(c + ["-c", "import UnityPy"], capture_output=True, timeout=60)
            if r.returncode == 0:
                return c
        except (OSError, subprocess.TimeoutExpired):
            pass
    return [sys.executable]


_PYU = None


def pyu():
    global _PYU
    if _PYU is None:
        _PYU = _find_unitypy_py()
    return _PYU

ALL = ["identificacao", "dados", "conversor", "layout", "campos", "compat", "tradutor", "parcial", "player", "jni", "rede"]
DEFAULT_VERSIONS = ["2018.4.12f1", "2019.4.30f1", "2020.3.48f1", "2021.3.56f1", "2022.3.11f1", "2022.3.30f1",
                    "2022.3.62f1", "6000.0.0f1"]


def sh(cmd, log, timeout=None):
    t = time.time()
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        r = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, cwd=ROOT, timeout=timeout)
    return r.returncode, round(time.time() - t, 1)


def tail(path, n=15):
    try:
        return open(path, encoding="utf-8", errors="replace").read().splitlines()[-n:]
    except OSError:
        return []


class Run:
    def __init__(self, game, args):
        self.game = game
        self.g = os.path.join(ROOT, "jogos", game)
        self.E = os.path.join(self.g, "experimental")
        self.L = os.path.join(self.E, "logs")
        os.makedirs(self.L, exist_ok=True)
        self.reuse = "--reusar" in args
        self.only = args[args.index("--so") + 1].split(",") if "--so" in args else ALL
        self.versions = args[args.index("--versoes") + 1].split(",") if "--versoes" in args else DEFAULT_VERSIONS
        self.seconds = int(args[args.index("--segundos") + 1]) if "--segundos" in args else 300
        self.rep_path = os.path.join(self.E, "relatorio.json")
        self.rep = json.load(open(self.rep_path, encoding="utf-8")) if os.path.exists(self.rep_path) else {}
        self.rep.update(jogo=game, iniciado=datetime.datetime.now().isoformat(timespec="seconds"))
        self.rep.setdefault("etapas", {})

    def stage(self, key, fn):
        if key not in self.only:
            return
        print("== %s" % key, flush=True)
        t = time.time()
        try:
            st, ev, det = fn()
        except Exception as e:  # noqa: BLE001 - recoverable: recorded, the pipeline goes on
            st, ev, det = "ERRO", ["%s: %s" % (type(e).__name__, e)], {"traceback": traceback.format_exc()[-3000:]}
        self.rep["etapas"][key] = {"status": st, "evidencias": ev, "detalhes": det, "s": round(time.time() - t, 1)}
        print("   %s  %s" % (st, "; ".join(ev)[:400]), flush=True)
        json.dump(self.rep, open(self.rep_path, "w", encoding="utf-8"), indent=1, ensure_ascii=False, default=str)

    # ------------------------------------------------------------------ stages

    def identificacao(self):
        log = os.path.join(self.L, "unity_detect.log")
        origin = open(os.path.join(self.g, "origem.txt"), encoding="utf-8").read().strip() \
            if os.path.exists(os.path.join(self.g, "origem.txt")) else None
        rc, s = sh(PY + [os.path.join(HERE, "unity_cli.py"), "detect", origin or self.game], log)
        lines = tail(log, 25)
        ver = open(os.path.join(self.g, "unity.txt")).read().strip()
        man = os.path.join(self.g, "apk", "AndroidManifest.xml")
        info = {"apk": origin, "apk_bytes": os.path.getsize(origin) if origin and os.path.exists(origin) else None,
                "unity_declarada": ver, "detect": lines}
        try:
            import android_manifest
            m = android_manifest.parse(open(man, "rb").read()) if hasattr(android_manifest, "parse") else None
            if m:
                info["manifest"] = {k: m.get(k) for k in ("package", "versionName", "versionCode") if isinstance(m, dict)}
        except Exception as e:  # noqa: BLE001
            info["manifest_erro"] = str(e)
        return "OK", ["Unity declarada nos arquivos: %s" % ver] + [l.strip() for l in lines if "changeset" in l or "ABI" in l][:3], info

    def dados(self):
        out = os.path.join(self.E, "scan_%s.json" % self.game)
        if not (self.reuse and os.path.exists(out)):
            rc, _ = sh(pyu() + [os.path.join(HERE, "serialized_analyzer.py"), "scan",
                             os.path.join(self.g, "apk", "assets", "bin", "Data"), out], os.path.join(self.L, "scan.log"))
            if rc:
                return "FAIL", tail(os.path.join(self.L, "scan.log"), 5), {}
        s = json.load(open(out, encoding="utf-8"))
        others = {os.path.basename(p)[5:-5]: json.load(open(p, encoding="utf-8"))
                  for p in glob.glob(os.path.join(self.E, "scan_*.json")) if not p.endswith("_%s.json" % self.game)}
        comp = {k: {"formatos": v["formatos"], "versoes": v["versoes_unity"], "objetos": v["objetos"]} for k, v in others.items()}
        ev = ["%d arquivos, %d SerializedFiles, formatos %s, versão gravada %s, target %s, type trees %d, ref types %d" % (
            s["arquivos"], s["tipos_de_arquivo"].get("SerializedFile", 0), s["formatos"], s["versoes_unity"], s["targets"],
            s["com_type_tree"], s["ref_types"]), "outros tipos: %s" % {k: v for k, v in s["tipos_de_arquivo"].items()
                                                                       if k != "SerializedFile"}]
        return "OK", ev, {"comparacao": comp}

    def conversor(self):
        rc, _ = sh(pyu() + [os.path.join(HERE, "sf_convert.py"), "--selftest"], os.path.join(self.L, "sf_selftest.log"))
        st = tail(os.path.join(self.L, "sf_selftest.log"), 1)
        if rc:
            return "FAIL", st, {}
        d17 = os.path.join(self.E, "Data17")
        if not (self.reuse and os.path.isdir(d17)):
            rc, _ = sh(PY + ["-I", os.path.join(HERE, "sf_convert.py"), os.path.join(self.g, "apk", "assets", "bin", "Data"), d17],
                       os.path.join(self.L, "sf_convert.log"))
        res = tail(os.path.join(self.L, "sf_convert.log"), 3)
        return ("OK" if not rc else "WARN"), ["autoteste: %s" % st[0] if st else "", "conversão: %s" % (res[0] if res else "?")], {}

    def layout(self):
        d17 = os.path.join(self.E, "Data17")
        lay = os.path.join(self.E, "layout")
        os.makedirs(lay, exist_ok=True)
        procs = []
        for v in self.versions:
            out = os.path.join(lay, "ff_%s.json" % v)
            if self.reuse and os.path.exists(out):
                continue
            procs.append(subprocess.Popen(pyu() + [os.path.join(HERE, "serialized_analyzer.py"), "layout", d17, out,
                                                "--per-class", "60", "--version", v],
                                          stdout=subprocess.DEVNULL, stderr=open(os.path.join(self.L, "layout_%s.log" % v), "w"),
                                          cwd=ROOT))
        for p in procs:
            p.wait()
        score = {}
        for v in self.versions:
            p = os.path.join(lay, "ff_%s.json" % v)
            if not os.path.exists(p):
                continue
            cl = json.load(open(p, encoding="utf-8"))["classes"]
            a = sum(c["exato"] for c in cl if c["classe"] != "MonoBehaviour")
            t = sum(c["amostras"] for c in cl if c["classe"] != "MonoBehaviour")
            score[v] = {"pct": round(100.0 * a / max(t, 1), 1),
                        "fora": ["%s %d/%d" % (c["classe"], c["exato"], c["amostras"]) for c in cl
                                 if c["exato"] < c["amostras"] and c["classe"] != "MonoBehaviour"][:12]}
        best = max(score, key=lambda v: score[v]["pct"]) if score else None
        self.rep["versao_base"] = best
        ev = ["%s: %.1f%%" % (v, score[v]["pct"]) for v in self.versions if v in score]
        ev.append("melhor: %s (fora: %s)" % (best, ", ".join(score[best]["fora"])) if best else "sem resultado")
        return ("OK" if best else "FAIL"), ev, score

    def campos(self):
        so = os.path.join(self.g, "apk", "lib", "arm64-v8a", "libunity.so")
        ver = open(os.path.join(self.g, "unity.txt")).read().strip()
        off = sorted(glob.glob(os.path.join(ROOT, "unity", ver, "androidplayer", "Variations", "il2cpp", "Release", "Libs",
                                            "arm64-v8a", "libunity.so")))
        if not off:
            return "SKIP", ["libunity.so oficial de %s ausente (unity install %s --android)" % (ver, ver)], {}
        out = os.path.join(self.E, "engine_fields.json")
        rc, _ = sh(PY + [os.path.join(HERE, "engine_fields.py"), so, off[0], ver, out, "2019.1.0f1", "2019.3.0f1",
                         "2019.4.0f1", "2020.1.0f1", "2020.2.0f1", "2021.1.0f1", "2021.2.0f1", "2021.3.0f1", "2022.1.0f1",
                         "2022.2.0f1", "2022.3.0f1"], os.path.join(self.L, "engine_fields.log"))
        r = json.load(open(out, encoding="utf-8"))
        n = sum(len(c["evidencia_fork"]) for c in r["classes"].values())
        newest = sorted({e.split("(")[1][:-1] for c in r["classes"].values() for e in c["evidencia_fork"]})
        return "OK", ["%d campos de versões posteriores presentes só no fork, em %d classes; o mais recente: %s" % (
            n, sum(1 for c in r["classes"].values() if c["evidencia_fork"]), newest[-1] if newest else "-")], {}

    def compat(self):
        best = self.rep.get("versao_base")
        if not best:
            return "SKIP", ["sem versão base (etapa layout)"], {}
        out = os.path.join(self.E, "fork_compat_dryrun.json")
        rc, _ = sh(pyu() + [os.path.join(HERE, "fork_compat.py"), os.path.join(self.E, "Data17"), "--version", best, "--dry-run",
                         "--report", out], os.path.join(self.L, "fork_compat.log"))
        if rc:
            return "FAIL", tail(os.path.join(self.L, "fork_compat.log"), 5), {}
        r = json.load(open(out, encoding="utf-8"))
        return "OK", ["%s: %d convertidos, %d sem conversão, %d já no layout oficial" % (
            c["classe"], c["convertidos"], c["sem_conversao"], c["stock"]) for c in r["classes"]], {}

    def tradutor(self):
        log = os.path.join(self.L, "test_tradutor.log")
        rc, _ = sh(["cmd", "/c", os.path.join(ROOT, "dur.bat"), "test-tradutor"], log)
        summary = [l for l in tail(log, 60) if "casos," in l or l.startswith("FAIL")]
        return ("OK" if rc == 0 else "FAIL"), summary or tail(log, 3), {}

    def parcial(self):
        best = self.rep.get("versao_base")
        log = os.path.join(self.L, "parcial.log")
        rj = os.path.join(self.g, "parcial", "relatorio.json")
        if not (self.reuse and os.path.exists(rj)):
            args = ["cmd", "/c", os.path.join(ROOT, "dur.bat"), "parcial", self.game] + (["--versao", best] if best else [])
            sh(args, log)
        r = json.load(open(rj, encoding="utf-8"))
        st = r.get("stages", r.get("etapas", {}))
        items = st.items() if isinstance(st, dict) else [(x.get("key") or x.get("etapa") or x.get("titulo"), x) for x in st]
        ev = ["%s: %s" % (k, v.get("status")) for k, v in items]
        return "OK", ev, {}

    def player(self):
        import diag_player
        import unity_versions
        best = self.rep.get("versao_base")
        if not best:
            return "SKIP", ["sem versão base"], {}
        if not os.path.exists(os.path.join(ROOT, "unity", best, "windowsstandalonesupport", "Variations",
                                           "win64_player_development_mono", "WindowsPlayer.exe")):
            unity_versions.install(best, mono=True)
        ev = []
        if not (self.reuse and os.path.isdir(diag_player.run_dir(self.game, ""))):
            diag_player.build(self.game, best, "win64_player_development_mono", 0, 19, "", set_version=best, compat=True)
            rc, _ = sh(pyu() + [os.path.join(HERE, "texture_compat.py"), os.path.join(diag_player.run_dir(self.game, ""),
                       self.game + "_diag_Data")], os.path.join(self.L, "texture_compat.log"))
            ev += tail(os.path.join(self.L, "texture_compat.log"), 1)
        diag_player.add_script(self.game, "", best)
        diag_player.resource_list(self.game, "")
        R = diag_player.run_dir(self.game, "")
        outd = os.path.join(R, "durdiag_out")
        import shutil
        shutil.rmtree(outd, ignore_errors=True)
        scenes = self.rep.get("cenas_diag", "57,14,39,30,64")
        res = diag_player.run(self.game, "", self.seconds, ["-durOut", outd, "-durResources",
                                                           os.path.join(R, "durdiag_resources.txt"), "-durScenes", scenes,
                                                           "-durWait", "5"])
        L = [json.loads(l) for l in open(os.path.join(outd, "diag.jsonl"), encoding="utf-8")] \
            if os.path.exists(os.path.join(outd, "diag.jsonl")) else []
        recs = [x for x in L if x["evento"] == "recurso"]
        cen = [x for x in L if x["evento"] == "cena"]
        aud = [x for x in recs if x.get("audio_rms")]
        ev += ["etapas do player: %s" % ", ".join(res["etapas"]),
               "recursos carregados: %d/%d" % (sum(x["ok"] for x in recs), len(recs)),
               "áudio decodificado (RMS > 0): %d" % sum(1 for x in aud if float(x["audio_rms"]) > 0),
               "shaders/materiais não suportados: %d" % sum(1 for x in recs if x.get("suportado") is False or
                                                            x.get("shader_suportado") is False),
               "cenas carregadas: %s" % ", ".join("%d %s (%d renderers)" % (x["indice"], x["nome"], x["renderers"]) for x in cen),
               "capturas: %s" % os.path.relpath(outd, ROOT)]
        ok = recs and all(x["ok"] for x in recs) and len(cen) == len(scenes.split(","))
        return ("OK" if ok else "WARN"), ev, {"resultado": res, "diag": L[:200]}

    def jni(self):
        origin = open(os.path.join(self.g, "origem.txt"), encoding="utf-8").read().strip()
        out = os.path.join(self.E, "jni_inventory.json")
        rc, _ = sh(PY + ["-I", os.path.join(HERE, "jni_inventory.py"), self.g, origin, out], os.path.join(self.L, "jni.log"))
        r = json.load(open(out, encoding="utf-8"))
        libs = r["libs"]
        return "OK", ["classes Java nomeadas pelas libs: %s" % r["resumo"],
                      "libs com JNI_OnLoad: %s" % ", ".join(k for k, v in libs.items() if v["jni_onload"])], {}

    def rede(self):
        out = os.path.join(self.E, "net_diag.json")
        rc, _ = sh(PY + ["-I", os.path.join(HERE, "net_diag.py"), self.g, out], os.path.join(self.L, "net_diag.log"), timeout=600)
        r = json.load(open(out, encoding="utf-8"))
        return "OK", ["hosts legíveis no APK: %d; DNS/TCP/TLS ok: %s" % (r["hosts_encontrados"], r["resumo"]),
                      "servidores de jogo: não legíveis (metadata cifrada / configuração baixada); nada foi enviado além do handshake"], {}

    # ------------------------------------------------------------------ report

    def write_md(self):
        p = os.path.join(ROOT, "reports", "EXPERIMENTAL_%s.md" % self.game)
        out = ["# dur.bat experimental %s" % self.game, "",
               "Gerado em %s. Versão base do motor (layout): **%s**." % (datetime.datetime.now().isoformat(timespec="seconds"),
                                                                         self.rep.get("versao_base")), "",
               "| etapa | status | evidências |", "|---|---|---|"]
        for k in ALL:
            e = self.rep["etapas"].get(k)
            if e:
                out.append("| %s | %s | %s |" % (k, e["status"], "<br>".join(x.replace("|", "/") for x in e["evidencias"] if x)))
        out += ["", "Detalhes: `jogos/%s/experimental/relatorio.json` e logs em `jogos/%s/experimental/logs/`." % (self.game, self.game)]
        open(p, "w", encoding="utf-8").write("\n".join(out) + "\n")
        print("relatório: %s" % os.path.relpath(p, ROOT))


def main():
    a = sys.argv[1:]
    if not a or a[0].startswith("-"):
        raise SystemExit(__doc__)
    try:
        import UnityPy  # noqa: F401
    except ImportError:
        alt = pyu()
        if alt != [sys.executable] and not os.environ.get("DUR_EXP_REEXEC"):
            os.environ["DUR_EXP_REEXEC"] = "1"
            raise SystemExit(subprocess.call(alt + [os.path.abspath(__file__)] + a))
        print("aviso: UnityPy indisponível; layout/compat/player podem falhar")
    r = Run(a[0], a[1:])
    for k in ALL:
        r.stage(k, getattr(r, k))
    r.write_md()


if __name__ == "__main__":
    main()
