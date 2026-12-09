"""Runs a recompiled game for a while and reports how far it got.

Starts run/GAME/GAME.exe (the official Unity player with the recompiled
GameAssembly.dll), waits up to --seconds, closes it if still alive (after a
screenshot), archives the logs in run/GAME/test_runs/<timestamp>/ and prints
a summary: exit code, the first fatal line of the recomp runtime, the native
crash report if any, distinct managed exceptions of Player.log and the last
lines of each log. The summary is also written as summary.json.

usage: python -I run_test.py GAME [--seconds 60]
"""
import argparse
import collections
import datetime
import json
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def read(p):
    try:
        return open(p, encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


def press_launcher_play(pid):
    """Clicks the default button of the player's launcher dialog (class #32770 with a
    'Play!' button), as a user would. Returns the button text clicked, or None."""
    import ctypes
    from ctypes import wintypes
    u = ctypes.windll.user32
    found = []
    EnumProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def cls(h):
        b = ctypes.create_unicode_buffer(128)
        u.GetClassNameW(h, b, 128)
        return b.value

    def text(h):
        b = ctypes.create_unicode_buffer(128)
        u.GetWindowTextW(h, b, 128)
        return b.value

    def top(h, _):
        q = wintypes.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(q))
        if q.value == pid and u.IsWindowVisible(h) and cls(h) == "#32770":
            def child(c, _):
                if cls(c) == "Button" and text(c).replace("&", "").strip().lower() in ("play!", "play"):
                    found.append((c, text(c)))
                return True
            u.EnumChildWindows(h, EnumProc(child), 0)
        return True

    u.EnumWindows(EnumProc(top), 0)
    for c, t in found:
        u.SendMessageW(c, 0x00F5, 0, 0)  # BM_CLICK
        return t
    return None


def _unity_window(pid):
    import ctypes
    from ctypes import wintypes
    u = ctypes.windll.user32
    out = []
    EnumProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def top(h, _):
        q = wintypes.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(q))
        b = ctypes.create_unicode_buffer(64)
        u.GetClassNameW(h, b, 64)
        if q.value == pid and u.IsWindowVisible(h) and b.value == "UnityWndClass":
            out.append(h)
        return True
    u.EnumWindows(EnumProc(top), 0)
    return out[0] if out else None


def send_click(pid, fx, fy):
    """A real left click at a fraction of the game window's client area (the window is
    brought to the front and the OS cursor moves there, as with a user)."""
    import ctypes
    from ctypes import wintypes
    u = ctypes.windll.user32
    h = _unity_window(pid)
    if not h:
        return "sem janela"
    r = wintypes.RECT()
    u.GetClientRect(h, ctypes.byref(r))
    pt = wintypes.POINT(int(r.right * fx), int(r.bottom * fy))
    u.ClientToScreen(h, ctypes.byref(pt))
    u.SetForegroundWindow(h)
    time.sleep(0.2)
    u.SetCursorPos(pt.x, pt.y)
    time.sleep(0.1)
    u.mouse_event(0x0002, 0, 0, 0, 0)  # LEFTDOWN
    time.sleep(0.08)
    u.mouse_event(0x0004, 0, 0, 0, 0)  # LEFTUP
    return "ok (%d,%d)" % (pt.x, pt.y)


def send_key(pid, vk):
    import ctypes
    u = ctypes.windll.user32
    h = _unity_window(pid)
    if not h:
        return "sem janela"
    u.SetForegroundWindow(h)
    time.sleep(0.2)
    u.keybd_event(vk, 0, 0, 0)
    time.sleep(0.08)
    u.keybd_event(vk, 0, 2, 0)
    return "ok"


