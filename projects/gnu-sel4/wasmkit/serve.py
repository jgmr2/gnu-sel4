#!/usr/bin/env python3
# serve.py <site-dir> [port]: serves the browser demo with the headers SharedArrayBuffer needs.
# A file with a .gz beside it (make-site.sh compresses the packed images) goes out compressed,
# and the browser undoes it (Content-Encoding: gzip).
# SERVE_HOST: the address to listen on (127.0.0.1). SERVE_CERT and SERVE_KEY: HTTPS, which other
# devices need (SharedArrayBuffer only in a secure context: https, or localhost).
# SPDX-License-Identifier: BSD-2-Clause
import http.server, sys, functools, os, re, time
# The usage log: the page posts its events to /_log?sid=<session> (telemetry.js) and each session
# is a file of JSON lines in WK_LOGS (wasmkit/logs): what was tested, how it ran, what failed.
# It stays on this machine; nothing the user typed is in it, only counts and timings.
LOGS = os.environ.get("WK_LOGS", os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs"))
class H(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "credentialless")
        self.send_header("Cache-Control", "no-store")         # a rebuilt page is the page, workers too
        super().end_headers()
    def do_POST(self):
        m = re.fullmatch(r"/_log\?sid=([0-9a-z-]{6,40})", self.path)
        n = int(self.headers.get("Content-Length") or 0)
        if not m or n > 262144:
            self.send_error(400)
            return
        body = self.rfile.read(n)
        os.makedirs(LOGS, exist_ok=True)
        with open(os.path.join(LOGS, m.group(1) + ".jsonl"), "ab") as f:
            for line in body.decode("utf-8", "replace").splitlines():
                if line.strip():
                    f.write(line.encode() + b"\n")
        self.send_response(204)
        self.end_headers()
    def log_message(self, *a):
        if "_log" not in (a[1] if len(a) > 1 else ""):
            super().log_message(*a)
    def send_head(self):
        path = self.translate_path(self.path)
        if not os.path.isfile(path + ".gz"):
            return super().send_head()
        f = open(path + ".gz", "rb")
        self.send_response(200)
        self.send_header("Content-Type", self.guess_type(path))
        self.send_header("Content-Encoding", "gzip")
        self.send_header("Content-Length", str(os.fstat(f.fileno()).st_size))
        self.end_headers()
        return f
port = int(sys.argv[2]) if len(sys.argv) > 2 else 8099
srv = http.server.ThreadingHTTPServer((os.environ.get("SERVE_HOST", "127.0.0.1"), port), functools.partial(H, directory=sys.argv[1]))
if os.environ.get("SERVE_CERT"):
    import ssl
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(os.environ["SERVE_CERT"], os.environ["SERVE_KEY"])
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
srv.serve_forever()
