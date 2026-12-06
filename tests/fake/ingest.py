#!/usr/bin/env python3
"""
A stand-in for the fleet server, for tests/test_cli.sh.

  ingest.py <port file> <out dir> [address] [port] [seconds]

Listens on 127.0.0.1 on a free port and writes the port number to <port file>.
The body of each POST is saved as <out dir>/<n>.ndjson, n counting on from the
files already there. Every POST is answered with 200. GET /api/devices lists
the device names the saved batches came from. Ends on SIGTERM, or by itself
after 60 s.

With an address and a port it listens there instead: 0.0.0.0 8080 is what a
QNX target in QEMU can reach (spike/t12.sh).
"""
import http.server, json, os, signal, sys, time

port_file, out_dir = sys.argv[1], sys.argv[2]
address = sys.argv[3] if len(sys.argv) > 3 else '127.0.0.1'
port = int(sys.argv[4]) if len(sys.argv) > 4 else 0
seconds = int(sys.argv[5]) if len(sys.argv) > 5 else 60
count = len([f for f in os.listdir(out_dir) if f.endswith('.ndjson')])

class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        global count
        body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        count += 1
        with open(os.path.join(out_dir, '%03d.ndjson' % count), 'wb') as f:
            f.write(body)
        out = b'{"ok":true,"tail_s":0}\n'
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(out)))
        self.end_headers()
        self.wfile.write(out)

    def do_GET(self):
        # The device list, as far as tools/fleet_sim.sh reads it: every name a batch came from.
        if self.path != '/api/devices':
            self.send_error(404)
            return
        names = set()
        for f in os.listdir(out_dir):
            if f.endswith('.ndjson'):
                with open(os.path.join(out_dir, f), 'rb') as b:
                    names.add(json.loads(b.readline())['device'])
        rows = [{'name': n, 'state': 'online', 'dropped_batches': 0} for n in sorted(names)]
        out = json.dumps({'now_ms': int(time.time() * 1000), 'devices': rows}, separators=(',', ':')).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(out)))
        self.end_headers()
        self.wfile.write(out)

    def log_message(self, *args):
        pass

signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
server = http.server.HTTPServer((address, port), Handler)
server.timeout = 0.2
with open(port_file + '.tmp', 'w') as f:
    f.write(str(server.server_address[1]))
os.replace(port_file + '.tmp', port_file)         # the port file appears whole, or not at all
end = time.time() + seconds
while time.time() < end:
    server.handle_request()
