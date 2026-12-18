"""dur.bat deps GAME [--listar]

Finds what a game needs besides its IL2CPP code and puts the Windows side in place.

Detection reads only the game's own package: the ARM64 libraries in jogos/GAME/apk, the
P/Invoke module names in libil2cpp.so and the dex files of the original APK. Nothing is
keyed to a game name, so any game that ships the same library gets the same treatment.

  libmmkv.so             Tencent MMKV: the public sources of the same version, with the
                         Windows JNI bridge of patches/, built here -> mmkv.dll
  libxlua.so             xLua on LuaJIT 2.1.0-beta3: the public xLua built for x64, and the
                         entry points only the game's library has translated from that
                         library (tools/native_build.py) -> xlua.dll
  libtrace-anr-canary.so counterpart in recomp/android_libs -> trace-anr-canary.dll
  libFirebaseCppApp-*.so Google's Windows build of the same version (`dados` installs it)
  libAk*SoundEngine.so   Audiokinetic's Windows build, from an authorized offline
                         integration on this computer (tools/wwise_plugin.py)
  android.webkit.WebView WebView2 (Microsoft's SDK package, NuGet)

Any other library the C# code or the Java code loads is listed as having no Windows side:
calls into it fail as they do for a missing library. Protection libraries are listed and
left alone.

Writes jogos/GAME/dependencias.json. --listar only detects. Without it, the sources are
fetched from their official repositories at fixed revisions, built, and installed in
run/GAME. pipeline.json of the game may carry "deps_ignorar": ["mmkv", ...] to skip one.
"""
import hashlib, json, os, re, shutil, subprocess, sys, urllib.request, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
PLUGIN_SCRIPTS = os.path.join(HERE, "plugins")
PLUGIN_BUILD = os.path.join(ROOT, "build", "plugins")

# Microsoft.Web.WebView2 (nuget.org): the SDK headers GameAssembly.dll is compiled with and
# the loader DLL that goes next to the game. The browser itself is the Edge WebView2 Runtime
# of the computer.
WEBVIEW2_VERSION = "1.0.3856.49"
WEBVIEW2_URL = "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/" + WEBVIEW2_VERSION
WEBVIEW2_SHA256 = "bc0f76eb911b569838dc4aa8f8d325269b966bedb592863d26211aef3a099f1a"

MMKV_REPOSITORY = "https://github.com/Tencent/MMKV.git"
MMKV_COMMITS = {"1.3.14": "835d0d51621bdeefa2331842c299832bb549d844"}
XLUA_REPOSITORY = "https://github.com/Tencent/xLua.git"
XLUA_COMMIT = "59bf42685dbe36fe0e1678a6ba8597f859ef7ca3"
XLUA_ENGINE = b"LuaJIT 2.1.0-beta3"

ENGINE_LIBS = {"libil2cpp.so", "libunity.so", "libmain.so"}


# ---- external sources ------------------------------------------------------------

def webview2_sdk():
    """downloads/webview2-VERSION with include/WebView2.h and WebView2Loader.dll (x64)."""
    folder = os.path.join(ROOT, "downloads", "webview2-" + WEBVIEW2_VERSION)
    wanted = {"build/native/include/WebView2.h": os.path.join(folder, "include", "WebView2.h"),
              "build/native/include/WebView2EnvironmentOptions.h": os.path.join(folder, "include", "WebView2EnvironmentOptions.h"),
              "build/native/x64/WebView2Loader.dll": os.path.join(folder, "WebView2Loader.dll"),
              "LICENSE.txt": os.path.join(folder, "LICENSE.txt")}
    if all(os.path.isfile(p) for p in wanted.values()):
        return folder
    package = os.path.join(ROOT, "downloads", "microsoft.web.webview2.%s.nupkg" % WEBVIEW2_VERSION)
    os.makedirs(folder, exist_ok=True)
    if not os.path.isfile(package):
        print("baixando", WEBVIEW2_URL, flush=True)
        with urllib.request.urlopen(WEBVIEW2_URL) as r, open(package + ".part", "wb") as o:
            shutil.copyfileobj(r, o, 1 << 20)
        os.replace(package + ".part", package)
    with open(package, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    if digest != WEBVIEW2_SHA256:
        raise SystemExit("SHA-256 inesperado em %s: %s" % (package, digest))
    with zipfile.ZipFile(package) as z:
        for member, target in wanted.items():
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with z.open(member) as src, open(target, "wb") as dst:
                shutil.copyfileobj(src, dst)
    return folder


def _git(*args, cwd=None, check=True):
    try:
        r = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True, errors="replace")
    except FileNotFoundError:
        raise SystemExit("git não encontrado: ele busca as fontes dos plugins (https://git-scm.com/)")
    if check and r.returncode:
        raise SystemExit("git %s falhou: %s" % (" ".join(args[:2]), r.stderr.strip()[-600:]))
    return r


