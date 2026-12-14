#!/usr/bin/env python3
"""Static server for the pidx format explorer.

Serves tools/explorer under a path prefix so a Cloudflare Tunnel ingress can map
https://<host>/pidx to this process without stripping anything (the page uses
relative URLs, so the prefix must stay on every request).

Usage: serve.py [--port N] [--prefix /pidx] [--root DIR]
"""
import argparse
import http.server
import os
import socketserver


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".js": "application/javascript; charset=utf-8",
        ".mjs": "application/javascript; charset=utf-8",
        ".css": "text/css; charset=utf-8",
        ".html": "text/html; charset=utf-8",
        ".pidx": "application/octet-stream",
    }
    prefix = "/pidx"
    root = os.path.dirname(os.path.abspath(__file__))

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=Handler.root, **kwargs)

    def _strip(self):
        if self.path == Handler.prefix:
            self.send_response(301)
            self.send_header("Location", Handler.prefix + "/")
            self.end_headers()
            return False
        if self.path.startswith(Handler.prefix + "/"):
            self.path = self.path[len(Handler.prefix):]
        return True

    def do_GET(self):
        if self._strip():
            super().do_GET()

    def do_HEAD(self):
        if self._strip():
            super().do_HEAD()

    def end_headers(self):
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()

    def log_message(self, fmt, *args):
        pass


class ThreadingHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8785)
    ap.add_argument("--prefix", default="/pidx")
    ap.add_argument("--root", default=os.path.dirname(os.path.abspath(__file__)))
    args = ap.parse_args()
    Handler.prefix = args.prefix.rstrip("/")
    Handler.root = os.path.abspath(args.root)
    os.chdir(Handler.root)
    with ThreadingHTTPServer(("127.0.0.1", args.port), Handler) as srv:
        print(f"pidx explorer on http://127.0.0.1:{args.port}{Handler.prefix}/ "
              f"root={Handler.root}", flush=True)
        srv.serve_forever()


if __name__ == "__main__":
    main()
