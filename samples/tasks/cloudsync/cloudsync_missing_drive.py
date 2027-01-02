#!/usr/bin/env python3
"""retroarch --cloudsync when what it synced is on a drive that is not
there: nothing may be deleted from the server for it, and with the drive
back the next sync goes on as if nothing had been. What the player deleted
is deleted from the server.

    python3 cloudsync_missing_drive.py ./retroarch
"""

import copy
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

import cloudsync_cli_e2e
from cloudsync_cli_e2e import Dav

cloudsync_cli_e2e.HOLD = 0

ROOT = ["r%d.srm" % i for i in range(6)]
SUB = ["usb/u%d.srm" % i for i in range(3)]
DEEP = ["usb/deep/d.srm"]
LINK = ["link.srm"]
ALL = ROOT + SUB + DEEP + LINK


def away(path, to, mount=False):
    """The drive at @path is unplugged, which leaves nothing or, with
    @mount, the empty directory that it was mounted at."""
    os.rename(path, to)
    if mount:
        os.mkdir(path)
        os.utime(path, (time.time() - 3600,) * 2)


def back(path, to):
    if os.path.isdir(path):
        os.rmdir(path)
    os.rename(to, path)


def delete(case, names):
    for n in names:
        os.unlink(os.path.join(case.saves, n))


def unlink_usb(case):
    """Most of a folder at once is asked about first, so two files and then
    the link with the two that are left."""
    delete(case, SUB[:2])
    case.sync()
    time.sleep(1.1)
    os.unlink(case.usb)


# What happens, and what the server loses or what drive is plugged in again
MISSING = (
    ("the saves folder is gone", lambda c: c.saves, False),
    ("the saves folder is an empty mount point", lambda c: c.saves, True),
    ("a folder is a link to a drive that is gone", lambda c: c.drive, False),
    ("a folder is an empty mount point", lambda c: c.drive, True),
    ("a folder in a folder is an empty mount point",
     lambda c: os.path.join(c.drive, "deep"), True),
    ("a file is a link to a drive that is gone", lambda c: c.file, False),
)
DELETED = (
    ("a file is deleted", lambda c: delete(c, ROOT[:1]), ROOT[:1]),
    ("the files of a folder are deleted", lambda c: delete(c, DEEP), DEEP),
    ("a folder is deleted",
     lambda c: shutil.rmtree(os.path.join(c.drive, "deep")), DEEP),
    ("a link to a folder is deleted", unlink_usb, SUB + DEEP),
    ("a link to a file is deleted", lambda c: delete(c, LINK), LINK),
)


# The same, of what another device deletes meanwhile: none of it comes back
DELETED_THERE = (
    ("the saves folder", lambda c: c.saves, True, ROOT),
    ("a linked folder", lambda c: c.drive, False, SUB + DEEP),
    ("a folder", lambda c: c.drive, True, SUB + DEEP),
    ("some of a folder", lambda c: c.drive, True, SUB[:1]),
    ("a folder in a folder", lambda c: os.path.join(c.drive, "deep"), True, DEEP),
    ("a linked file", lambda c: c.file, False, LINK),
)