def checkout(repository, commit, folder):
    """A checkout of one fixed commit (fetched alone, without the history)."""
    if os.path.isdir(os.path.join(folder, ".git")):
        if _git("rev-parse", "HEAD", cwd=folder, check=False).stdout.strip() == commit:
            return folder
    else:
        os.makedirs(folder, exist_ok=True)
        _git("init", "--quiet", cwd=folder)
        _git("config", "core.autocrlf", "false", cwd=folder)
        _git("config", "core.longpaths", "true", cwd=folder)
        _git("remote", "add", "origin", repository, cwd=folder)
    print("buscando %s em %s" % (commit[:12], repository), flush=True)
    _git("fetch", "--quiet", "--depth", "1", "origin", commit, cwd=folder)
    _git("checkout", "--quiet", "--detach", commit, cwd=folder)
    return folder


def apply_patch(folder, patch):
    """Applies a patch once; a tree that already has it is left alone."""
    if _git("apply", "--reverse", "--check", patch, cwd=folder, check=False).returncode == 0:
        return
    _git("apply", patch, cwd=folder)


def build_script(name, *args):
    command = ["cmd", "/c", os.path.join(PLUGIN_SCRIPTS, name), *args]
    print(">", name, flush=True)
    r = subprocess.run(command, capture_output=True, text=True, errors="replace")
    if r.returncode:
        print(r.stdout[-4000:], r.stderr[-2000:])
        raise SystemExit("%s falhou" % name)


def newer(target, *sources):
    """target exists and is not older than any of the sources."""
    return os.path.isfile(target) and all(os.path.getmtime(target) >= os.path.getmtime(s) for s in sources)


# ---- detection -------------------------------------------------------------------

def _read(path):
    with open(path, "rb") as f:
        return f.read()


def dex_bytes(game_dir):
    """The dex files of the original APK (empty when the source package is gone)."""
    try:
        import java_runtime
        apk, names = java_runtime.apk_with_dex(game_dir)
    except (OSError, SystemExit):
        return []
    with zipfile.ZipFile(apk) as z:
        return [z.read(n) for n in names]


def detect(game):
    """[{id, libs, evidencia, caminho, precisa_jvm}] for a game extracted by `novo`."""
    import apk_scanner
    g = os.path.join(ROOT, "jogos", game)
    folder = os.path.join(g, "apk", "lib", "arm64-v8a")
    libs = sorted(f for f in os.listdir(folder) if f.endswith(".so")) if os.path.isdir(folder) else []
    code = _read(os.path.join(folder, "libil2cpp.so")) if "libil2cpp.so" in libs else b""
    dexes = dex_bytes(g)

    def users(so):
        """Who loads the library: the C# code (P/Invoke module name) and/or Java (dex string)."""
        name = so[3:-3].encode() if so.startswith("lib") else so[:-3].encode()
        out = []
        if any(b"\0" + n + b"\0" in code for n in (name, so[:-3].encode(), so.encode())):
            out.append("C#")
        # a dex string: ULEB128 length (one byte for short names), the bytes, NUL
        if len(name) < 128 and any(bytes([len(name)]) + name + b"\0" in d for d in dexes):
            out.append("Java")
        return out

    found = []

    def add(id, caminho, so=None, detalhe="", precisa_jvm=False):
        used = users(so) if so else []
        found.append({"id": id, "libs": [so] if so else [], "usada_por": used, "caminho": caminho,
                      "detalhe": detalhe, "precisa_jvm": precisa_jvm})

    for so in libs:
        path = os.path.join(folder, so)
        if so in ENGINE_LIBS:
            continue
        if so == "libmmkv.so":
            m = re.search(rb"\0v(\d+\.\d+\.\d+)\0", _read(path))
            version = m.group(1).decode() if m else None
            patch = os.path.join(ROOT, "patches", "mmkv-v%s-windows-jni.patch" % version)
            if version in MMKV_COMMITS and os.path.isfile(patch):
                add("mmkv", "compilar", so, "MMKV " + version, precisa_jvm=True)
            else:
                add("mmkv", "ausente", so, "MMKV %s: a ponte JNI para Windows existe para %s"
                    % (version or "de versão não identificada", ", ".join(sorted(MMKV_COMMITS))), precisa_jvm=True)
        elif so == "libxlua.so":
            if XLUA_ENGINE in _read(path):
                add("xlua", "compilar", so, "xLua com " + XLUA_ENGINE.decode())
            else:
                add("xlua", "ausente", so, "xLua com outro motor Lua: só %s tem build e ABI verificados" % XLUA_ENGINE.decode())
        elif so == "libtrace-anr-canary.so" and b"com/mattel/nosdk/anrcanary/tracer/AnrSignalTracer" in _read(path):
            add("trace-anr-canary", "compilar", so, "detector de ANR por sinal, refeito com IsHungAppWindow", precisa_jvm=True)
        elif re.fullmatch(r"libFirebaseCppApp-\d+_\d+_\d+\.so", so):
            add("firebase", "oficial", so, "build Windows do Google da mesma versão")
        elif re.fullmatch(r"libAk(Unity)?SoundEngine\.so", so):
            add("wwise", "oficial", so, "integração offline da Audiokinetic neste computador")
        else:
            category, description = apk_scanner.classify_lib(so)
            if category == "protection":
                add(so[3:-3], "protecao", so, description)
            elif category != "engine" or so == "lib_burst_generated.so":
                add(so[3:-3], "ausente", so, description)
    if any(b"Landroid/webkit/WebView;" in d for d in dexes):
        add("webview", "oficial", detalhe="android.webkit.WebView no código Java -> WebView2 " + WEBVIEW2_VERSION)
    return found


