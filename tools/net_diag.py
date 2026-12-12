"""Legitimate connectivity diagnostics for a game's endpoints (dur.bat experimental, priority 10).

    python -I tools/net_diag.py GAME_DIR OUT.json [--no-network]

Hosts are collected from the APK's own readable files (config json/xml/txt under assets, the
manifest, native library strings). Each host is then checked with what any client does
before talking to a server: DNS resolution, TCP connect to 443 and a TLS handshake with
certificate verification (system trust store, SNI = host). No request is sent after the
handshake: no game protocol, no credentials, no device identity, nothing is impersonated
or replayed. Hosts inside the encrypted IL2CPP metadata cannot be read and are not guessed.
"""
import json
import os
import re
import socket
import ssl
import sys
import time

HOST_RX = re.compile(rb"https?://([a-zA-Z0-9][a-zA-Z0-9.-]{2,200}\.[a-zA-Z]{2,24})(?::(\d+))?")
SKIP = re.compile(r"(^|\.)(schemas\.android\.com|www\.w3\.org|xmlpull\.org|ns\.adobe\.com|example\.com|apache\.org|"
                  r"localhost|purl\.org|xml\.org|unity3d\.com)$")


def collect(game_dir):
    apk = os.path.join(game_dir, "apk")
    hosts = {}
    for root, _, files in os.walk(apk):
        rel = os.path.relpath(root, apk)
        if rel.startswith(os.path.join("assets", "bin")):
            continue
        for f in files:
            p = os.path.join(root, f)
            if os.path.getsize(p) > 64 << 20:
                continue
            if not (f.endswith((".so", ".json", ".xml", ".txt", ".cfg", ".ini", ".properties", ".html", ".dex"))
                    or "." not in f):
                continue
            d = open(p, "rb").read()
            for m in HOST_RX.finditer(d):
                h = m.group(1).decode("ascii", "replace").lower().rstrip(".")
                if SKIP.search(h) or "%" in h:
                    continue
                hosts.setdefault(h, set()).add(os.path.relpath(p, apk).replace(os.sep, "/"))
    return {h: sorted(v)[:5] for h, v in sorted(hosts.items())}


def check(host, port=443, timeout=6):
    r = {"host": host}
    t = time.time()
    try:
        infos = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
        r["dns"] = sorted({i[4][0] for i in infos})[:4]
    except OSError as e:
        r["dns_erro"] = str(e)
        return r
    try:
        s = socket.create_connection((host, port), timeout=timeout)
        r["tcp_ms"] = round((time.time() - t) * 1000)
    except OSError as e:
        r["tcp_erro"] = str(e)
        return r
    try:
        ctx = ssl.create_default_context()
        with ctx.wrap_socket(s, server_hostname=host) as ts:
            r["tls"] = ts.version()
            cert = ts.getpeercert()
            r["cert_emissor"] = dict(x[0] for x in cert.get("issuer", [])).get("organizationName")
            r["cert_validade"] = cert.get("notAfter")
    except (OSError, ssl.SSLError) as e:
        r["tls_erro"] = str(e)[:160]
    finally:
        s.close()
    return r


def main():
    game_dir, out = sys.argv[1], sys.argv[2]
    hosts = collect(game_dir)
    res = {"hosts_encontrados": len(hosts), "origem": hosts, "testes": []}
    if "--no-network" not in sys.argv:
        for h in hosts:
            res["testes"].append(check(h))
    ok = sum(1 for t in res["testes"] if "tls" in t)
    res["resumo"] = {"dns_ok": sum(1 for t in res["testes"] if "dns" in t), "tcp_ok": sum(1 for t in res["testes"] if "tcp_ms" in t),
                     "tls_ok": ok, "total": len(res["testes"])}
    json.dump(res, open(out, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps(res["resumo"]))
    for t in res["testes"]:
        print("  %-45s %s" % (t["host"], "TLS " + t["tls"] if "tls" in t else
                              next((k + ": " + str(t[k])[:70] for k in ("tls_erro", "tcp_erro", "dns_erro") if k in t), "?")))


if __name__ == "__main__":
    main()
