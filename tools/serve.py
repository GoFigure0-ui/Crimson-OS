#!/usr/bin/env python3
"""serve.py — shares one folder of downloadable programs over http, for the
Browser to download from while testing (Edition 8 V7).

Usage: python3 -I tools/serve.py <folder> [address:port]
  127.0.0.1:8080     (the default) only this Mac: QEMU reaches it as 10.0.2.2:8080
  192.168.64.1:8080  UTM's shared network: the VM reaches it at that address

It shares that folder and nothing else, read-only; Ctrl+C stops it."""
import functools, http.server, os, sys

folder = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "dist/programs")
host, _, port = (sys.argv[2] if len(sys.argv) > 2 else "127.0.0.1:8080").partition(":")

class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map,
                      ".crimson": "application/x-crimson-program"}
    def do_POST(self): self.send_error(405)
    def do_PUT(self): self.send_error(405)

server = http.server.ThreadingHTTPServer((host, int(port or 8080)), functools.partial(Handler, directory=folder))
print("Sharing %s at http://%s:%s/ (Ctrl+C stops)" % (folder, host, port or 8080))
try:
    server.serve_forever()
except KeyboardInterrupt:
    pass