# ---- installation ----------------------------------------------------------------

def install_file(source, run):
    os.makedirs(run, exist_ok=True)
    target = os.path.join(run, os.path.basename(source))
    if not os.path.isfile(target) or _read(target) != _read(source):
        shutil.copy2(source, target)
    return target


def provide_mmkv(dep, game, run):
    from jdk import ensure_jdk
    version = dep["detalhe"].split()[1]
    patch = os.path.join(ROOT, "patches", "mmkv-v%s-windows-jni.patch" % version)
    out = os.path.join(PLUGIN_BUILD, "mmkv-" + version)
    dll = os.path.join(out, "mmkv.dll")
    if not newer(dll, patch, os.path.join(PLUGIN_SCRIPTS, "build-mmkv.cmd")):
        source = checkout(MMKV_REPOSITORY, MMKV_COMMITS[version], os.path.join(ROOT, "ext", "mmkv-" + version))
        apply_patch(source, patch)
        build_script("build-mmkv.cmd", source, ensure_jdk(), out)
    install_file(dll, run)
    return "mmkv.dll (MMKV %s)" % version


def provide_canary(dep, game, run):
    from jdk import ensure_jdk
    source = os.path.join(ROOT, "recomp", "android_libs", "trace_anr_canary.cpp")
    out = os.path.join(PLUGIN_BUILD, "trace-anr-canary")
    dll = os.path.join(out, "trace-anr-canary.dll")
    if not newer(dll, source):
        build_script("build-trace-anr-canary.cmd", ensure_jdk(), out)
    install_file(dll, run)
    return "trace-anr-canary.dll"


def provide_xlua(dep, game, run):
    g = os.path.join(ROOT, "jogos", game)
    config = os.path.join(g, "native", "libxlua", "native.json")
    if not os.path.isfile(config):
        os.makedirs(os.path.dirname(config), exist_ok=True)
        shutil.copyfile(os.path.join(ROOT, "profiles", "plugins", "libxlua", "native.json"), config)
    with open(config, encoding="utf-8") as f:
        cfg = json.load(f)
    host = os.path.join(ROOT, *cfg["host_dll"].split("/"))
    if not os.path.isfile(host):
        source = checkout(XLUA_REPOSITORY, XLUA_COMMIT, os.path.join(ROOT, "ext", "xlua"))
        build_script("build-xlua.cmd", source, os.path.join(PLUGIN_BUILD, "xlua"))
        if not os.path.isfile(host):
            raise SystemExit("a compilação da xLua não gerou " + host)
    if not os.path.isfile(os.path.join(g, "methods.json")):
        raise SystemExit("falta jogos/%s/methods.json: rode antes dur.bat analyze %s" % (game, game))
    import native_build
    library = os.path.join(g, "apk", *cfg["library"].split("/"))
    own = native_build.pinvoke_roots(g, library, host)
    if not own:  # the public xLua already has every entry point this game calls
        shutil.copyfile(host, os.path.join(run, cfg["dll"]))
        return "%s (xLua pública; nenhuma função própria do jogo)" % cfg["dll"]
    built = os.path.join(ROOT, "build", game, "native", "libxlua", cfg["dll"])
    runtime = [os.path.join(ROOT, "recomp", d, f) for d in ("native", "runtime")
               for f in os.listdir(os.path.join(ROOT, "recomp", d)) if f.endswith((".cpp", ".h"))]
    inputs = [library, host, config, os.path.join(HERE, "native_glue.py"), os.path.join(HERE, "native_analyze.py"),
              os.path.join(HERE, "recomp", "arm64_recomp.py"), *runtime]
    installed = all(os.path.isfile(os.path.join(run, f)) for f in (cfg["dll"], cfg["host_name"])) and \
        os.path.isfile(os.path.join(run, "native", "libxlua.so"))
    if not (installed and newer(built, *inputs) and _read(built) == _read(os.path.join(run, cfg["dll"]))):
        r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "native_build.py"), game, "libxlua.so", "--install", run])
        if r.returncode:
            raise SystemExit("a tradução da libxlua.so falhou")
    return "%s (%d funções próprias do jogo traduzidas) + %s" % (cfg["dll"], len(own), cfg["host_name"])


