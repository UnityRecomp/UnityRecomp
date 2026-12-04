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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("game")
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--args", default="-screen-fullscreen 0 -screen-width 1280 -screen-height 720")
    a = ap.parse_args()
    run = os.path.join(ROOT, "run", a.game)
    exe = os.path.join(run, a.game + ".exe")
    logs = {"recomp": os.path.join(run, "unityrecomp.log"), "stderr": os.path.join(run, "unityrecomp_stderr.log"),
            "player": os.path.join(run, "Player.log")}
    for p in logs.values():
        if os.path.exists(p):
            os.remove(p)
    t0 = time.time()
    p = subprocess.Popen([exe, "-logFile", logs["player"]] + a.args.split(), cwd=run)
    alive = True
    while time.time() - t0 < a.seconds:
        if p.poll() is not None:
            alive = False
            break
        time.sleep(0.5)
    shot = None
    if alive:
        shot = os.path.join(run, "shot.png")
        subprocess.run(["powershell", "-ExecutionPolicy", "Bypass", "-File", os.path.join(HERE, "capture.ps1"),
                        "-ProcessId", str(p.pid), "-Out", shot], capture_output=True)
        p.kill()
        p.wait()
    elapsed = time.time() - t0
    time.sleep(1)
    text = {k: read(v) for k, v in logs.items()}
    fatal = [l for l in text["recomp"].splitlines() + text["stderr"].splitlines()
             if re.search(r"FATAL|unhandled import|abort|Unbound|not translated|crash", l, re.I)]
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
               "exceptions": exc.most_common(15), "archive": arch, "screenshot": shot if alive else None}
    json.dump(summary, open(os.path.join(arch, "summary.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps({k: v for k, v in summary.items() if k != "exceptions"}, indent=1, ensure_ascii=False))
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
