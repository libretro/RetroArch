#!/usr/bin/env python3
"""retroarch --cloudsync against a local WebDAV server that holds every
GET for a while, with Threaded Tasks off and on.

The run must exit 0 once the sync has reported, having uploaded the
local save and downloaded the server's, and must not spend the held
transfers polling: its CPU time stays well under the time they were held.

    python3 cloudsync_cli_e2e.py ./retroarch
"""

import hashlib
import http.server
import json
import os
import resource
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HOLD = 1.5       # seconds each GET is held
CPU_LIMIT = 1.0  # a polling wait spends about HOLD per held GET
SERVER_SAVE = b"server save"


class Dav(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    files = {}
    seen = []
    lock = threading.Lock()

    def log_message(self, fmt, *args):
        pass

    def reply(self, code, body=b"", extra=()):
        self.send_response(code)
        for k, v in extra:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def note(self):
        with Dav.lock:
            Dav.seen.append((self.command, self.path))

    def do_OPTIONS(self):
        self.note()
        self.reply(200, extra=(("DAV", "1, 2"),
                               ("Allow", "OPTIONS, GET, PUT, DELETE, MKCOL, PROPFIND, MOVE, COPY")))

    def do_GET(self):
        self.note()
        time.sleep(HOLD)
        with Dav.lock:
            body = Dav.files.get(self.path)
        if body is None:
            self.reply(404)
        else:
            self.reply(200, body)

    def do_PUT(self):
        self.note()
        n = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(n) if n else b""
        with Dav.lock:
            Dav.files[self.path] = body
        self.reply(201)

    def do_MKCOL(self):
        self.note()
        self.reply(201)

    def do_DELETE(self):
        self.note()
        with Dav.lock:
            Dav.files.pop(self.path, None)
        self.reply(204)

    def do_MOVE(self):
        self.note()
        self.reply(201)

    def do_COPY(self):
        self.note()
        dest = "/" + self.headers["Destination"].split("//", 1)[-1].split("/", 1)[1]
        with Dav.lock:
            there = self.path in Dav.files
            if there:
                Dav.files[dest] = Dav.files[self.path]
        self.reply(201 if there else 404)

    def do_PROPFIND(self):
        self.note()
        # the connection is kept: what is not read is taken for a request
        self.rfile.read(int(self.headers.get("Content-Length", "0")))
        self.reply(207, b'<?xml version="1.0"?><d:multistatus xmlns:d="DAV:"/>',
                   (("Content-Type", "application/xml"),))


def run(retroarch, root, port, threaded):
    tag = "threaded" if threaded else "unthreaded"
    base = os.path.join(root, tag)
    saves = os.path.join(base, "saves")
    for d in ("saves", "states", "assets"):
        os.makedirs(os.path.join(base, d))
    with open(os.path.join(saves, "game.srm"), "wb") as f:
        f.write(b"save data")
    with Dav.lock:
        Dav.files["/%s/saves/other.srm" % tag] = SERVER_SAVE
        Dav.files["/%s/manifest.server" % tag] = json.dumps(
            [{"path": "saves/other.srm",
              "hash": hashlib.md5(SERVER_SAVE).hexdigest()}]).encode()
    cfg = os.path.join(base, "retroarch.cfg")
    with open(cfg, "w") as f:
        for k, v in (("cloud_sync_enable", "true"),
                     ("cloud_sync_driver", "webdav"),
                     ("webdav_url", "http://127.0.0.1:%d/%s/" % (port, tag)),
                     ("cloud_sync_sync_saves", "true"),
                     ("cloud_sync_sync_configs", "false"),
                     ("cloud_sync_sync_thumbs", "false"),
                     ("cloud_sync_sync_system", "false"),
                     ("threaded_data_runloop_enable",
                      "true" if threaded else "false"),
                     ("savefile_directory", saves),
                     ("savestate_directory", os.path.join(base, "states")),
                     ("core_assets_directory", os.path.join(base, "assets")),
                     ("config_save_on_exit", "false")):
            f.write('%s = "%s"\n' % (k, v))

    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    t0 = time.monotonic()
    p = subprocess.run([retroarch, "-c", cfg, "--cloudsync"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=120)
    wall = time.monotonic() - t0
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = (after.ru_utime - before.ru_utime) + (after.ru_stime - before.ru_stime)

    with Dav.lock:
        gets = sum(1 for m, path in Dav.seen
                   if m == "GET" and path.startswith("/%s/" % tag))
        uploaded = "/%s/saves/game.srm" % tag in Dav.files

    ok = True
    if p.returncode != 0:
        print("FAIL %s: exit code %d" % (tag, p.returncode))
        ok = False
    if not uploaded:
        print("FAIL %s: the save never reached the server" % tag)
        ok = False
    try:
        with open(os.path.join(saves, "other.srm"), "rb") as f:
            downloaded = f.read() == SERVER_SAVE
    except OSError:
        downloaded = False
    if not downloaded:
        print("FAIL %s: the server's save never arrived" % tag)
        ok = False
    if gets < 2 or wall < gets * HOLD:
        print("FAIL %s: did not wait for the held transfer (%d GETs, %.2fs)"
              % (tag, gets, wall))
        ok = False
    if cpu > CPU_LIMIT:
        print("FAIL %s: %.2fs of CPU over %.2fs held: the wait polled"
              % (tag, cpu, gets * HOLD))
        ok = False
    if not ok:
        sys.stdout.write(p.stdout.decode("utf-8", "replace")[-4000:])
    else:
        print("ok %s: %d held GETs, %.2fs wall, %.2fs CPU"
              % (tag, gets, wall, cpu))
    return ok


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    retroarch = os.path.abspath(sys.argv[1])
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Dav)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = tempfile.mkdtemp(prefix="cloudsync_cli_")
    try:
        ok = run(retroarch, root, server.server_address[1], False)
        ok = run(retroarch, root, server.server_address[1], True) and ok
    finally:
        server.shutdown()
        shutil.rmtree(root, ignore_errors=True)
    print("PASS cloudsync_cli_e2e" if ok else "FAIL cloudsync_cli_e2e")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
