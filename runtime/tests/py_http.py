# Tiny threaded HTTP server for the shimx milestone: python3 /tmp/py_http.py [port]
import http.server, json, os, platform, sys, threading, time

class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = json.dumps({
            "msg": "hello from CPython on QNX via shimx",
            "python": sys.version.split()[0], "uname": " ".join(os.uname()),
            "thread": threading.current_thread().name, "pid": os.getpid(), "path": self.path,
        }).encode() + b"\n"
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, fmt, *a):
        sys.stderr.write("%s %s\n" % (self.address_string(), fmt % a))

port = int(sys.argv[1]) if len(sys.argv) > 1 else 8080
srv = http.server.ThreadingHTTPServer(("0.0.0.0", port), H)
print("serving on", port, flush=True)
srv.serve_forever()
