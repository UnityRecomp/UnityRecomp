"""Run the native WebView2 probe with private HTTP and untrusted HTTPS servers."""

import argparse
import contextlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
from threading import Thread


class UnavailableHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(503)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def log_message(self, *_):
        pass


@contextlib.contextmanager
def server(tls=None):
    with ThreadingHTTPServer(("127.0.0.1", 0), UnavailableHandler) as fixture:
        if tls is not None:
            fixture.socket = tls.wrap_socket(fixture.socket, server_side=True)
        worker = Thread(target=fixture.serve_forever, daemon=True)
        worker.start()
        try:
            yield fixture.server_port
        finally:
            fixture.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("jvm", type=Path)
    parser.add_argument("classes", type=Path)
    parser.add_argument("--openssl", default="openssl")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="barbosa-webview-test-", ignore_cleanup_errors=True) as temp:
        root = Path(temp)
        cert, key = root / "cert.pem", root / "key.pem"
        subprocess.run([
            args.openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=local-webview-probe", "-addext", "subjectAltName=IP:127.0.0.1",
            "-keyout", str(key), "-out", str(cert),
        ], check=True, capture_output=True)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(cert, key)
        env = {key: value for key, value in os.environ.items() if not key.upper().startswith("WEBVIEW2_")}
        with server() as http, server(tls) as https:
            subprocess.run([
                str(args.probe.resolve()), str(args.jvm.resolve()), str(args.classes.resolve()), temp,
                f"http://127.0.0.1:{http}/probe-secret?marker=probe-secret",
                f"https://127.0.0.1:{https}/probe-secret",
            ], check=True, env=env, timeout=50)


if __name__ == "__main__":
    main()
