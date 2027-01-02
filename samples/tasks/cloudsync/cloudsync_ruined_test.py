#!/usr/bin/env python3
"""retroarch --cloudsync against a local WebDAV server, after a power loss
that left a file on the device empty, or with zeros for its contents: a
save, the record of the last sync, or the journal.

The server's save has to stay, and come back to the device; nothing else may
be replaced or deleted. A save that was blank from the start is synced as
any other.

    python3 cloudsync_ruined_test.py ./retroarch
"""

import os
import shutil
import sys
import tempfile
import threading

from cloudsync_cutoff_test import Dav, Device, Server, server_has

GOOD = {"a": "a" * 5000, "b": "b0", "c": "c0"}


def ruin(path, how):
    size = os.path.getsize(path)
    with open(path, "wb") as f:
        f.write({"empty": b"", "zeros": bytes(size),
                 "longer": bytes(size + 9)}[how])


def check(dev, sync, want, clean=True):
    ok = dev.sync()
    log = " ".join(l for l in dev.log.splitlines()
                   if "[WARN] [CloudSync]" in l or "ERROR" in l)[:400]
    if server_has(sync) != want:
        return "the server has %.200r: %s" % (server_has(sync), log)
    if dev.has() != want:
        return "the device has %.200r: %s" % (dev.has(), log)
    if clean and not ok:
        return "failed: " + log
    return True


def save(dev, two, sync, how):
    ruin(os.path.join(dev.saves, "a.srm"), how)
    return check(dev, sync, GOOD)


def save_and_other(dev, two, sync, how):
    """Another device has a newer one: no conflict with nothing"""
    two.write(a="a1")
    if not two.sync():
        return "the other's"
    ruin(os.path.join(dev.saves, "a.srm"), how)
    return check(dev, sync, dict(GOOD, a="a1"))


def record(dev, two, sync, how):
    ruin(os.path.join(dev.base, "assets", "manifest.local"), how)
    return check(dev, sync, GOOD)


def record_and_save(dev, two, sync, how):
    ruin(os.path.join(dev.base, "assets", "manifest.local"), how)
    return save(dev, two, sync, how)


def journal(dev, two, sync, how):
    with open(os.path.join(dev.base, "assets", "cloudsync.journal"), "w") as f:
        f.write("x" * 64)
    ruin(os.path.join(dev.base, "assets", "cloudsync.journal"), how)
    dev.write(b="b1")
    return check(dev, sync, dict(GOOD, b="b1"))


def blank(dev, two, sync, how):
    """Never anything else: not ruined"""
    dev.write(new="\0" * 32)
    want = dict(GOOD, new="\0" * 32)
    said = check(dev, sync, want)
    if said is not True:
        return said
    dev.write(new="n1")
    return check(dev, sync, dict(want, new="n1"))


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    retroarch = os.path.abspath(sys.argv[1])
    server = Server(("127.0.0.1", 0), Dav)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = tempfile.mkdtemp(prefix="cloudsync_ruined_")
    bad = 0
    try:
        for case in (save, save_and_other, record, record_and_save, journal, blank):
            for how in ("empty", "zeros", "longer"):
                name = case.__name__ + "-" + how
                dev = Device(retroarch, os.path.join(root, name), port, name)
                two = Device(retroarch, os.path.join(root, name + "-2"), port, name)
                dev.write(**GOOD)
                if not dev.sync() or not two.sync():
                    said = "the first syncs"
                else:
                    said = case(dev, two, name, how)
                bad += said is not True
                print("%s %s%s" % ("ok  " if said is True else "FAIL", name,
                                   "" if said is True else ": " + said))
    finally:
        server.shutdown()
        shutil.rmtree(root, ignore_errors=True)
    print("PASS cloudsync_ruined" if not bad else "FAIL cloudsync_ruined: %d" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
