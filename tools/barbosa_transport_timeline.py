"""Record allowlisted transport results or replay a saved Barbosa log."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import time


UNITY_PREFIX = r"UnityWebRequest (\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d+Z) id=(\d+) "
UNITY = re.compile(UNITY_PREFIX + r"(http|error_enum|begin)=(\d+)$")
SUMMARY = re.compile(
    UNITY_PREFIX + r"summary elapsed_ms=(\d+) done=(-1|0|1) http=(-?\d+)"
    r" error_enum=(-?\d+) http_error=(-1|0|1) network_error=(-1|0|1) retry_after=(-1|0|1)$"
)
TCP_TIMEOUT = re.compile(r"(?:UnityRecomp native: )?posix: connect .* -> -1 \(errno 110\)$")
LOGIN_DELIVERY = re.compile(r"UnityRecomp: UnitySendMessage: delivered GarenaMSDK\.OnLogin \(\d+ bytes\)")


def transport_event(line):
    summary = SUMMARY.search(line)
    if summary:
        at, request, elapsed, done, http, error, http_error, network_error, retry = summary.groups()
        return {"utc": at, "source": "UnityWebRequest", "request": int(request), "event": "summary",
                "elapsed_ms": int(elapsed), "done": int(done), "http": int(http), "error_enum": int(error),
                "http_error": int(http_error), "network_error": int(network_error), "retry_after": int(retry)}
    match = UNITY.search(line)
    if match:
        at, request, kind, value = match.groups()
        return {"utc": at, "source": "UnityWebRequest", "request": int(request), kind: int(value)}
    if TCP_TIMEOUT.search(line):
        return {"source": "native_connect", "errno": 110}
    return None


def replay(source, sink):
    with source.open(encoding="utf-8", errors="replace") as stream, sink.open("x", encoding="utf-8") as output:
        for line_number, line in enumerate(stream, 1):
            line = line.strip()
            entry = transport_event(line)
            if line == "login success":
                entry = {"source": "sdk_login", "event": "success_marker"}
            elif LOGIN_DELIVERY.fullmatch(line):
                entry = {"source": "sdk_login", "event": "callback_delivered"}
            if entry:
                entry["line"] = line_number
                print(json.dumps(entry), file=output)


def collect(source, sink, seconds):
    stream = None
    deadline = time.monotonic() + seconds
    try:
        with sink.open("x", encoding="utf-8") as output:
            while time.monotonic() < deadline:
                if stream is None:
                    try:
                        stream = source.open(encoding="utf-8", errors="replace")
                    except FileNotFoundError:
                        time.sleep(0.2)
                        continue
                pos = stream.tell()
                line = stream.readline()
                if not line.endswith("\n"):
                    stream.seek(pos)
                    time.sleep(0.2)
                    continue
                entry = transport_event(line.strip())
                if entry is None:
                    continue
                if entry["source"] == "native_connect":
                    entry["seen_utc"] = datetime.now(timezone.utc).isoformat(timespec="milliseconds")
                print(json.dumps(entry), file=output, flush=True)
    finally:
        if stream is not None:
            stream.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player_log", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--seconds", type=int, default=90)
    parser.add_argument("--replay", action="store_true", help="read a saved log once and include source line numbers")
    args = parser.parse_args()
    if args.replay:
        replay(args.player_log, args.output)
    else:
        collect(args.player_log, args.output, args.seconds)


if __name__ == "__main__":
    main()
