#!/usr/bin/env python3
"""retroarch --cloudsync against a local WebDAV server that goes away for
good at one request after another, done or not, or retroarch is killed at
it, and both are back for the next sync, by when the player has gone on with
the saves or deleted one.

Nobody else has touched the server, so that next sync must neither find a
conflict nor bring back what the player deleted, and has to leave the
server and the device with the player's last files. What another device did
change stays a conflict, and is on the server as that left it.

And a server that drops the connection at one request only, done or not:
that sync has to come through as if nothing had been.

    python3 cloudsync_cutoff_test.py ./retroarch
"""

import hashlib
import http.server
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from xml.sax.saxutils import escape


class Dav(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    files = {}       # path: [content, number]
    dirs = set()
    etags = True
    writes = 0
    asked = 0
    goes_at = 0      # the request at which the server goes
    does_it = False  # and whether that is still done
    gone = False
    once = False     # that request only
    kill = None      # what to kill as it does
    lock = threading.Lock()

    def log_message(self, fmt, *args):
        pass

    def tag(self, path):
        return '"%d"' % Dav.files[path][1]

    def reply(self, code, body=b"", extra=()):
        if self.mute:
            self.close_connection = True
            return
        self.send_response(code)
        for k, v in extra:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def handle_one(self):
        n = int(self.headers.get("Content-Length") or "0")
        body = self.rfile.read(n) if n else b""
        with Dav.lock:
            Dav.asked += 1
            self.mute = Dav.gone
            if Dav.asked == Dav.goes_at:
                self.mute = True
                Dav.gone = not Dav.once
                if Dav.kill:
                    time.sleep(0.2)     # for what it was sent before
                    Dav.kill.kill()
                if not Dav.does_it:
                    self.close_connection = True
                    return
            elif Dav.gone:
                self.close_connection = True
                return
            getattr(self, "dav_" + self.command)(self.path, body)

    do_OPTIONS = do_GET = do_PUT = do_MKCOL = do_DELETE = handle_one
    do_MOVE = do_COPY = do_PROPFIND = do_HEAD = handle_one

    def meant(self, path):
        """What If-Match and If-None-Match ask for"""
        if not Dav.etags:
            return True
        want, none = self.headers.get("If-Match"), self.headers.get("If-None-Match")
        if want and (path not in Dav.files or want not in ("*", self.tag(path))):
            return False
        return not (none == "*" and path in Dav.files)

    def etag(self, path):
        return (("ETag", self.tag(path)),) if Dav.etags else ()

    def put(self, path, body):
        Dav.writes += 1
        Dav.files[path] = [body, Dav.writes]

    def dav_OPTIONS(self, path, body):
        self.reply(200, extra=(("DAV", "1, 2"),
                               ("Allow", "OPTIONS, GET, PUT, DELETE, MKCOL, PROPFIND, MOVE, COPY")))

    def dav_GET(self, path, body):
        if path not in Dav.files:
            self.reply(404)
        elif Dav.etags and self.headers.get("If-None-Match") == self.tag(path):
            self.reply(304, extra=self.etag(path))
        else:
            self.reply(200, Dav.files[path][0], self.etag(path))

    dav_HEAD = dav_GET

    def dav_PUT(self, path, body):
        if not self.meant(path):
            self.reply(412)
            return
        code = 204 if path in Dav.files else 201
        self.put(path, body)
        self.reply(code, extra=self.etag(path))

    def dav_MKCOL(self, path, body):
        there = path.rstrip("/") in Dav.dirs
        Dav.dirs.add(path.rstrip("/"))
        self.reply(405 if there else 201)

    def dav_DELETE(self, path, body):
        if path not in Dav.files:
            self.reply(404)
        elif not self.meant(path):
            self.reply(412)
        else:
            del Dav.files[path]
            self.reply(204)

    def dav_COPY(self, path, body):
        to = self.headers["Destination"].split("/", 3)
        to = "/" + to[3] if len(to) > 3 else to[-1]
        if path not in Dav.files:
            self.reply(404)
        elif not self.meant(path) or (self.headers.get("Overwrite") == "F" and to in Dav.files):
            self.reply(412)
        else:
            self.put(to, Dav.files[path][0])
            if self.command == "MOVE":
                del Dav.files[path]
            self.reply(201)

    dav_MOVE = dav_COPY

    def dav_PROPFIND(self, path, body):
        base = path.rstrip("/")
        rows = [(base + "/", True)]
        rows += [(d + "/", True) for d in Dav.dirs if d.rpartition("/")[0] == base]
        rows += [(f, False) for f in Dav.files if f.rpartition("/")[0] == base]
        out = ['<?xml version="1.0"?><d:multistatus xmlns:d="DAV:">']
        for href, is_dir in rows:
            prop = "<d:resourcetype>%s</d:resourcetype>" % ("<d:collection/>" if is_dir else "")
            if not is_dir and Dav.etags:
                prop += "<d:getetag>%s</d:getetag>" % escape(self.tag(href))
            out.append("<d:response><d:href>%s</d:href><d:propstat><d:prop>%s</d:prop>"
                       "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
                       % (escape(href), prop))
        out.append("</d:multistatus>")
        self.reply(207, "".join(out).encode(), (("Content-Type", "application/xml"),))


class Server(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass         # a connection that was killed


class Device:
    def __init__(self, retroarch, base, port, sync):
        self.retroarch, self.base = retroarch, base
        self.saves = os.path.join(base, "saves")
        self.cfg = os.path.join(base, "retroarch.cfg")
        for d in ("saves", "states", "assets"):
            os.makedirs(os.path.join(base, d))
        with open(self.cfg, "w") as f:
            for k, v in (("cloud_sync_enable", "true"),
                         ("cloud_sync_driver", "webdav"),
                         ("webdav_url", "http://127.0.0.1:%d/%s/" % (port, sync)),
                         ("cloud_sync_sync_saves", "true"),
                         ("cloud_sync_sync_configs", "false"),
                         ("cloud_sync_sync_thumbs", "false"),
                         ("cloud_sync_sync_system", "false"),
                         ("savefile_directory", self.saves),
                         ("savestate_directory", os.path.join(base, "states")),
                         ("core_assets_directory", os.path.join(base, "assets")),
                         ("config_save_on_exit", "false")):
                f.write('%s = "%s"\n' % (k, v))

    def sync(self, killed=False):
        p = subprocess.Popen([self.retroarch, "-c", self.cfg, "--cloudsync", "--verbose"],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        Dav.kill = p if killed else None
        self.log = p.communicate(timeout=120)[0].decode("utf-8", "replace")
        Dav.kill = None
        return p.returncode == 0

    def write(self, **saves):
        for name, text in saves.items():
            path = os.path.join(self.saves, name + ".srm")
            if text is None:
                os.remove(path)
            else:
                with open(path, "w") as f:
                    f.write(text)

    def has(self):
        out = {}
        for name in os.listdir(self.saves):
            with open(os.path.join(self.saves, name)) as f:
                out[name[:-4]] = f.read()
        return out


def server_has(sync):
    pre = "/%s/saves/" % sync
    return {p[len(pre):-4]: f[0].decode() for p, f in Dav.files.items()
            if p.startswith(pre) and p.endswith(".srm")}


def one(retroarch, root, port, name, at, does_it, killed, other):
    """True, or what is wrong; and whether the server was still there"""
    sync = name
    dev = Device(retroarch, os.path.join(root, name), port, sync)
    keep = "k" * 40
    dev.write(keep=keep, a="a0", b="b0", c="c0", d="d0")
    if not dev.sync():
        return "the first sync", False
    if other == "download":
        two = Device(retroarch, os.path.join(root, name + "-2"), port, sync)
        if not two.sync():
            return "the other's first", False
        two.write(a="a1", b="b1")
        if not two.sync():
            return "the other's second", False
    else:
        dev.write(a="a1", b="b1", c=None, new="n1")
    with Dav.lock:
        Dav.asked, Dav.goes_at, Dav.does_it = 0, at, does_it
    dev.sync(killed)
    with Dav.lock:
        there, Dav.goes_at, Dav.gone = not Dav.gone, 0, False
        if other == "conflict":
            for path in list(Dav.files):
                if path == "/%s/saves/a.srm" % sync:
                    Dav.writes += 1
                    Dav.files[path] = [b"another's", Dav.writes]
            path = "/%s/manifest.server" % sync
            rows = json.loads(Dav.files[path][0])
            # or that device is not there yet itself, which an ETag tells
            for row in rows:
                if row["path"] == "saves/a.srm" and not (at % 2 and Dav.etags):
                    row["hash"] = hashlib.md5(b"another's").hexdigest()
                    row.pop("etag", None)
            Dav.writes += 1
            Dav.files[path] = [json.dumps(rows).encode(), Dav.writes]
    # what a sync that was cut off had fetched is played on, and the rest too
    last = {"keep": keep, "a": "a2", "b": "b2", "d": "d0"}
    if other == "download":
        had = dev.has()
        last["c"] = "c0"
        for f in "ab":
            if had[f] == f + "1":
                dev.write(**{f: f + "2"})
            else:
                last[f] = f + "1"       # not fetched yet: comes now
    else:
        last.update(new="n2", c="c2" if at % 2 else None)
        dev.write(a="a2", b="b2", new="n2")
        if at % 3 == 2:
            dev.write(b=None)
            del last["b"]
        if at % 2:
            dev.write(c="c2")
        else:
            del last["c"]
    ok = dev.sync()
    if other == "conflict":
        if ok or "Conflicting change of saves/a.srm" not in dev.log:
            return "no conflict where there is one", there
        if server_has(sync).get("a") != "another's":
            return "another's save was replaced", there
        return True, there
    if not ok:
        return "failed: " + " ".join(l for l in dev.log.splitlines()
                                     if "[WARN] [CloudSync]" in l or "ERROR" in l)[:400], there
    if server_has(sync) != last:
        return "the server has %r, not %r" % (server_has(sync), last), there
    if dev.has() != last:
        return "the device has %r, not %r" % (dev.has(), last), there
    if os.path.exists(os.path.join(dev.base, "assets", "cloudsync.journal")):
        return "the journal is left", there
    return True, there


def lost(retroarch, root, port, name, at, does_it):
    """True, or what is wrong; and whether there was such a request"""
    dev = Device(retroarch, os.path.join(root, name), port, name)
    two = Device(retroarch, os.path.join(root, name + "-2"), port, name)
    dev.write(a="a0", b="b0", c="c0")
    if not dev.sync() or not two.sync():
        return "the first syncs", True
    two.write(b="b1")
    if not two.sync():
        return "the other's second", True
    dev.write(a="a1", c=None, new="n1")
    with Dav.lock:
        Dav.asked, Dav.goes_at, Dav.does_it, Dav.once = 0, at, does_it, True
    ok = dev.sync()
    with Dav.lock:
        there, Dav.goes_at, Dav.once = Dav.asked >= at, 0, False
    want = {"a": "a1", "b": "b1", "new": "n1"}
    if not ok:
        return "failed: " + " ".join(l for l in dev.log.splitlines()
                                     if "[WARN] [CloudSync]" in l)[:400], there
    if server_has(name) != want:
        return "the server has %r" % server_has(name), there
    if dev.has() != want:
        return "the device has %r" % dev.has(), there
    return True, there


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    retroarch = os.path.abspath(sys.argv[1])
    server = Server(("127.0.0.1", 0), Dav)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = tempfile.mkdtemp(prefix="cloudsync_cutoff_")
    bad = 0
    try:
        for etags in (True, False):
            Dav.etags = etags
            for other in ("upload", "download", "conflict"):
                for does_it, killed in ((False, False), (True, False), (True, True)):
                    at, runs = 0, 0
                    while True:
                        at += 1
                        runs += 1
                        name = "%s-%d-%d%d-%d" % (other, etags, does_it, killed, at)
                        said, there = one(retroarch, root, server.server_address[1],
                                          name, at, does_it, killed, other)
                        if said is not True:
                            bad += 1
                            print("FAIL %s: %s" % (name, said))
                        if there:
                            break
                    print("%s: ETags %s, %s each of %d requests"
                          % (other, "yes" if etags else "no",
                             "killed after" if killed else "cut off after" if does_it
                             else "cut off at", runs - 1))
            for does_it in (False, True):
                at, there = 0, True
                while there:
                    at += 1
                    name = "lost-%d-%d-%d" % (etags, does_it, at)
                    said, there = lost(retroarch, root, server.server_address[1],
                                       name, at, does_it)
                    if said is not True:
                        bad += 1
                        print("FAIL %s: %s" % (name, said))
                print("lost: ETags %s, %s of each of %d requests"
                      % ("yes" if etags else "no",
                         "the answer" if does_it else "all", at - 1))
    finally:
        server.shutdown()
        shutil.rmtree(root, ignore_errors=True)
    print("PASS cloudsync_cutoff" if not bad else "FAIL cloudsync_cutoff: %d" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
