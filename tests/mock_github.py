#!/usr/bin/env python3
"""A stand-in for GitHub's release API, to test the Update Game menu on a PC.
   mock_github.py PORT FILE.nro [TAG] [bad-digest]
The API answers on 127.0.0.1 and sends downloads to "localhost" (another host),
where the log shows whether the token leaked along."""
import hashlib, json, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
port, blob = int(sys.argv[1]), open(sys.argv[2], 'rb').read()
tag = sys.argv[3] if len(sys.argv) > 3 else 'v9.9.9'
digest = hashlib.sha256(blob).hexdigest()
if 'bad-digest' in sys.argv: digest = '0' * 64

class H(BaseHTTPRequestHandler):
    def send(self, code, body=b'', headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        auth = self.headers.get('Authorization')
        print(self.headers['Host'].split(':')[0], self.path, 'auth=' + ('yes' if auth else 'no'), flush=True)
        if self.path == '/blob': return self.send(200, blob)
        if auth != 'Bearer good-token': return self.send(401, b'{"message":"Bad credentials"}')
        api = f'http://127.0.0.1:{port}/repos/o/r'
        if self.path == '/repos/o/r/releases/latest':
            return self.send(200, json.dumps({'url': api + '/releases/1', 'tag_name': tag, 'name': 'x', 'assets': [
                {'url': api + '/releases/assets/7', 'id': 7, 'name': 'game.nro', 'label': None,
                 'uploader': {'login': 'o', 'url': 'u'}, 'size': len(blob), 'digest': 'sha256:' + digest,
                 'browser_download_url': 'x'}]}, indent=1).encode())
        if self.path == '/repos/o/r/releases/assets/7':
            return self.send(302, headers=[('Location', f'http://localhost:{port}/blob')])
        self.send(404)
    def log_message(self, *a): pass
ThreadingHTTPServer(('127.0.0.1', port), H).serve_forever()
