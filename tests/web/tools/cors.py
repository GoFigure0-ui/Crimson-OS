"""The other site for tests/web/cors.html: agrees to some requests and refuses others.
  python3 -I tests/web/tools/cors.py          (port 8082; the page itself from port 8080)
Each address says what it allows: /open (anyone may read), /mine (only the site that asks), /closed (nothing
said), /key (the header x-key, if asked first), /nokey (asked first: other headers), /put (PUT), /post,
/cookies (with credentials), /away (sends the question elsewhere), /asked (how often /key was asked first)."""
import http.server, json
seen = {}
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def answer(self, status, headers, text=""):
        b = text.encode()
        self.send_response(status)
        for k, v in headers: self.send_header(k, v)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        if self.command != "HEAD": self.wfile.write(b)
    def go(self):
        p, o = self.path.split("?")[0], self.headers.get("Origin", "")
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n).decode() if n else ""
        any_, me = [("Access-Control-Allow-Origin", "*")], [("Access-Control-Allow-Origin", o)]
        if self.command == "OPTIONS":
            seen[p] = seen.get(p, 0) + 1
            if p == "/key": return self.answer(204, me + [("Access-Control-Allow-Headers", "Content-Type, X-Key"), ("Access-Control-Max-Age", "600")])
            if p == "/nokey": return self.answer(204, any_ + [("Access-Control-Allow-Headers", "x-other")])
            if p == "/put": return self.answer(200, any_ + [("Access-Control-Allow-Methods", "GET, PUT")])
            if p == "/post": return self.answer(200, any_ + [("Access-Control-Allow-Headers", "*")])
            if p == "/cookies": return self.answer(200, me + [("Access-Control-Allow-Headers", "x-key"), ("Access-Control-Allow-Credentials", "true")])
            if p == "/away": return self.answer(302, any_ + [("Location", "/key")])
            return self.answer(403, [], "no")
        if p == "/asked": return self.answer(200, any_, str(seen.get("/key", 0)))
        said = json.dumps({"how": self.command, "origin": o, "key": self.headers.get("x-key"), "cookie": self.headers.get("Cookie"), "accept": self.headers.get("Accept"), "body": body})
        if p == "/cookies": return self.answer(200, me + [("Access-Control-Allow-Credentials", "true"), ("Content-Type", "application/json")], said)
        if p == "/closed": return self.answer(200, [("Content-Type", "text/plain")], "a secret")
        if p in ("/key", "/nokey", "/away") and not self.headers.get("x-key"): return self.answer(403, [], "no key")
        self.answer(200, (me if p == "/mine" else any_) + [("Content-Type", "application/json")], said)
    do_GET = do_POST = do_PUT = do_DELETE = do_OPTIONS = do_HEAD = go
    def log_message(self, *a): pass
if __name__ == "__main__": http.server.ThreadingHTTPServer(("127.0.0.1", 8082), H).serve_forever()