def provide_webview(dep, game, run):
    install_file(os.path.join(webview2_sdk(), "WebView2Loader.dll"), run)
    return "WebView2Loader.dll " + WEBVIEW2_VERSION


def provide_firebase(dep, game, run):
    dll = dep["libs"][0][3:-3] + ".dll"
    for folder, _, files in os.walk(run):
        if dll in files:
            return dll
    raise SystemExit("%s não está em run/%s (dur.bat dados %s)" % (dll, game, game))


def provide_wwise(dep, game, run):
    r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "wwise_plugin.py"), game], capture_output=True,
                       text=True, errors="replace")
    if r.returncode:
        raise SystemExit((r.stdout + r.stderr).strip().splitlines()[-1] if (r.stdout + r.stderr).strip() else "wwise_plugin.py falhou")
    return "AkUnitySoundEngine.dll"


PROVIDERS = {"mmkv": provide_mmkv, "trace-anr-canary": provide_canary, "xlua": provide_xlua,
             "webview": provide_webview, "firebase": provide_firebase, "wwise": provide_wwise}


def needs_jvm(game, found=None):
    """A dependency of the game lives in its Java code, so the game needs `dur.bat jvm`."""
    return any(d["precisa_jvm"] for d in (found if found is not None else detect(game)))


def main(game, only_list=False):
    g = os.path.join(ROOT, "jogos", game)
    if not os.path.isdir(os.path.join(g, "apk")):
        raise SystemExit("rode antes: dur.bat novo %s ARQUIVO" % game)
    run = os.path.join(ROOT, "run", game)
    ignored = set()
    if os.path.isfile(os.path.join(g, "pipeline.json")):
        with open(os.path.join(g, "pipeline.json"), encoding="utf-8") as f:
            ignored = set(json.load(f).get("deps_ignorar", []))
    found = detect(game)
    if not only_list and not os.path.isfile(os.path.join(run, game + ".exe")):
        raise SystemExit("rode antes: dur.bat dados " + game)
    failures = []
    for dep in found:
        if dep["id"] in ignored:
            dep["estado"], dep["resultado"] = "ignorada", "deps_ignorar em pipeline.json"
        elif dep["caminho"] == "protecao":
            dep["estado"], dep["resultado"] = "não tratada", "proteção: não é contornada nem substituída"
        elif dep["caminho"] == "ausente":
            dep["estado"], dep["resultado"] = "sem equivalente", "chamadas a ela falham como biblioteca ausente"
        elif only_list:
            dep["estado"], dep["resultado"] = "detectada", ""
        else:
            try:
                dep["estado"], dep["resultado"] = "instalada", PROVIDERS[dep["id"]](dep, game, run)
            except SystemExit as e:
                dep["estado"], dep["resultado"] = "falhou", str(e)
                if dep["caminho"] == "compilar":
                    failures.append(dep["id"])
    with open(os.path.join(g, "dependencias.json"), "w", encoding="utf-8") as f:
        json.dump(found, f, ensure_ascii=False, indent=1)
    print("dependências de %s:" % game)
    for dep in sorted(found, key=lambda d: (d["caminho"] in ("ausente", "protecao"), d["id"])):
        used = " [usada por %s]" % " e ".join(dep["usada_por"]) if dep["usada_por"] else ""
        print("  %-16s %s: %s%s%s" % (dep["estado"], dep["id"], dep["detalhe"], used,
                                      " -> " + dep["resultado"] if dep["resultado"] else ""))
    if failures:
        raise SystemExit("dependências que não puderam ser preparadas: " + ", ".join(failures))
    return found


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    if sys.argv[1] == "--webview2":  # setup.bat
        print("WebView2 SDK:", webview2_sdk())
    else:
        main(sys.argv[1], "--listar" in sys.argv[2:])