class Case:
    def second(self):
        """Another device that syncs with the same server."""
        other = copy.copy(self)
        base = self.away + ".other"
        other.saves = os.path.join(base, "saves")
        for d in ("saves", "states", "assets"):
            os.makedirs(os.path.join(base, d))
        other.cfg = os.path.join(base, "retroarch.cfg")
        with open(self.cfg) as f, open(other.cfg, "w") as t:
            t.write(f.read().replace(os.path.dirname(self.saves), base))
        return other

    def __init__(self, retroarch, root, port, n, threaded):
        self.tag = "%d%s" % (n, "t" if threaded else "")
        self.retroarch = retroarch
        base = os.path.join(root, self.tag)
        self.saves = os.path.join(base, "saves")
        self.away = os.path.join(base, "away")
        self.drive = os.path.join(base, "drive")
        self.file = os.path.join(base, "file.srm")
        self.usb = os.path.join(self.saves, "usb")
        for d in ("saves", "states", "assets", "drive/deep"):
            os.makedirs(os.path.join(base, d))
        os.symlink(self.drive, self.usb)
        with open(self.file, "w") as f:
            f.write("link.srm")
        os.symlink(self.file, os.path.join(self.saves, LINK[0]))
        for name in ROOT + SUB + DEEP:
            with open(os.path.join(self.saves, name), "w") as f:
                f.write(name)
        self.cfg = os.path.join(base, "retroarch.cfg")
        with open(self.cfg, "w") as f:
            for k, v in (("cloud_sync_enable", "true"),
                         ("cloud_sync_driver", "webdav"),
                         ("cloud_sync_destructive", "true"),
                         ("webdav_url", "http://127.0.0.1:%d/%s/" % (port, self.tag)),
                         ("cloud_sync_sync_saves", "true"),
                         ("cloud_sync_sync_configs", "false"),
                         ("cloud_sync_sync_thumbs", "false"),
                         ("cloud_sync_sync_system", "false"),
                         ("threaded_data_runloop_enable",
                          "true" if threaded else "false"),
                         ("savefile_directory", self.saves),
                         ("savestate_directory", os.path.join(base, "states")),
                         ("core_assets_directory", os.path.join(base, "assets")),
                         ("config_save_on_exit", "false")):
                f.write('%s = "%s"\n' % (k, v))

    def sync(self):
        p = subprocess.run([self.retroarch, "-c", self.cfg, "--cloudsync", "--verbose"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=120)
        self.log = p.stdout.decode("utf-8", "replace")

    def server(self):
        root = "/%s/saves/" % self.tag
        with Dav.lock:
            return set(k[len(root):] for k in Dav.files if k.startswith(root))


def tell(case, name, threaded, got, want, step):
    if got == want:
        return True
    print("FAIL %s%s: %s, the server lost %s and kept %s"
          % (name, ", threaded" if threaded else "", step,
             sorted(want - got), sorted(got - want)))
    print("\n".join("     " + l for l in case.log.splitlines()
                    if "[CloudSync]" in l))
    return False


def run(case, name, change, want, drive, threaded):
    case.sync()
    if not tell(case, name, threaded, case.server(), set(ALL), "the first sync"):
        return False
    time.sleep(1.1)    # dates are in seconds
    change()
    # twice: what was left alone is not forgotten either
    for _ in range(2):
        case.sync()
        if not tell(case, name, threaded, case.server(), want, "the next sync"):
            return False
    if drive:
        back(drive, case.away)
        case.sync()
        if not tell(case, name, threaded, case.server(), want, "with the drive back"):
            return False
        for n in ALL:
            with open(os.path.join(case.saves, n)) as f:
                if f.read() != n:
                    print("FAIL %s: %s is not what it was" % (name, n))
                    return False
    print("ok   %s%s" % (name, ", threaded" if threaded else ""))
    return True


def run_deleted_there(case, name, drive, mount, gone, threaded):
    name = "%s is away, and another device deletes it" % name
    want = set(ALL) - set(gone)
    case.sync()
    other = case.second()
    other.sync()
    time.sleep(1.1)
    away(drive, case.away, mount)
    # two at a time: most of a folder at once is asked about first
    for i in range(0, len(gone), 2):
        delete(other, gone[i:i + 2])
        other.sync()
        time.sleep(1.1)
    if not tell(other, name, threaded, case.server(), want, "the other device"):
        return False
    for _ in range(2):
        case.sync()
        if not tell(case, name, threaded, case.server(), want, "without the drive"):
            return False
    back(drive, case.away)
    for _ in range(2):
        case.sync()
        if not tell(case, name, threaded, case.server(), want, "with the drive back"):
            return False
    here = set(n for n in ALL if os.path.exists(os.path.join(case.saves, n)))
    if here != want:
        print("FAIL %s: here are %s" % (name, sorted(here)))
        return False
    print("ok   %s%s" % (name, ", threaded" if threaded else ""))
    return True


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    retroarch = os.path.abspath(sys.argv[1])
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Dav)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = tempfile.mkdtemp(prefix="cloudsync_drive_")
    ok = True
    try:
        n = 0
        for threaded in (False, True):
            for name, path, mount in MISSING:
                case = Case(retroarch, root, server.server_address[1], n, threaded)
                n += 1
                ok = run(case, name, lambda: away(path(case), case.away, mount),
                         set(ALL), path(case), threaded) and ok
            for name, change, lost in DELETED:
                case = Case(retroarch, root, server.server_address[1], n, threaded)
                n += 1
                ok = run(case, name, lambda: change(case),
                         set(ALL) - set(lost), None, threaded) and ok
            for name, path, mount, gone in DELETED_THERE:
                case = Case(retroarch, root, server.server_address[1], n, threaded)
                n += 1
                ok = run_deleted_there(case, name, path(case), mount, gone,
                                       threaded) and ok
    finally:
        server.shutdown()
        shutil.rmtree(root, ignore_errors=True)
    print("%s cloudsync_missing_drive" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