def png_stats(path):
    """(width, height, distinct colours in a sample, luminance stddev) of an 8-bit PNG,
    decoded here (zlib + the five PNG filters) - no imaging library needed."""
    import struct, zlib
    d = open(path, "rb").read()
    if d[:8] != bytes([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]):
        return None
    p, idat, w = 8, b"", 0
    while p < len(d):
        n, typ = struct.unpack(">I4s", d[p:p + 8])
        body = d[p + 8:p + 8 + n]
        if typ == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat += body
        p += 12 + n
    if depth != 8 or ctype not in (2, 6):
        return None
    bpp = 3 if ctype == 2 else 4
    raw = zlib.decompress(idat)
    stride = w * bpp
    prev = bytearray(stride)
    colours, lum, step = set(), [], max(1, h // 60)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        if y % step == 0:
            for x in range(0, w, max(1, w // 80)):
                r, g, bl = line[x * bpp:x * bpp + 3]
                colours.add((r >> 3, g >> 3, bl >> 3))
                lum.append(0.299 * r + 0.587 * g + 0.114 * bl)
        prev = line
    m = sum(lum) / len(lum)
    sd = (sum((v - m) ** 2 for v in lum) / len(lum)) ** 0.5
    return w, h, len(colours), round(sd, 1)


def evidence(game, summary, text, run):
    """reports/tests/games/<game>.json: one entry per runtime step of the compat matrix, only
    what this run proves. Audio, input, menu and gameplay need interaction or capture this
    runner does not do: they stay NOT TESTED unless a later test records them."""
    sys.path.insert(0, HERE)
    import unity_cli
    pl = text["player"]
    ev = {}
    ref = "run %s" % summary["archive"]
    ga = os.path.exists(os.path.join(run, "GameAssembly.dll"))
    started = bool(pl.strip()) or summary["alive_at_end"] or bool(text["recomp"].strip())
    ev["executable"] = {"status": "PASS" if started else "FAIL",
                        "evidence": "%s.exe iniciou%s (%s)" % (game, " com GameAssembly.dll recompilada" if ga else "", ref)}
    init = re.search(r"Initialize engine version: (\S+)", pl)
    fatal = summary["first_fatal"] or ([summary["native_crash"]] if summary["native_crash"] else [])
    ev["runtime_init"] = {"status": "PASS" if init and not re.search(r"Failed to (load|initialize) (il2cpp|mono)", pl, re.I)
                          else "FAIL", "evidence": ("engine %s inicializada" % init.group(1).strip()) if init else
                          "Player.log sem 'Initialize engine version'" + ("; " + fatal[0][:200] if fatal else "")}
    scene = re.search(r"^UnloadTime: .+$", pl, re.M)
    ev["first_scene"] = {"status": "PASS" if scene else ("FAIL" if not summary["alive_at_end"] else "NOT TESTED"),
                         "evidence": ("primeira cena carregada (Player.log: %s)" % scene.group(0)) if scene else
                         "Player.log não registra carga de cena"}
    st = png_stats(summary["screenshot"]) if summary.get("screenshot") and os.path.exists(summary["screenshot"]) else None
    if st:
        w, h, ncol, sd = st
        ok = ncol >= 8 and sd >= 4
        ev["render"] = {"status": "PASS" if ok else "FAIL",
                        "evidence": "captura %dx%d: %d cores distintas, desvio de luminância %.1f%s (%s)" % (
                            w, h, ncol, sd, "" if ok else " -> tela uniforme/preta", summary["screenshot"])}
    else:
        ev["render"] = {"status": "FAIL" if not summary["alive_at_end"] else "NOT TESTED",
                        "evidence": "sem captura (processo terminou antes)" if not summary["alive_at_end"] else
                        "nenhuma janela UnityWndClass capturável (%s)" % (summary.get("capture") or "?")}
    for k in ("audio", "input", "menu", "gameplay"):
        ev[k] = {"status": "NOT TESTED", "evidence": "exige interação/captura de áudio que este teste não faz"}
    ev["stability"] = {"status": "PASS" if summary["alive_at_end"] and not fatal else "FAIL",
                       "evidence": "vivo após %.0f s sem erro fatal" % summary["seconds"] if summary["alive_at_end"] and not fatal
                       else "; ".join(f[:200] for f in fatal[:2]) or "terminou com código %s" % summary["exit_code"]}
    out = os.path.join(ROOT, "reports", "tests", "games")
    os.makedirs(out, exist_ok=True)
    p = os.path.join(out, unity_cli._norm(game) + ".json")
    old = json.load(open(p, encoding="utf-8")) if os.path.exists(p) else {}
    for k, v in old.items():  # keep stronger evidence recorded by interactive tests
        if k in ("audio", "input", "menu", "gameplay") and v.get("status") in ("PASS", "FAIL") and ev[k]["status"] == "NOT TESTED":
            ev[k] = v
    ev["date"] = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
    json.dump(ev, open(p, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print("evidências ->", p)
    for k, v in ev.items():
        if isinstance(v, dict):
            print("  %-12s %-10s %s" % (k, v["status"], v["evidence"][:150]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("game")
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--args", default="-screen-fullscreen 0 -screen-width 1280 -screen-height 720")
    ap.add_argument("--acoes", default="", help="script de entrada: espera:S, clique:FX:FY (fração da janela), "
                    "tecla:VK (código virtual), foto:NOME; separados por vírgula, executados após o início")
    ap.add_argument("--prints", type=float, default=0, help="tira um print a cada N segundos (print_TTTs.png, arquivados)")
    ap.add_argument("--auto-ok", action="store_true", help="a cada print, procura o botão amarelo OKAY! da janela de "
                    "termos do Free Fire (centro, 67,6%% da altura, com o diálogo escuro) e clica nele, como o usuário pediu")
    ap.add_argument("--foreground", action="store_true", help="traz a janela do jogo para frente antes de cada print")
    a = ap.parse_args()
    run = os.path.join(ROOT, "run", a.game)
    exe = os.path.join(run, a.game + ".exe")
    logs = {"recomp": os.path.join(run, "unityrecomp_recomp.log"), "stderr": os.path.join(run, "unityrecomp_stderr.log"),
            "player": os.path.join(run, "Player.log")}
    for p in logs.values():
        if os.path.exists(p):
            os.remove(p)
    t0 = time.time()
    p = subprocess.Popen([exe, "-logFile", logs["player"]] + a.args.split(), cwd=run)
    alive = True
    launcher = []
    steps = [s for s in a.acoes.split(",") if s]
    step_at, actions_log, shots_extra = None, [], []
    interval = a.prints or (3.0 if a.auto_ok else 0)
    next_print, prints, auto_clicks = (time.time() + interval) if interval else None, [], []
    while time.time() - t0 < a.seconds:
        if p.poll() is not None:
            alive = False
            break
        if next_print and time.time() >= next_print:
            next_print = time.time() + interval
            import ctypes
            hw = _unity_window(p.pid)
            if hw and ctypes.windll.user32.IsIconic(hw):  # minimized when it loses focus: restore to capture it
                ctypes.windll.user32.ShowWindow(hw, 9)  # SW_RESTORE
                time.sleep(1.0)
            if hw and a.foreground and ctypes.windll.user32.GetForegroundWindow() != hw:
                # the capture copies the screen rectangle: another window on top would be captured instead
                ctypes.windll.user32.keybd_event(0x12, 0, 0, 0)  # Alt: lets SetForegroundWindow work from a background process
                ctypes.windll.user32.SetForegroundWindow(hw)
                ctypes.windll.user32.keybd_event(0x12, 0, 2, 0)
                time.sleep(0.5)
            f = os.path.join(run, "print_%03ds.png" % int(time.time() - t0))
            probes = "0.47,0.676;0.50,0.676;0.53,0.676;0.50,0.55;0.40,0.33"
            r = subprocess.run(["powershell", "-ExecutionPolicy", "Bypass", "-File", os.path.join(HERE, "capture.ps1"),
                                "-ProcessId", str(p.pid), "-Out", f, "-WindowClass", "UnityWndClass", "-Probe", probes, "-Screen"],
                               capture_output=True, text=True)
            if os.path.exists(f):
                prints.append(f)
            px = [tuple(int(v) for v in l.split()[3:6]) for l in (r.stdout or "").splitlines() if l.startswith("probe ")]
            if a.auto_ok and len(px) == 5:
                yellow = sum(c[0] > 190 and c[1] > 120 and c[2] < 90 for c in px[:3]) >= 2  # two of three: the text "OKAY!" is darker
                dialog = max(px[3]) < 50 and min(px[4]) > 190  # dark body, white title bar
                if yellow and dialog:
                    res = send_click(p.pid, 0.5, 0.676)
                    auto_clicks.append((int(time.time() - t0), res))
                    print("auto-ok: OKAY! clicado aos %ds (%s)" % (int(time.time() - t0), res))
        clicked = press_launcher_play(p.pid)  # the official player's resolution dialog (Unity <= 2018)
        if clicked:
            launcher.append(clicked)
        if steps and (step_at is None or time.time() >= step_at):
            s = steps.pop(0).split(":")
            step_at = time.time()
            if s[0] == "espera":
                step_at += float(s[1])
            elif s[0] == "clique":
                actions_log.append(("clique", s[1], s[2], send_click(p.pid, float(s[1]), float(s[2]))))
            elif s[0] == "tecla":
                actions_log.append(("tecla", s[1], send_key(p.pid, int(s[1], 0))))
            elif s[0] == "foto":
                f = os.path.join(run, "shot_%s.png" % s[1])
                subprocess.run(["powershell", "-ExecutionPolicy", "Bypass", "-File", os.path.join(HERE, "capture.ps1"),
                                "-ProcessId", str(p.pid), "-Out", f, "-WindowClass", "UnityWndClass"], capture_output=True)
                if os.path.exists(f):
                    shots_extra.append(f)
        time.sleep(0.5)
    shot, shot_info = None, None
    if alive:
        shot = os.path.join(run, "shot.png")
        if os.path.exists(shot):
            os.remove(shot)
        # only the engine's own window counts as the game's rendering (not a dialog)
        r = subprocess.run(["powershell", "-ExecutionPolicy", "Bypass", "-File", os.path.join(HERE, "capture.ps1"),
                            "-ProcessId", str(p.pid), "-Out", shot, "-WindowClass", "UnityWndClass"],
                           capture_output=True, text=True)
        shot_info = (r.stdout or r.stderr or "").strip()
        if not os.path.exists(shot):
            shot = None
        p.kill()
        p.wait()
    elapsed = time.time() - t0
    time.sleep(1)
    text = {k: read(v) for k, v in logs.items()}
    fatal = [l for l in text["recomp"].splitlines() + text["stderr"].splitlines()
             if re.search(r"FATAL|unhandled import|abort|Unbound|not translated|crash", l, re.I)
             # informational load-time report of the PLT imports left unmapped
             # ("unmapped (abort if called): ..."): not an error by itself
             and not re.search(r"unmapped \(abort if called\)", l)]
    exc = collections.Counter()
    for m in re.finditer(r"^([A-Za-z_.]*(?:Exception|Error)[^\n]{0,160})", text["player"], re.M):
        exc[m.group(1).strip()[:160]] += 1
    crash = re.search(r"(Crash!!!|Received signal|Access violation|EXCEPTION_[A-Z_]+)[^\n]*", text["player"])
    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    arch = os.path.join(run, "test_runs", stamp)
    os.makedirs(arch, exist_ok=True)
    for k, v in logs.items():
        if os.path.exists(v):
            shutil.copy2(v, arch)
    if shot and os.path.exists(shot):
        shutil.copy2(shot, arch)
    summary = {"game": a.game, "seconds": round(elapsed, 1), "alive_at_end": alive,
               "exit_code": None if alive else p.returncode, "first_fatal": fatal[:3],
               "native_crash": crash.group(0) if crash else None,
               "exceptions": exc.most_common(15), "archive": arch, "screenshot": shot if alive else None,
               "capture": shot_info, "launcher_dialog": launcher, "actions": actions_log, "extra_shots": shots_extra,
               "auto_ok_clicks": auto_clicks, "prints": [os.path.basename(f) for f in prints]}
    for f in shots_extra:
        shutil.copy2(f, arch)
    for f in prints:
        shutil.move(f, os.path.join(arch, os.path.basename(f)))
    json.dump(summary, open(os.path.join(arch, "summary.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps({k: v for k, v in summary.items() if k != "exceptions"}, indent=1, ensure_ascii=False))
    evidence(a.game, summary, text, run)
    print("managed exceptions (Player.log):")
    for e, n in exc.most_common(15):
        print("  %4d  %s" % (n, e))
    for k in ("recomp", "stderr"):
        print("---- %s (last lines)" % k)
        for l in text[k].splitlines()[-12:]:
            print("  " + l[:300])
    print("---- player (last lines)")
    keep = [l for l in text["player"].splitlines() if l.strip() and not re.search(r"Unable to find (method|type)|^\(Filename", l)]
    for l in keep[-25:]:
        print("  " + l[:300])
    return 0


if __name__ == "__main__":
    sys.exit(main())
