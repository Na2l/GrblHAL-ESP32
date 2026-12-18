#!/usr/bin/env python3
"""Static server for the new UI + a /m/ proxy to the machine's HTTP API.

The machine (ESP32 grblHAL) sends no CORS headers, so a page served from this
server talks to it same-origin through /m/* instead of cross-origin.

    python3 serve.py [port]        (default 8081)
"""
import http.server
import http.server
import json
import sys
import urllib.error
import urllib.request
from functools import partial

ROOT = '/workspace/newui'
MACHINE = 'http://192.168.1.66'
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8081


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass  # keep quiet; the UI event log is the record

    # ---------------- /m/* -> machine ----------------
    def _proxy(self, method):
        path = self.path[2:]  # strip the '/m' prefix
        length = int(self.headers.get('Content-Length') or 0)
        body = self.rfile.read(length) if length else None
        req = urllib.request.Request(MACHINE + path, data=body, method=method)
        ct = self.headers.get('Content-Type')
        if ct:
            req.add_header('Content-Type', ct)
        try:
            with urllib.request.urlopen(req, timeout=30) as r:
                data, code = r.read(), r.status
                ctype = r.headers.get('Content-Type', 'application/octet-stream')
            self.send_response(code)
            self.send_header('Content-Type', ctype)
            self.send_header('Content-Length', str(len(data)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            self.wfile.write(data)
        except urllib.error.HTTPError as e:
            data = e.read()
            self.send_response(e.code)
            self.send_header('Content-Type', e.headers.get('Content-Type', 'application/json'))
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except Exception as e:  # machine unreachable
            data = json.dumps({'ok': False, 'msg': 'proxy: %s' % e}).encode()
            self.send_response(502)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    def do_GET(self):
        if self.path == '/':
            self.path = '/test.html'
        if self.path.startswith('/m/'):
            return self._proxy('GET')
        return super().do_GET()

    def do_POST(self):
        if self.path.startswith('/m/'):
            return self._proxy('POST')
        self.send_error(405)

    def do_DELETE(self):
        if self.path.startswith('/m/'):
            return self._proxy('DELETE')
        self.send_error(405)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == '__main__':
    srv = Server(('127.0.0.1', PORT), partial(Handler, directory=ROOT))
    print('serving %s on http://127.0.0.1:%d  (proxy /m/* -> %s)' % (ROOT, PORT, MACHINE), flush=True)
    srv.serve_forever()