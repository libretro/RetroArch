#!/usr/bin/env python3
"""Save lanes against a built retroarch binary (Linux; the Windows
lanes on Windows).

Null drivers, no display, audio off, every folder RetroArch uses and
XDG_CONFIG_HOME/HOME inside a fresh run folder per run.  Build the core
and the shim first: make -C samples/runloop/save_e2e.  On Windows, the
cores only: make CC=x86_64-w64-mingw32-gcc save_e2e_core.dll save_core.dll.

  run.py --retroarch ./retroarch --run-dir <dir> [--lane L] [--runs N]
"""
import argparse
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import zipfile
import zlib
from pathlib import Path

try:
    import resource
except ImportError:
    resource = None

HERE = Path(__file__).resolve().parent
WINDOWS = os.name == 'nt'
SIZE = 8192
DIRS = ('saves', 'states', 'system', 'assets', 'config', 'remaps',
        'playlists', 'cache', 'screenshots', 'thumbnails', 'logs', 'home',
        'xdg-config', 'xdg-data', 'xdg-cache', 'xdg-state') + (
            ('appdata', 'localappdata') if WINDOWS else ())


def pattern(seed, size=SIZE):
    """The bytes save_e2e_core.c's fill() makes for this seed."""
    out = bytearray(size)
    s = seed
    for i in range(size):
        s = (s * 1103515245 + 12345) & 0xFFFFFFFF
        out[i] = (s >> 16) & 0xFF
    return bytes(out)


class Run:
    def __init__(self, base, name):
        self.dir = Path(base) / name
        if self.dir.exists():
            shutil.rmtree(self.dir)
        for d in DIRS:
            (self.dir / d).mkdir(parents=True)
        self.saves = self.dir / 'saves'
        self.srm = self.saves / 'game.srm'
        self.content = self.dir / 'game.bin'
        self.content.write_bytes(b'')
        self.log = self.dir / 'retroarch.log'

    def config(self, *, path_format=str, **extra):
        d = self.dir
        values = {
            'savefile_directory': d / 'saves',
            'savestate_directory': d / 'states',
            'system_directory': d / 'system',
            'core_assets_directory': d / 'assets',
            'rgui_config_directory': d / 'config',
            'input_remapping_directory': d / 'remaps',
            'playlist_directory': d / 'playlists',
            'cache_directory': d / 'cache',
            'screenshot_directory': d / 'screenshots',
            'thumbnails_directory': d / 'thumbnails',
            'log_dir': d / 'logs',
            'libretro_info_path': d / 'system',
            'video_driver': 'null', 'audio_driver': 'null',
            'audio_enable': 'false', 'microphone_enable': 'false',
            # The null joypad driver cannot start, so RetroArch falls
            # back to a real one that opens the desktop's pads.
            'input_driver': 'null', 'input_joypad_driver': 'test',
            'menu_driver': 'rgui', 'pause_nonactive': 'false',
            'config_save_on_exit': 'false', 'history_list_enable': 'false',
            'core_info_cache_enable': 'false', 'cheevos_enable': 'false',
            'cloud_sync_enable': 'false', 'network_cmd_enable': 'false',
            'confirm_quit': 'false', 'rgui_show_start_screen': 'false',
            'savestate_auto_save': 'false', 'savestate_auto_load': 'false',
            'sort_savefiles_enable': 'false',
            'sort_savefiles_by_content_enable': 'false',
            'content_runtime_log': 'false',
            'content_runtime_log_aggregate': 'false',
            'autosave_interval': '1', 'save_file_compression': '0',
        }
        values.update(extra)
        cfg = d / 'retroarch.cfg'
        cfg.write_text(''.join('%s = "%s"\n' %
                               (k, path_format(v) if isinstance(v, Path) else v)
                               for k, v in values.items()))
        return cfg

    def env(self, **extra):
        env = {k: v for k, v in os.environ.items()
               if k not in ('DISPLAY', 'LD_PRELOAD')}
        d = self.dir
        env.update(WAYLAND_DISPLAY='nonexistent-wayland-socket',
                   HOME=str(d / 'home'),
                   XDG_CONFIG_HOME=str(d / 'xdg-config'),
                   XDG_DATA_HOME=str(d / 'xdg-data'),
                   XDG_CACHE_HOME=str(d / 'xdg-cache'),
                   XDG_STATE_HOME=str(d / 'xdg-state'),
                   SAVE_E2E_MARK=str(d / 'touched'))
        if WINDOWS:
            env.update(APPDATA=str(d / 'appdata'),
                       LOCALAPPDATA=str(d / 'localappdata'))
        env.update({k: str(v) for k, v in extra.items()})
        return env

    def start(self, args, cfg, frames, env, prefix=(), preexec=None,
              extra=(), cwd=None):
        # No cfg: RetroArch's default config file.
        cmd = list(prefix) + [str(args.retroarch)] + (
            ['--config', str(cfg)] if cfg else []) + [
                '-L', str(args.core), str(self.content),
                '--max-frames=%d' % frames, '-v'] + list(extra)
        self.proc = subprocess.Popen(cmd, cwd=cwd or self.dir, env=env,
                                     stdin=subprocess.DEVNULL,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT,
                                     preexec_fn=preexec)
        (self.dir / 'pid').write_text('%d\n' % self.proc.pid)
        # A pipe, not a file: a file-size limit would cut the log too.
        self.drain = threading.Thread(target=self._drain)
        self.drain.start()
        return self.proc

    def _drain(self):
        with open(self.log, 'wb') as f:
            for chunk in iter(lambda: self.proc.stdout.read1(4096), b''):
                f.write(chunk)
                f.flush()

    def wait(self, timeout):
        try:
            rc = self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.kill()
            rc = None
        self.drain.join()
        return rc

    def kill(self):
        """SIGKILL (TerminateProcess) our own process, nothing else."""
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()

    def temps(self):
        return sorted(p.name for p in self.saves.iterdir()
                      if p.name.endswith('.tmp'))

    def copies(self, reason, folder=None):
        """Safety copies or recovery files of game.srm with @reason."""
        d = folder or self.saves / 'backups'
        if not d.is_dir():
            return []
        return sorted(p for p in d.iterdir()
                      if p.name.startswith('game - ')
                      and p.name.endswith(' - %s.srm' % reason))

    def wait_for(self, path, timeout=30):
        deadline = time.time() + timeout
        while not path.exists() and self.proc.poll() is None \
                and time.time() < deadline:
            time.sleep(0.01)
        return path.exists()

    def wait_until(self, cond, timeout=30):
        """@cond() polled while RetroArch runs; the timeout is a watchdog."""
        deadline = time.time() + timeout
        while not cond() and self.proc.poll() is None \
                and time.time() < deadline:
            time.sleep(0.01)
        return cond()


# RetroArch's log lines for a port it could not bind.
BIND_FAILED = ('[NetCMD] Failed to bind socket',
               '[Netplay] Failed to bind port')


# Ports RetroArch binds by itself: netplay's RARCH_DISCOVERY_PORT and
# RARCH_DEFAULT_PORT (network/netplay/netplay_private.h). It binds with
# SO_REUSEADDR, so a command port given one of them still binds, and the
# commands go to the other socket.
RARCH_PORTS = (55435,)
GIVEN_PORTS = set()


def free_port(kind=socket.SOCK_DGRAM):
    """A port nothing holds: a fixed one clashes with other runs of this
    harness. RetroArch binds it a moment later, so it is none of
    RARCH_PORTS and none given out before, which may not be bound yet."""
    while True:
        with socket.socket(socket.AF_INET, kind) as s:
            s.bind(('', 0))
            port = s.getsockname()[1]
        if port not in RARCH_PORTS and port not in GIVEN_PORTS:
            GIVEN_PORTS.add(port)
            return port


def port_taken(r):
    """Another program took the port before RetroArch bound it."""
    log = r.log.read_text(errors='replace') if r.log.exists() else ''
    for line in log.splitlines():
        if any(b in line for b in BIND_FAILED):
            return 'environment: port taken: ' + line.strip()
    return None


def check(failures, cond, what):
    if not cond:
        failures.append(what)


def cfg_path(r, cfg, key, args):
    """A path setting as RetroArch reads it back (':' is its own folder)."""
    for line in cfg.read_text().splitlines():
        k, _, v = line.partition(' = ')
        if k == key:
            v = v.strip('"')
            if v.startswith(':'):
                v = str(args.retroarch.parent) + v[1:]
            elif v.startswith('~'):
                v = str(r.dir / 'home') + v[1:]
            return v
    return None


def no_core_writes_limit():
    # ulimit -f 4 with SIGXFSZ ignored: writes past 4096 bytes fail.
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))


def lane_autosave_full_disk(args, n):
    """An autosave on a full disk keeps the old save whole."""
    r = Run(args.run_dir, 'autosave_full_disk-%d' % n)
    old = pattern(11)
    r.srm.write_bytes(old)
    cfg = r.config()
    env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=12,
                SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 400, env, preexec=no_core_writes_limit)
    rc = r.wait(60)
    data = r.srm.read_bytes() if r.srm.exists() else b''
    failures = []
    check(failures, (r.dir / 'touched').exists(), 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(data) == SIZE,
          '.srm is %d bytes, not %d' % (len(data), SIZE))
    check(failures, data == old, '.srm bytes changed')
    check(failures, not r.temps(), 'temporaries left: %s' % r.temps())
    # The whole process is out of room: no recovery file fits either.
    log = r.log.read_text(errors='replace')
    left = r.copies('unsaved') + r.copies('unsaved', r.dir / 'config'
                                           / 'recovery')
    check(failures, log.count("Couldn't save %s." % r.srm) == 1,
          'not one write-failed notice at close')
    check(failures, not left, 'recovery files left: %s' % left)
    return r, failures


def lane_owed_copy_fails_then_kill(args, n):
    """A save whose copy can't be made (a file where the backups folder
    goes) stays as it is; each autosave's image replaces one recovery
    file in config/recovery, named once, and a kill leaves the newest
    there."""
    r = Run(args.run_dir, 'owed_copy_fails_then_kill-%d' % n)
    old = pattern(91)
    r.srm.write_bytes(old)
    os.chmod(r.srm, 0)
    (r.saves / 'backups').write_bytes(b'x')
    rec = r.dir / 'config' / 'recovery'
    env = r.env(SAVE_E2E_FRAME_MS=10, SAVE_E2E_TOUCHES='30:92,1000:93')
    r.start(args, r.config(), 1000000000, env)
    failures = []

    def held(seed):
        deadline = time.time() + 20
        while time.time() < deadline and r.proc.poll() is None:
            got = r.copies('unsaved', rec)
            if len(got) == 1 and got[0].read_bytes() == pattern(seed):
                break
            time.sleep(0.05)
        return r.copies('unsaved', rec)

    check(failures, r.wait_for(r.dir / 'touched-92'), 'no first touch')
    os.chmod(r.srm, 0o644)
    got1 = held(92)
    check(failures, len(got1) == 1 and got1[0].read_bytes() == pattern(92),
          'the first image is not in one recovery file: %s' % got1)
    check(failures, r.wait_for(r.dir / 'touched-93'), 'no second touch')
    got2 = held(93)
    r.kill()
    r.drain.join()
    log = log_text(r)
    told = [l for l in log.splitlines() if "Couldn't" in l
            and r.srm.name in l]
    check(failures, len(got2) == 1 and got2[0].read_bytes() == pattern(93),
          'the second image is not in one recovery file: %s' % got2)
    check(failures, got1 == got2, 'not the same recovery file')
    check(failures, r.srm.read_bytes() == old, '.srm changed')
    check(failures, not r.temps(), 'temporaries left: %s' % r.temps())
    # The recovery file's notice is on screen only (the autosave lanes
    # count it); the log has the load's notice and nothing else.
    check(failures, len(told) == 1 and "Couldn't read" in told[0],
          'notices: %s' % told)
    return r, failures


def lane_autosave_kill_mid_write(args, n):
    """Killed in the middle of an autosave write, the save is
    the old image or the new one, never a part."""
    r = Run(args.run_dir, 'autosave_kill_mid_write-%d' % n)
    old, new = pattern(21), pattern(22)
    r.srm.write_bytes(old)
    cfg = r.config()
    mark = r.dir / 'stalled'
    env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=22,
                SAVE_E2E_FRAME_MS=10, LD_PRELOAD=args.shim,
                SAVE_E2E_STALL=r.srm, SAVE_E2E_STALL_MARK=mark)
    r.start(args, cfg, 100000, env)
    deadline = time.time() + 30
    while not mark.exists() and r.proc.poll() is None \
            and time.time() < deadline:
        time.sleep(0.01)
    stalled = mark.exists()
    r.kill()
    r.drain.join()
    data = r.srm.read_bytes() if r.srm.exists() else b''
    failures = []
    check(failures, stalled, 'no write stalled (worker never wrote)')
    check(failures, data in (old, new),
          '.srm is %d bytes and neither image' % len(data))
    return r, failures


def lane_no_rewrite_at_launch(args, n):
    """An unchanged raw save is never written, compression on."""
    r = Run(args.run_dir, 'no_rewrite_at_launch-%d' % n)
    old = pattern(31)
    r.srm.write_bytes(old)
    cfg = r.config(save_file_compression='1')
    env = r.env(SAVE_E2E_FRAME_MS=10)
    trace = r.dir / 'strace.log'
    prefix = ['strace', '-f', '-qq', '-o', str(trace),
              '-e', 'trace=open,openat,creat,rename,renameat,renameat2']
    r.start(args, cfg, args.frames or 3000, env, prefix=prefix)
    rc = r.wait(120)
    srm = str(r.srm)
    writes = [l for l in trace.read_text(errors='replace').splitlines()
              if srm in l and ('O_WRONLY' in l or 'O_RDWR' in l
                               or 'rename' in l or 'creat(' in l)]
    failures = []
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, not writes, '%d writes: %s' % (len(writes),
                                                   writes[:2]))
    check(failures, r.srm.read_bytes() == old, '.srm bytes changed')
    return r, failures


def lane_unreadable_backed_up(args, n):
    """A save that cannot be read at load is copied as it is
    before the first write over it; one notice."""
    r = Run(args.run_dir, 'unreadable_backed_up-%d' % n)
    old, new = pattern(51), pattern(52)
    r.srm.write_bytes(old)
    os.chmod(r.srm, 0)
    cfg = r.config()
    env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=52,
                SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 300, env)
    # The read error passes once the game runs (a share back online).
    touched = r.wait_for(r.dir / 'touched')
    os.chmod(r.srm, 0o644)
    rc = r.wait(60)
    log = r.log.read_text(errors='replace')
    copies = r.copies('unreadable')
    failures = []
    check(failures, touched, 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(copies) == 1, '%d unreadable copies' % len(copies))
    check(failures, copies and copies[0].read_bytes() == old,
          'the copy is not the old save')
    check(failures, r.srm.read_bytes() == new, '.srm not written')
    check(failures, log.count("Couldn't read %s;" % r.srm) == 1,
          'not one unreadable notice in the log')
    return r, failures


def lane_late_core_backed_up(args, n):
    """A core that reports save RAM only after the load: the old
    save is copied before the close writes over it; no notice."""
    r = Run(args.run_dir, 'late_core_backed_up-%d' % n)
    old, new = pattern(41), pattern(42)
    r.srm.write_bytes(old)
    cfg = r.config()
    env = r.env(SAVE_E2E_LATE=5, SAVE_E2E_TOUCH_FRAME=30,
                SAVE_E2E_SEED=42, SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 100, env)
    rc = r.wait(60)
    log = r.log.read_text(errors='replace')
    copies = r.copies('not-loaded')
    failures = []
    check(failures, (r.dir / 'touched').exists(), 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(copies) == 1, '%d not-loaded copies' % len(copies))
    check(failures, copies and copies[0].read_bytes() == old,
          'the copy is not the old save')
    check(failures, 'save_e2e reported no memory for "%s"' % r.srm in log,
          'the log does not name the core')
    check(failures, "Couldn't read" not in log, 'a notice for a late core')
    check(failures, log.count('Backed up "%s" (not-loaded)' % r.srm) == 1,
          'the copy is not logged once')
    check(failures, r.srm.read_bytes() == new, 'the close did not write')
    return r, failures


def lane_late_core_autosaved(args, n):
    """A core that reports save RAM only after the load is autosaved:
    killed a few intervals after its change, the save holds it, and
    the old save is copied before the first write over it."""
    r = Run(args.run_dir, 'late_core_autosaved-%d' % n)
    old, new = pattern(43), pattern(44)
    r.srm.write_bytes(old)
    env = r.env(SAVE_E2E_LATE=50, SAVE_E2E_TOUCH_FRAME=100,
                SAVE_E2E_SEED=44, SAVE_E2E_FRAME_MS=10)
    r.start(args, r.config(), 1000000000, env)
    failures = []
    check(failures, r.wait_for(r.dir / 'touched'),
          'core never touched save RAM')
    written = r.wait_until(lambda: r.srm.read_bytes() == new, 10)
    r.kill()
    r.drain.join()
    copies = r.copies('not-loaded')
    check(failures, written, 'not autosaved 10 intervals after the change')
    check(failures, len(copies) == 1 and copies[0].read_bytes() == old,
          '%d not-loaded copies, want 1 holding the old save'
          % len(copies))
    return r, failures

def lane_noload_save_backed_up(args, n):
    """--sram-mode noload-save: the save is not loaded, so it is copied
    before the first write over it."""
    r = Run(args.run_dir, 'noload_save_backed_up-%d' % n)
    old, new = pattern(81), pattern(82)
    r.srm.write_bytes(old)
    cfg = r.config()
    env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=82,
                SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 300, env, extra=('--sram-mode', 'noload-save'))
    rc = r.wait(60)
    copies = r.copies('not-loaded')
    failures = []
    check(failures, (r.dir / 'touched').exists(), 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(copies) == 1, '%d not-loaded copies' % len(copies))
    check(failures, copies and copies[0].read_bytes() == old,
          'the copy is not the old save')
    check(failures, r.srm.read_bytes() == new, '.srm not written')
    return r, failures


def lane_explicit_save_copies(args, n):
    """The network command's SAVE_FILES on a save that owes a copy (it
    did not read at load): the copy, then the write, neither synced
    (the close writes those bytes again, synced). No autosave worker
    runs."""
    r = Run(args.run_dir, 'explicit_save_copies-%d' % n)
    old, new = pattern(91), pattern(92)
    r.srm.write_bytes(old)
    os.chmod(r.srm, 0)
    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=92,
                SAVE_E2E_FRAME_MS=10)
    trace = r.dir / 'strace.log'
    prefix = ['strace', '-f', '-qq', '-y', '-ttt', '-o', str(trace),
              '-e', 'trace=fsync,fdatasync']
    r.start(args, cfg, 600, env, prefix=prefix)
    touched = r.wait_for(r.dir / 'touched')
    os.chmod(r.srm, 0o644)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    deadline = time.time() + 20
    while r.srm.read_bytes() != new and r.proc.poll() is None \
            and time.time() < deadline:
        sock.sendto(b'SAVE_FILES', ('127.0.0.1', port))
        time.sleep(0.5)
    written = time.time()
    sock.close()
    rc = r.wait(60)
    copies = r.copies('unreadable')
    syncs = [l for l in trace.read_text(errors='replace').splitlines()
             if str(r.saves) in l and float(l.split()[1]) < written]
    failures = []
    check(failures, touched, 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(copies) == 1, '%d unreadable copies' % len(copies))
    check(failures, copies and copies[0].read_bytes() == old,
          'the copy is not the old save')
    check(failures, r.srm.read_bytes() == new, '.srm not written')
    check(failures, not syncs, '%d syncs under saves/: %s' % (len(syncs),
                                                             syncs[:2]))
    return r, failures


def lane_explicit_save_copy_fails(args, n):
    """The network command's SAVE_FILES when the copy the save owes
    can't be made (a file where the backups folder goes): the image
    goes to a recovery file and the reply says so.  A core with no
    save RAM gets the reply that nothing was saved."""
    r = Run(args.run_dir, 'explicit_save_copy_fails-%d' % n)
    old = pattern(91)
    r.srm.write_bytes(old)
    (r.saves / 'backups').write_bytes(b'x')
    rec = r.dir / 'config' / 'recovery'
    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    # Not loaded: the core reports its save RAM from frame 5 on.
    r.start(args, cfg, 20000, r.env(SAVE_E2E_LATE=5, SAVE_E2E_TOUCH_FRAME=30,
                                    SAVE_E2E_SEED=92, SAVE_E2E_FRAME_MS=10))
    failures = []
    c = Commands(r, port)
    check(failures, c.ready(), 'run 0: no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'run 0: no touch')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == "SAVE_FILES ERROR couldn't back up a save "
          "file; progress kept in a recovery file",
          'run 0: SAVE_FILES reply %r' % reply)
    recs = r.copies('unsaved', rec)
    check(failures, len(recs) == 1 and recs[0].read_bytes() == pattern(92),
          'run 0: the image is not in one recovery file: %s' % recs)
    check(failures, r.srm.read_bytes() == old, 'run 0: .srm changed')
    rc = c.quit()
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)

    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    r.start(args, cfg, 20000, r.env(SAVE_E2E_SRAM=0, SAVE_E2E_FRAME_MS=10))
    c = Commands(r, port)
    check(failures, c.ready(), 'run 1: no network commands')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == 'SAVE_FILES ERROR nothing to save: no content '
          'is loaded, or the core has no save for RetroArch to write',
          'run 1: SAVE_FILES reply %r' % reply)
    rc = c.quit()
    check(failures, rc == 0, 'run 1: retroarch exit %s' % rc)
    return r, failures


def lane_explicit_save_blob_absent_rtc(args, n):
    """Explicit SAVE_FILES with autosave off on a dirty single BLOB
    claiming SAVE_RAM only (RTC unclaimed and absent) replies OK and
    writes the exact primary before unload. A real BLOB save failure
    still replies in-memory, and a legacy SRAM-only core with absent
    RTC also replies OK."""
    r = Run(args.run_dir, 'explicit_save_blob_absent_rtc-%d' % n)
    failures = []
    blob_path = r.saves / 'game.blob'
    rtc_path = r.saves / 'game.rtc'

    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    r.start(args, cfg, 20000, r.env(SAVE_E2E_SRAM=0, SAVE_E2E_BLOB=80,
                                    SAVE_E2E_TOUCH_FRAME=10, SAVE_E2E_SEED=92,
                                    SAVE_E2E_FRAME_MS=10))
    c = Commands(r, port)
    check(failures, c.ready(), 'run 0: no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'run 0: no touch')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == 'OK', 'run 0: SAVE_FILES reply %r' % reply)
    check(failures, blob_path.exists()
          and blob_path.read_bytes() == pattern(92, 80),
          'run 0: blob primary missing or wrong before unload')
    check(failures, not rtc_path.exists(), 'run 0: unexpected .rtc file')
    rc = c.quit()
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)

    if blob_path.exists():
        blob_path.unlink()
    if (r.dir / 'touched').exists():
        (r.dir / 'touched').unlink()
    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    r.start(args, cfg, 20000, r.env(SAVE_E2E_SRAM=0, SAVE_E2E_BLOB=80,
                                    SAVE_E2E_BLOB_FAIL=1,
                                    SAVE_E2E_TOUCH_FRAME=10, SAVE_E2E_SEED=93,
                                    SAVE_E2E_FRAME_MS=10))
    c = Commands(r, port)
    check(failures, c.ready(), 'run 1: no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'run 1: no touch')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == "SAVE_FILES ERROR couldn't save a save "
          "file; progress kept in memory only",
          'run 1: SAVE_FILES reply %r' % reply)
    check(failures, not blob_path.exists(),
          'run 1: failed BLOB wrote primary')
    rc = c.quit()
    check(failures, rc == 0, 'run 1: retroarch exit %s' % rc)

    if (r.dir / 'touched').exists():
        (r.dir / 'touched').unlink()
    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    r.start(args, cfg, 20000, r.env(SAVE_E2E_SRAM=128,
                                    SAVE_E2E_TOUCH_FRAME=10, SAVE_E2E_SEED=94,
                                    SAVE_E2E_FRAME_MS=10))
    c = Commands(r, port)
    check(failures, c.ready(), 'run 2: no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'run 2: no touch')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == 'OK', 'run 2: SAVE_FILES reply %r' % reply)
    check(failures, r.srm.exists()
          and r.srm.read_bytes() == pattern(94, 128),
          'run 2: .srm missing or wrong before unload')
    check(failures, not rtc_path.exists(), 'run 2: unexpected .rtc file')
    rc = c.quit()
    check(failures, rc == 0, 'run 2: retroarch exit %s' % rc)
    return r, failures


def lane_explicit_save_hold_fails(args, n):
    """The network command's SAVE_FILES when neither the copy the save
    owes nor a recovery file can be made (files where their folders
    go): the reply says the progress is only in memory, and the close
    still recovers it once a recovery folder can be used."""
    r = Run(args.run_dir, 'explicit_save_hold_fails-%d' % n)
    old = pattern(93)
    r.srm.write_bytes(old)
    (r.saves / 'backups').write_bytes(b'x')
    rec = r.dir / 'config' / 'recovery'
    rec.write_bytes(b'x')
    away = r.dir / ('appdata' if WINDOWS else 'xdg-config/retroarch')
    away.mkdir(parents=True, exist_ok=True)
    (away / 'recovery').write_bytes(b'x')
    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    # Not loaded: the core reports its save RAM from frame 5 on.
    r.start(args, cfg, 20000, r.env(SAVE_E2E_LATE=5, SAVE_E2E_TOUCH_FRAME=30,
                                    SAVE_E2E_SEED=94, SAVE_E2E_FRAME_MS=10))
    failures = []
    c = Commands(r, port)
    check(failures, c.ready(), 'no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'no touch')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == "SAVE_FILES ERROR couldn't save a save "
          "file; progress kept in memory only",
          'SAVE_FILES reply %r' % reply)
    check(failures, r.srm.read_bytes() == old, '.srm changed')
    rec.unlink()
    rc = c.quit()
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    recs = r.copies('unsaved', rec)
    check(failures, len(recs) == 1 and recs[0].read_bytes() == pattern(94),
          'the close did not recover the memory: %s' % recs)
    check(failures, r.srm.read_bytes() == old, '.srm changed at the close')
    return r, failures


def lane_explicit_save_held_and_memory(args, n):
    """One SAVE_FILES that leaves the .rtc's image in its recovery file
    and the .srm's only in memory (a folder where its recovery file was):
    the reply names both."""
    r = Run(args.run_dir, 'explicit_save_held_and_memory-%d' % n)
    old, rtc_old = pattern(95), pattern(96, 64)
    rtc = r.saves / 'game.rtc'
    r.srm.write_bytes(old)
    rtc.write_bytes(rtc_old)
    (r.saves / 'backups').write_bytes(b'x')
    rec = r.dir / 'config' / 'recovery'
    port = free_port()
    cfg = r.config(autosave_interval='0', network_cmd_enable='true',
                   network_cmd_port=str(port))
    # Not loaded: the core reports its memory from frame 5 on.
    r.start(args, cfg, 20000, r.env(SAVE_E2E_LATE=5, SAVE_E2E_TOUCH_FRAME=30,
                                    SAVE_E2E_SEED=97, SAVE_E2E_RTC=64,
                                    SAVE_E2E_FRAME_MS=10))
    failures = []
    c = Commands(r, port)
    check(failures, c.ready(), 'no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'no touch')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == "SAVE_FILES ERROR couldn't back up a save "
          "file; progress kept in a recovery file",
          'first SAVE_FILES reply %r' % reply)
    held = r.copies('unsaved', rec)
    check(failures, len(held) == 1, 'the .srm not held: %s' % held)
    if held:
        held[0].unlink()
        held[0].mkdir()
        (held[0] / 'x').write_bytes(b'x')
    reply = c.ask(b'SAVE_FILES').strip()
    check(failures, reply == "SAVE_FILES ERROR couldn't save the save "
          "files; progress kept in a recovery file and in memory",
          'second SAVE_FILES reply %r' % reply)
    check(failures, r.srm.read_bytes() == old, '.srm changed')
    check(failures, rtc.read_bytes() == rtc_old, '.rtc changed')
    if held:
        (held[0] / 'x').unlink()
        held[0].rmdir()
    rc = c.quit()
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    return r, failures


def lane_cut_copy_old_core(args, n):
    """A save longer than the core's memory (an old core's partial
    load) is copied before the first shorter write over it."""
    r = Run(args.run_dir, 'cut_copy_old_core-%d' % n)
    old, new = pattern(61), pattern(62, 2048)
    r.srm.write_bytes(old)
    cfg = r.config()
    env = r.env(SAVE_E2E_SRAM=2048, SAVE_E2E_TOUCH_FRAME=30,
                SAVE_E2E_SEED=62, SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 300, env)
    rc = r.wait(60)
    copies = r.copies('cut')
    failures = []
    check(failures, (r.dir / 'touched').exists(), 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(copies) == 1, '%d cut copies' % len(copies))
    check(failures, copies and copies[0].read_bytes() == old,
          'the copy is not the old save')
    check(failures, r.srm.read_bytes() == new, '.srm not written')
    return r, failures


def lane_state_load_copy(args, n):
    """Hotkey state loads (the network command) of an older
    state.  The autosave rests 60 s, so only the flush before each load
    writes the progress; the next write backs it up, once per load."""
    r = Run(args.run_dir, 'state_load_copy-%d' % n)
    port = free_port()
    cfg = r.config(autosave_interval='60', network_cmd_enable='true',
                   network_cmd_port=str(port),
                   sort_savestates_enable='false',
                   sort_savestates_by_content_enable='false')
    env = r.env(SAVE_E2E_TOUCHES='30:61,300:62,700:63',
                SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 1200, env)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    failures = []
    state = r.dir / 'states' / 'game.state'
    mark = r.dir / 'touched'
    check(failures, r.wait_for(Path('%s-61' % mark)), 'no first touch')
    sock.sendto(b'SAVE_STATE', ('127.0.0.1', port))
    check(failures, r.wait_for(state, 10)
          and not Path('%s-62' % mark).exists(),
          'state not saved before the second touch')
    for seed in (62, 63):
        check(failures, r.wait_for(Path('%s-%d' % (mark, seed))),
              'no touch %d' % seed)
        sock.sendto(b'LOAD_STATE', ('127.0.0.1', port))
        time.sleep(1.0)
    sock.close()
    rc = r.wait(60)
    copies = r.copies('before-state-load')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, len(copies) == 2,
          '%d before-state-load copies' % len(copies))
    check(failures, [c.read_bytes() for c in copies]
          == [pattern(62), pattern(63)],
          'the copies are not the progress before each load')
    check(failures, r.srm.read_bytes() == pattern(61),
          '.srm is not the loaded state')
    return r, failures

def copy_holding(r, image):
    """The before-state-load copy of game.srm holding @image, or None."""
    for c in r.copies('before-state-load'):
        try:
            if c.read_bytes() == image:
                return c
        except OSError:
            pass
    return None


def copy_stamp(copy):
    """A copy's time, as its name has it: local, in whole seconds."""
    return copy.name.split(' - ')[1]


def half_minute(copy):
    """Thin Over Time's bucket of a copy under an hour old: its half
    minute."""
    stamp = copy_stamp(copy)
    return stamp[:-2] + str(int(stamp[-2:]) // 30)


def lane_retention_setting(args, n):
    """Save Backup Retention over four state loads, each backed up as in
    state_load_copy.  Each touch comes once the copy of the load before
    it is made and the clock has passed that copy's second: the worker
    then holds no image of an earlier load, and no two copies share a
    second, which would stop Thin Over Time.  The session's first
    before-state-load copy is held in every mode."""
    failures = []
    seeds = (62, 63, 64, 65)
    touches = ','.join('30:%d' % s for s in seeds)
    passes = (('default', {}),
              ('keep everything', {'save_backup_retention': '0'}),
              ('keep newest 2', {'save_backup_retention': '1',
                                 'save_backup_retention_keep': '2'}))
    for name, extra in passes:
        r = Run(args.run_dir, 'retention_setting-%d-%s'
                % (n, name.replace(' ', '_')))
        port = free_port()
        cfg = r.config(autosave_interval='60', network_cmd_enable='true',
                       network_cmd_port=str(port),
                       sort_savestates_enable='false',
                       sort_savestates_by_content_enable='false', **extra)
        go = r.dir / 'go'
        Path('%s-61' % go).write_bytes(b'')
        env = r.env(SAVE_E2E_TOUCHES='30:61,' + touches,
                    SAVE_E2E_TOUCH_GO=go, SAVE_E2E_FRAME_MS=10)
        # Ended by QUIT; the frames are a watchdog.
        r.start(args, cfg, 6000, env)
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        state = r.dir / 'states' / 'game.state'
        mark = r.dir / 'touched'
        check(failures, r.wait_for(Path('%s-61' % mark)),
              '%s: no first touch' % name)
        sock.sendto(b'SAVE_STATE', ('127.0.0.1', port))
        check(failures, r.wait_for(state), '%s: state not saved' % name)
        made = {}
        for seed in seeds:
            Path('%s-%d' % (go, seed)).write_bytes(b'')
            check(failures, r.wait_for(Path('%s-%d' % (mark, seed))),
                  '%s: no touch %d' % (name, seed))
            sock.sendto(b'LOAD_STATE', ('127.0.0.1', port))
            image = pattern(seed)
            if not r.wait_until(lambda: copy_holding(r, image)):
                failures.append('%s: no copy of %d' % (name, seed))
                break
            made[seed] = copy_holding(r, image)
            stamp = copy_stamp(made[seed])
            r.wait_until(lambda: time.strftime('%Y-%m-%d %H-%M-%S') > stamp)
        sock.sendto(b'QUIT', ('127.0.0.1', port))
        sock.close()
        rc = r.wait(60)
        check(failures, rc == 0, '%s: retroarch exit %s' % (name, rc))
        check(failures, not r.copies('unsaved'),
              '%s: a recovery file' % name)
        if len(made) < len(seeds):
            continue
        if name == 'default':
            # Thin Over Time keeps each half minute's oldest and newest;
            # the held copy is outside it.
            kept = [s for s in seeds if s != 64
                    or half_minute(made[63]) != half_minute(made[65])]
        elif name == 'keep everything':
            kept = list(seeds)
        else:
            kept = [seeds[0]] + list(seeds[-2:])
        got = [c.read_bytes() for c in r.copies('before-state-load')]
        check(failures, got == [pattern(s) for s in kept],
              '%s: %d copies, not those of %s' % (name, len(got), kept))
    return r, failures


def lane_flush_points(args, n):
    """Pausing and opening the menu write a changed save at once
    (the autosave rests 60 s); pausing again unchanged writes nothing.
    Each write is a rename, so a new inode counts one.  Network commands
    are not read while the menu is open, so the menu comes last."""
    r = Run(args.run_dir, 'flush_points-%d' % n)
    port = free_port()
    cfg = r.config(autosave_interval='60', network_cmd_enable='true',
                   network_cmd_port=str(port))
    env = r.env(SAVE_E2E_TOUCHES='30:81,300:82', SAVE_E2E_FRAME_MS=10)
    # Ended by kill: the close's own write must not come first.
    r.start(args, cfg, 20000, env)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    failures = []
    mark = r.dir / 'touched'

    def send(cmd, settle=0.0):
        sock.sendto(cmd, ('127.0.0.1', port))
        time.sleep(settle)

    def written(image, timeout=10):
        deadline = time.time() + timeout
        while time.time() < deadline and r.proc.poll() is None:
            if r.srm.exists() and r.srm.read_bytes() == image:
                return True
            time.sleep(0.02)
        return False

    def inode():
        return r.srm.stat().st_ino if r.srm.exists() else None

    check(failures, r.wait_for(Path('%s-81' % mark)), 'no first touch')
    send(b'PAUSE_TOGGLE')
    check(failures, written(pattern(81)), 'pause: the changed save not written')
    send(b'PAUSE_TOGGLE', 0.5)
    before = inode()
    send(b'PAUSE_TOGGLE', 1.0)
    check(failures, inode() == before, 'pause: an unchanged save written')
    send(b'PAUSE_TOGGLE')
    check(failures, r.wait_for(Path('%s-82' % mark)), 'no second touch')
    send(b'MENU_TOGGLE')
    check(failures, written(pattern(82)),
          'menu open: the changed save not written')
    sock.close()
    r.kill()
    r.drain.join()
    return r, failures


def lane_changed_elsewhere(args, n):
    """A second RetroArch writes the save while the first runs.
    The first's worker backs up the second's save before its next
    write; its own writes never do.  Touch 74 comes once the second has
    closed, and the first quits once its worker wrote it."""
    r = Run(args.run_dir, 'changed_elsewhere-%d' % n)
    other = Run(r.dir, 'other')
    # The same content: at another path the save is another game's.
    other.content = r.content
    port = free_port()
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port))
    cfg2 = other.config(savefile_directory=r.saves, autosave_interval='0')
    go = r.dir / 'go'
    for seed in (71, 72):
        Path('%s-%d' % (go, seed)).write_bytes(b'')
    # Ended by QUIT; the frames are a watchdog.
    r.start(args, cfg, 6000, r.env(SAVE_E2E_TOUCHES='30:71,150:72,150:74',
                                   SAVE_E2E_TOUCH_GO=go,
                                   SAVE_E2E_FRAME_MS=10))
    failures = []
    mark = r.dir / 'touched'
    check(failures, r.wait_for(Path('%s-72' % mark)), 'no touch 72')
    # The worker writes the save's record after the save: the other,
    # loading the save without it, would owe a core-changed copy.
    rec = r.saves / 'backups' / 'records' / 'game.srm.json'
    check(failures, r.wait_until(lambda: rec.exists() and r.srm.exists()
                                 and r.srm.read_bytes() == pattern(72)),
          'no save and record before the other started')
    other.start(args, cfg2, 100, other.env(SAVE_E2E_TOUCHES='30:73',
                                           SAVE_E2E_FRAME_MS=10))
    rc2 = other.wait(60)
    check(failures, r.srm.read_bytes() == pattern(73),
          "the other's save not written")
    check(failures, not Path('%s-74' % mark).exists(),
          'touch 74 came before the other wrote')
    Path('%s-74' % go).write_bytes(b'')
    check(failures, r.wait_until(lambda: r.srm.read_bytes() == pattern(74)),
          'touch 74 not written')
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.sendto(b'QUIT', ('127.0.0.1', port))
    sock.close()
    rc = r.wait(60)
    copies = r.copies('changed-elsewhere')
    log = r.log.read_text(errors='replace')
    check(failures, rc == 0 and rc2 == 0, 'exits %s %s' % (rc, rc2))
    check(failures, len(copies) == 1,
          '%d changed-elsewhere copies' % len(copies))
    check(failures, copies and copies[0].read_bytes() == pattern(73),
          "the copy is not the other's save")
    backups = r.saves / 'backups'
    extra = sorted(p.name for p in backups.iterdir()
                   if p not in copies and p.name != 'records') \
        if backups.is_dir() else []
    check(failures, not extra, 'other copies or recovery files %s' % extra)
    check(failures, r.srm.read_bytes() == pattern(74), '.srm not written')
    # The worker's notice is on screen only.
    told = ('%s changed outside RetroArch; that version is in Save Backups.'
            ' ("%s" -> "%s")' % (r.srm.name, r.srm,
                                 copies[0].parent if copies else backups))
    check(failures, log.count(told) == 0, 'changed-elsewhere log lines')
    check(failures, 'changed outside RetroArch' not in
          other.log.read_text(errors='replace'), 'the other told')
    return r, failures


def lane_recovery_announced(args, n):
    """A recovery file newer than the save is announced at load; after
    the game wrote its save it is not."""
    r = Run(args.run_dir, 'recovery_announced-%d' % n)
    r.srm.write_bytes(pattern(71))
    rec = r.saves / 'backups' / 'game - 2026-01-01 00-00-00 - save_e2e - unsaved.srm'
    rec.parent.mkdir()
    rec.write_bytes(pattern(72))
    old = time.time() - 120
    os.utime(r.srm, (old, old))
    cfg = r.config()
    notice = ('Unsaved progress for %s is in Save Backups. ("%s" -> "%s")'
              % (r.srm.name, r.srm, rec.parent))
    failures = []
    for i, seed in enumerate((73, 74)):
        env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=seed,
                    SAVE_E2E_FRAME_MS=10)
        r.start(args, cfg, 100, env)
        rc = r.wait(60)
        log = r.log.read_text(errors='replace')
        check(failures, rc == 0, 'run %d: retroarch exit %s' % (i, rc))
        check(failures, log.count(notice) == (1, 0)[i],
              'run %d: %d notices' % (i, log.count(notice)))
        check(failures, r.srm.read_bytes() == pattern(seed),
              'run %d: the save was not written' % i)
    return r, failures


def lane_recovery_announced_after_write(args, n):
    """A state load's flush, the copy a longer save owes blocked by a
    file named backups, goes to a recovery file; the session then writes
    the save.  The next load announces the file all the same, and its
    own write resolves it."""
    r = Run(args.run_dir, 'recovery_announced_after_write-%d' % n)
    port = free_port()
    r.srm.write_bytes(pattern(100))
    blocker = r.saves / 'backups'
    blocker.write_bytes(b'x')
    cfg = r.config(autosave_interval='60', network_cmd_enable='true',
                   network_cmd_port=str(port),
                   sort_savestates_enable='false',
                   sort_savestates_by_content_enable='false')
    # The worker writes the loaded image right after the recovery file,
    # so the recovery file's write is held until the blocker is gone.
    held, release = r.dir / 'held', r.dir / 'release'
    env = r.env(SAVE_E2E_SRAM=2048,
                SAVE_E2E_TOUCHES='30:101,300:102,700:103',
                SAVE_E2E_FRAME_MS=10, LD_PRELOAD=args.shim,
                SAVE_E2E_STALL=r.dir / 'config' / 'recovery',
                SAVE_E2E_STALL_MARK=held, SAVE_E2E_STALL_RELEASE=release)
    failures = []
    r.start(args, cfg, 1200, env)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    state = r.dir / 'states' / 'game.state'
    mark = r.dir / 'touched'
    check(failures, r.wait_for(Path('%s-101' % mark)), 'no first touch')
    sock.sendto(b'SAVE_STATE', ('127.0.0.1', port))
    check(failures, r.wait_for(state, 10)
          and not Path('%s-102' % mark).exists(),
          'state not saved before the second touch')
    check(failures, r.wait_for(Path('%s-102' % mark)), 'no second touch')
    sock.sendto(b'LOAD_STATE', ('127.0.0.1', port))
    sock.close()
    check(failures, r.wait_for(held, 10), 'the recovery file was not held')
    check(failures, not Path('%s-103' % mark).exists(),
          'touch 103 came before the recovery file')
    blocker.unlink()
    release.write_bytes(b'')
    rc = r.wait(60)
    recs = sorted(r.dir.rglob('game - * - unsaved.srm'))
    notice = 'Unsaved progress for %s is in Save Backups. ("%s" -> "%s")' % (
        r.srm.name, r.srm, recs[0].parent if recs else '(no recovery file)')
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)
    check(failures, len(recs) == 1
          and recs[0].read_bytes() == pattern(102, 2048),
          'run 0: recovery files %s' % [str(p) for p in recs])
    check(failures, r.srm.read_bytes() == pattern(103, 2048),
          'run 0: the save was not written after the recovery file')
    cfg = r.config()
    # Run 1 writes at least 3 s after run 0's close, past the 2 s the
    # close moved the recovery file ahead of the save.
    for i, (seed, touch, frames) in enumerate(((104, 300, 400),
                                               (105, 30, 100)), 1):
        env = r.env(SAVE_E2E_SRAM=2048, SAVE_E2E_TOUCH_FRAME=touch,
                    SAVE_E2E_SEED=seed, SAVE_E2E_FRAME_MS=10)
        r.start(args, cfg, frames, env)
        rc = r.wait(60)
        log = r.log.read_text(errors='replace')
        check(failures, rc == 0, 'run %d: retroarch exit %s' % (i, rc))
        check(failures, log.count(notice) == (1, 0)[i - 1],
              'run %d: %d notices' % (i, log.count(notice)))
        check(failures, r.srm.read_bytes() == pattern(seed, 2048),
              'run %d: the save was not written' % i)
    return r, failures


def lane_nosave_netplay_disconnect(args, n):
    """--sram-mode load-nosave: a netplay host stopped in the game (the
    hotkey's network command) starts no autosave, so a later change in
    save RAM never reaches the save."""
    r = Run(args.run_dir, 'nosave_netplay_disconnect-%d' % n)
    old = pattern(101)
    r.srm.write_bytes(old)
    then = time.time() - 120
    os.utime(r.srm, (then, then))
    mtime = r.srm.stat().st_mtime_ns
    port, host_port = free_port(), free_port(socket.SOCK_STREAM)
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                   netplay_public_announce='false',
                   netplay_use_mitm_server='false',
                   netplay_nat_traversal='false',
                   core_info_savestate_bypass='true')
    # Frame 30's touch writes the bytes already there: a mark only.
    env = r.env(SAVE_E2E_TOUCHES='30:101,500:102', SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 800, env, extra=('--sram-mode', 'load-nosave',
                                        '--host', '--port', str(host_port)))
    failures = []
    mark = r.dir / 'touched'
    check(failures, r.wait_for(Path('%s-101' % mark)), 'no first touch')
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.sendto(b'NETPLAY_HOST_TOGGLE', ('127.0.0.1', port))
    sock.close()
    # Stopped once the host's port refuses a connection (Windows takes
    # about a second to refuse).
    stopped = False
    deadline = time.time() + 10
    while not stopped and r.proc.poll() is None and time.time() < deadline:
        time.sleep(0.5)
        try:
            socket.create_connection(('127.0.0.1', host_port), 3).close()
        except ConnectionRefusedError:
            stopped = True
        except OSError:
            pass
    check(failures, stopped and not Path('%s-102' % mark).exists(),
          'the host did not stop before the second touch')
    touched = r.wait_for(Path('%s-102' % mark))
    rc = r.wait(60)
    log = r.log.read_text(errors='replace')
    check(failures, 'You have joined as player 1' in log, 'never hosted')
    check(failures, touched, 'no second touch')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, r.srm.read_bytes() == old, '.srm bytes changed')
    check(failures, r.srm.stat().st_mtime_ns == mtime, '.srm mtime changed')
    check(failures, not r.temps(), 'temporaries left: %s' % r.temps())
    return r, failures


def lane_windows_locked_close(args, n):
    """Windows: a .srm held open without FILE_SHARE_DELETE at
    close keeps its bytes; the image goes to one recovery file."""
    r = Run(args.run_dir, 'windows_locked_close-%d' % n)
    old, new = pattern(61), pattern(62)
    r.srm.write_bytes(old)
    # A Windows build may not log to a pipe; it logs to logs/ too.
    cfg = r.config(log_to_file='true', log_to_file_timestamp='false')
    env = r.env(SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=62,
                SAVE_E2E_FRAME_MS=10)
    # Python opens files sharing read and write, not delete.
    held = open(r.srm, 'rb')
    try:
        r.start(args, cfg, 300, env)
        rc = r.wait(120)
    finally:
        held.close()
    logs = [r.log] + sorted((r.dir / 'logs').glob('*.log'))
    log = max((p.read_text(errors='replace') for p in logs if p.exists()),
              key=lambda t: t.count("Couldn't save"))
    recs = r.copies('unsaved')
    notices = [l for l in log.splitlines() if "Couldn't save" in l
               and 'your progress is in Save Backups. ("%s" -> "%s")'
               % (r.srm, r.saves / 'backups') in l]
    failures = []
    check(failures, (r.dir / 'touched').exists(), 'core never touched save RAM')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, r.srm.read_bytes() == old, '.srm changed')
    check(failures, len(recs) == 1, '%d recovery files' % len(recs))
    check(failures, recs and recs[0].read_bytes() == new,
          'the recovery file is not the image')
    check(failures, len(notices) == 1, '%d recovery notices' % len(notices))
    return r, failures


def lane_config_keeps_folder(args, n):
    """A save or state folder missing at launch stays in the
    config saved on exit, and "default" stays "default"."""
    r = Run(args.run_dir, 'config_keeps_folder-%d' % n)
    gone = r.dir / 'gone'
    failures = []
    for saves, states in ((gone / 'saves', gone / 'states'),
                          ('default', 'default')):
        cfg = r.config(savefile_directory=saves, savestate_directory=states,
                       config_save_on_exit='true')
        r.start(args, cfg, 30, r.env())
        rc = r.wait(60)
        check(failures, rc == 0, 'retroarch exit %s' % rc)
        for key, want in (('savefile_directory', saves),
                          ('savestate_directory', states)):
            got = cfg_path(r, cfg, key, args)
            check(failures, got == str(want), '%s is %s' % (key, got))
    check(failures, not gone.exists(), 'made %s' % gone)
    return r, failures


def lane_folder_check_each_load(args, n, override=False):
    """A save folder whose parent is missing at load: the default
    folder for that session, one notice, a note in save_folders.json,
    nothing made under the missing parent, and the config keeps the
    folder. Only the folder missing: made again and used."""
    r = Run(args.run_dir, '%s-%d' % ('folder_check_override' if override
                                     else 'folder_check_each_load', n))
    failures = []
    gone = r.dir / 'gone'
    if override:
        game_cfg = r.dir / 'config' / 'save_e2e' / 'game.cfg'
        game_cfg.parent.mkdir()
        game_cfg.write_text('video_smooth = "true"\n')
    cfg = r.config(savefile_directory=gone / 'saves',
                   config_save_on_exit='true')
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    default = r.dir / 'xdg-config' / 'retroarch' / 'saves'
    check(failures, (default / 'game.srm').is_file(), 'no save in default')
    log = r.log.read_text(errors='replace')
    if override:
        check(failures, 'Game-specific overrides found' in log,
              'override not loaded')
    check(failures, log.count('not found; saving to') == 1,
          '%d fallback notices' % log.count('not found; saving to'))
    check(failures, 'Save folder %s not found; saving to %s for'
          % (gone / 'saves', default) in log, 'notice names other folders')
    folders = r.dir / 'config' / 'save_folders.json'
    text = folders.read_text() if folders.is_file() else ''
    check(failures, '"configured": "%s"' % (gone / 'saves') in text,
          'no fallback note')
    check(failures, not gone.exists(), 'made %s' % gone)
    check(failures, cfg_path(r, cfg, 'savefile_directory', args)
          == str(gone / 'saves'), 'config lost the folder')

    gone.mkdir()
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, (gone / 'saves' / 'game.srm').is_file(),
          'folder not made again')
    log = r.log.read_text(errors='replace')
    check(failures, 'not found;' not in log, 'notice with the folder there')
    return r, failures


class Commands:
    """Network commands to a run, each confirmed by its reply or a
    GET_STATUS, so a check after one never runs before it was read."""

    def __init__(self, r, port):
        self.r, self.port = r, port
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(1)

    def ready(self, timeout=30):
        """Commands are read: one sent before is lost."""
        deadline = time.time() + timeout
        while time.time() < deadline and self.r.proc.poll() is None:
            try:
                if self.ask(b'GET_STATUS').startswith('GET_STATUS'):
                    return True
            except ConnectionResetError:
                # Windows: the port is not open yet
                time.sleep(0.05)
        return False

    def send(self, cmd):
        self.sock.sendto(cmd, ('127.0.0.1', self.port))

    def ask(self, cmd):
        """@cmd's reply, past any left by an ask that timed out."""
        self.send(cmd)
        head = cmd.split()[0].decode()
        try:
            while True:
                reply = self.sock.recv(4096).decode(errors='replace')
                if reply.startswith(head) or (head != 'GET_STATUS'
                        and reply.strip() == 'OK'):
                    return reply
        except socket.timeout:
            return ''

    def paused(self, want, timeout=10):
        """PAUSE_TOGGLE until GET_STATUS says @want (paused or not).  A
        toggle read in the frame after the last one is a held key, not a
        press: one that five later replies show not taken is sent again."""
        status = 'GET_STATUS PAUSED' if want else 'GET_STATUS PLAYING'
        deadline = time.time() + timeout
        while time.time() < deadline and self.r.proc.poll() is None:
            self.sock.setblocking(False)
            try:
                while self.sock.recv(4096):
                    pass
            except OSError:
                pass
            self.sock.settimeout(1)
            self.send(b'PAUSE_TOGGLE')
            untaken = 0
            while (untaken < 5 and time.time() < deadline
                   and self.r.proc.poll() is None):
                reply = self.ask(b'GET_STATUS')
                if reply.startswith(status):
                    return True
                untaken += bool(reply)
                time.sleep(0.02)
        return False

    def quit(self, timeout=60):
        self.send(b'QUIT')
        rc = self.r.wait(timeout)
        self.sock.close()
        return rc


def traced_kill(r):
    """Kill what strace runs under a run, then strace: ours alone."""
    if r.proc.poll() is None:
        try:
            kids = Path('/proc/%d/task/%d/children' % (r.proc.pid, r.proc.pid))
            for pid in kids.read_text().split():
                os.kill(int(pid), signal.SIGKILL)
        except OSError:
            pass
    r.kill()


def folder_off_run(r, port=None):
    """Saving off: the save folder's parent missing, the default's parent
    a file, so nothing stands in."""
    (r.dir / 'xdg-config' / 'retroarch').write_text('')
    extra = {}
    if port:
        extra = dict(network_cmd_enable='true', network_cmd_port=str(port))
    return r.config(savefile_directory=r.dir / 'gone' / 'saves', **extra)


def lane_folder_off_unchanged(args, n):
    """Saving off and save RAM as the core made it at its first
    frame: neither a pause nor the close keeps a recovery file, the
    network SAVE_FILES says so, and the next load with the folder back
    announces nothing."""
    r = Run(args.run_dir, 'folder_off_unchanged-%d' % n)
    failures = []
    gone = r.dir / 'gone'
    port = free_port()
    cfg = folder_off_run(r, port)
    # The core fills save RAM in its first frame.
    r.start(args, cfg, 20000, r.env(SAVE_E2E_TOUCH_FRAME=0,
                                    SAVE_E2E_SEED=95, SAVE_E2E_FRAME_MS=10))
    c = Commands(r, port)
    check(failures, c.ready(), 'run 0: no network commands')
    check(failures, r.wait_for(r.dir / 'touched'), 'run 0: no touch')
    check(failures, c.paused(True), 'run 0: not paused')
    check(failures, c.paused(False), 'run 0: not unpaused')
    reply = c.ask(b'SAVE_FILES')
    check(failures, reply.strip()
          == 'SAVE_FILES ERROR saving is off for this session',
          'run 0: SAVE_FILES reply %r' % reply)
    rc = c.quit()
    if rc is None:
        traced_kill(r)
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)
    log = r.log.read_text(errors='replace')
    check(failures, 'saving is off for this session' in log,
          'run 0: saving was not off')
    recs = sorted(r.dir.rglob('game - * - unsaved.srm'))
    check(failures, not recs, 'run 0: recovery files %s' % recs)
    check(failures, 'Unsaved progress' not in log, 'run 0: logged one')
    check(failures, not gone.exists(), 'run 0: made %s' % gone)

    (gone / 'saves').mkdir(parents=True)
    r.start(args, cfg, 60, r.env())
    rc = r.wait(60)
    check(failures, rc == 0, 'run 1: retroarch exit %s' % rc)
    log = r.log.read_text(errors='replace')
    check(failures, 'Unsaved progress' not in log, 'run 1: announced one')
    return r, failures


def lane_folder_off_recovers(args, n):
    """Saving off: a pause puts a changed save RAM in a recovery file
    in the config folder; pauses with it unchanged neither write, re-date,
    sync nor log again, and the network SAVE_FILES says where it went; the
    close does the same; nothing is made under the missing parent.  With
    the folder back, the next load announces it, and the save that load's
    session writes resolves it."""
    r = Run(args.run_dir, 'folder_off_recovers-%d' % n)
    failures = []
    gone = r.dir / 'gone'
    rec_dir = r.dir / 'config' / 'recovery'
    port = free_port()
    cfg = folder_off_run(r, port)
    trace = r.dir / 'strace.log'
    prefix = ['strace', '-f', '-qq', '-ttt', '-y', '-o', str(trace), '-e',
              'trace=fsync,fdatasync,utimensat,utimes']
    r.start(args, cfg, 20000, r.env(SAVE_E2E_TOUCHES='30:90',
                                    SAVE_E2E_FRAME_MS=10), prefix=prefix)
    c = Commands(r, port)
    check(failures, c.ready(), 'run 0: no network commands')
    check(failures, r.wait_for(Path('%s-90' % (r.dir / 'touched'))),
          'run 0: no touch')
    check(failures, c.paused(True), 'run 0: not paused')
    deadline = time.time() + 10
    while not r.copies('unsaved', rec_dir) and time.time() < deadline:
        time.sleep(0.02)
    recs = r.copies('unsaved', rec_dir)
    before = recs[0].stat() if recs else None
    since = time.time()
    for want in (False, True, False, True):
        check(failures, c.paused(want), 'run 0: pause toggle not read')
    reply = c.ask(b'SAVE_FILES')
    check(failures, reply.startswith('SAVE_FILES ERROR saving is off for '
                                     'this session; progress kept in a '
                                     'recovery file'),
          'run 0: SAVE_FILES reply %r' % reply)
    rc = c.quit()
    if rc is None:
        traced_kill(r)
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)
    recs = r.copies('unsaved', rec_dir)
    check(failures, len(recs) == 1, 'run 0: %d recovery files' % len(recs))
    check(failures, bool(recs) and recs[-1].read_bytes() == pattern(90),
          'run 0: the recovery file is not the session\'s save')
    after = recs[0].stat() if recs else None
    check(failures, before and after
          and (before.st_ino, before.st_mtime_ns)
          == (after.st_ino, after.st_mtime_ns),
          'run 0: the recovery file was rewritten or re-dated')
    log = r.log.read_text(errors='replace')
    check(failures, log.count('Unsaved progress') == 1,
          'run 0: %d log lines' % log.count('Unsaved progress'))
    late = [l for l in trace.read_text(errors='replace').splitlines()
            if str(rec_dir) in l and any(
                float(t) >= since for t in l.split()[:2]
                if t.replace('.', '', 1).isdigit() and '.' in t)]
    check(failures, not late, 'run 0: %d syncs or re-dates after the '
          'first: %s' % (len(late), late[:2]))

    cfg = folder_off_run(r)
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=91))
    rc = r.wait(60)
    check(failures, rc == 0, 'run 1: retroarch exit %s' % rc)
    log = r.log.read_text(errors='replace')
    check(failures, 'saving is off for this session' in log,
          'run 1: saving was not off')
    recs = [p for p in r.copies('unsaved', rec_dir)
            if p.read_bytes() == pattern(91)]
    check(failures, len(recs) == 1,
          'run 1: %d recovery files of the session\'s save' % len(recs))
    check(failures, not gone.exists(), 'run 1: made %s' % gone)

    (gone / 'saves').mkdir(parents=True)
    notice = ('Unsaved progress for game.srm is in Save Backups.'
              ' ("%s" -> "%s")' % (gone / 'saves' / 'game.srm', rec_dir))
    for i in (2, 3):
        r.start(args, cfg, 60, r.env())
        rc = r.wait(60)
        check(failures, rc == 0, 'run %d: retroarch exit %s' % (i, rc))
        log = r.log.read_text(errors='replace')
        check(failures, log.count(notice) == (1, 0)[i - 2],
              'run %d: %d notices' % (i, log.count(notice)))
    return r, failures


def lane_folder_off_session(args, n):
    """Saving off in a --session of two: it runs, one notice says so,
    each console's save RAM goes to a recovery file of its own, and
    nothing is made under the missing parent.  With the folder back, the
    next session announces both: the first console's in Save Backups,
    the second's, which is not listed there, by its folder."""
    r = Run(args.run_dir, 'folder_off_session-%d' % n)
    failures = []
    gone = r.dir / 'gone'
    rec_dir = r.dir / 'config' / 'recovery'
    second = r.dir / 'second.bin'
    second.write_bytes(b'')
    cfg = folder_off_run(r)
    extra = ('--session', str(second))
    r.start(args, cfg, 120, r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=92),
            extra=extra)
    rc = r.wait(60)
    log = r.log.read_text(errors='replace')
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)
    check(failures, 'Session closed' not in log, 'run 0: no session')
    check(failures, log.count('saving is off for this session') == 1,
          'run 0: %d notices' % log.count('saving is off for this session'))
    check(failures, not gone.exists(), 'run 0: made %s' % gone)
    for name in ('game', 'second'):
        recs = [p for p in rec_dir.glob('%s - * - unsaved.srm' % name)]
        check(failures, len(recs) == 1 and recs[0].read_bytes()
              == pattern(92), 'run 0: %s.srm: recovery files %s'
              % (name, [p.name for p in recs]))

    (gone / 'saves').mkdir(parents=True, exist_ok=True)
    r.start(args, cfg, 60, r.env(), extra=extra)
    rc = r.wait(60)
    log = r.log.read_text(errors='replace')
    check(failures, rc == 0, 'run 1: retroarch exit %s' % rc)
    for name, notice in (
            ('game', 'Unsaved progress for game.srm is in Save Backups.'),
            ('second', 'Unsaved progress for %s is in %s.'
             % (gone / 'saves' / 'second.srm', rec_dir))):
        check(failures, log.count(notice) == 1,
              'run 1: %s.srm: not announced once' % name)
    return r, failures


def lane_folder_check_override(args, n):
    """The same with a game override, which must not skip the
    check."""
    return lane_folder_check_each_load(args, n, override=True)


def lane_relative_paths(args, n):
    """Relative save and state folders are under the config
    file's folder, not the one RetroArch was started from, and the
    config keeps them as written."""
    r = Run(args.run_dir, 'relative_paths-%d' % n)
    failures = []
    elsewhere = r.dir / 'home'
    (elsewhere / 'saves').mkdir()
    cfg = r.config(savefile_directory='saves', savestate_directory='states',
                   config_save_on_exit='true')
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5), cwd=elsewhere)
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, r.srm.is_file(), 'no save in %s' % r.saves)
    check(failures, not (elsewhere / 'saves' / 'game.srm').exists(),
          'save in the folder it was started from')
    log = r.log.read_text(errors='replace')
    check(failures, 'not found;' not in log, 'fallback notice')
    for key, want in (('savefile_directory', 'saves'),
                      ('savestate_directory', 'states')):
        got = cfg_path(r, cfg, key, args)
        check(failures, got == want, '%s is %s' % (key, got))
    return r, failures


def lane_relative_config_no_folder(args, n):
    """relative_paths with --config naming a file and no
    folder."""
    r = Run(args.run_dir, 'relative_config_no_folder-%d' % n)
    failures = []
    cfg = r.config(savefile_directory='saves', savestate_directory='states')
    cfg.rename(r.dir / 'a')
    r.start(args, 'a', 60, r.env(SAVE_E2E_TOUCH_FRAME=5))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, r.srm.is_file(), 'no save in %s' % r.saves)
    check(failures, not (r.dir / 'asaves').exists(), 'made asaves')
    return r, failures


def lane_relative_default_config(args, n):
    """relative_paths with the default config file (no
    --config)."""
    r = Run(args.run_dir, 'relative_default_config-%d' % n)
    failures = []
    cfgdir = r.dir / 'xdg-config' / 'retroarch'
    cfgdir.mkdir()
    # Not "saves": that is also the default folder.
    want = cfgdir / 'mysaves'
    want.mkdir()
    elsewhere = r.dir / 'home'
    (elsewhere / 'mysaves').mkdir()
    cfg = r.config(savefile_directory='mysaves', savestate_directory='states')
    cfg.rename(cfgdir / 'retroarch.cfg')
    r.start(args, None, 60, r.env(SAVE_E2E_TOUCH_FRAME=5), cwd=elsewhere)
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, (want / 'game.srm').is_file(), 'no save in %s' % want)
    check(failures, not (elsewhere / 'mysaves' / 'game.srm').exists(),
          'save in the folder it was started from')
    check(failures, 'not found;' not in r.log.read_text(errors='replace'),
          'fallback notice')
    return r, failures


def lane_archive_member_old_folder(args, n):
    """Sorted by content, a member in a folder of an archive keeps
    using the folder named after its folder inside the archive while
    that folder has its save and the new one has none."""
    r = Run(args.run_dir, 'archive_member_old_folder-%d' % n)
    failures = []
    # No loose game.bin: it would keep the folder by itself
    r.content.unlink()
    pack = r.dir / 'pack.zip'
    with zipfile.ZipFile(pack, 'w', zipfile.ZIP_STORED) as z:
        z.writestr('Disks/game.bin', bytes(16))
    r.content = '%s#Disks/game.bin' % pack
    old = r.saves / 'Disks' / 'game.srm'
    old.parent.mkdir()
    old.write_bytes(pattern(31))
    cfg = r.config(sort_savefiles_by_content_enable='true')
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=32))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, old.read_bytes() == pattern(32),
          'save not written to %s' % old)
    new = r.saves / r.dir.name
    check(failures, not new.exists(), 'made %s' % new)
    return r, failures


def lane_archive_member_old_folder_item(args, n):
    """archive_member_old_folder for a core whose saves are save items
    (save_ordering's save_core): the old folder holding only one
    item's file (game.eep) keeps it in use, and the item written after
    retro_unload_game() at the quit (srm, UNLOAD_WRITES) goes there."""
    r = Run(args.run_dir, 'archive_member_old_folder_item-%d' % n)
    failures = []
    r.content.unlink()
    pack = r.dir / 'pack.zip'
    with zipfile.ZipFile(pack, 'w', zipfile.ZIP_STORED) as z:
        z.writestr('Disks/game.bin', bytes(16))
    r.content = '%s#Disks/game.bin' % pack
    old = r.saves / 'Disks'
    old.mkdir()
    eep = pattern(35, 8)
    (old / 'game.eep').write_bytes(eep)
    cfg = r.config(sort_savefiles_by_content_enable='true')
    r.start(argparse.Namespace(**dict(vars(args), core=args.item_core)),
            cfg, 60, r.env())
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    srm = old / 'game.srm'
    check(failures, srm.is_file() and srm.read_bytes() == b'\x5a' + bytes(47),
          'the unload\'s save not written to %s' % srm)
    check(failures, (old / 'game.eep').read_bytes() == eep,
          '%s changed' % (old / 'game.eep'))
    new = r.saves / r.dir.name
    check(failures, not new.exists(), 'made %s' % new)
    return r, failures


def lane_archive_member_same_name(args, n):
    """Members of one archive with one name in different folders
    keep their folders, each with its own save: beside the archive and
    sorted by content."""
    r = Run(args.run_dir, 'archive_member_same_name-%d' % n)
    failures = []
    r.content.unlink()
    pack = r.dir / 'pack.zip'
    with zipfile.ZipFile(pack, 'w', zipfile.ZIP_STORED) as z:
        z.writestr('USA/game.bin', bytes(16))
        z.writestr('JPN/game.bin', bytes(16))
    usa = r.dir / 'USA' / 'game.srm'
    jpn = r.saves / 'JPN' / 'game.srm'
    for member, key, seed, srm in (
            ('USA', 'savefiles_in_content_dir', 32, usa),
            ('JPN', 'sort_savefiles_by_content_enable', 33, jpn)):
        cfg = r.config(**{key: 'true'})
        r.content = '%s#%s/game.bin' % (pack, member)
        r.start(args, cfg, 60,
                r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=seed))
        rc = r.wait(60)
        check(failures, rc == 0, '%s: retroarch exit %s' % (member, rc))
        check(failures, srm.is_file() and srm.read_bytes() == pattern(seed),
              'save not written to %s' % srm)
    check(failures, not (r.dir / 'game.srm').exists(), 'one save for both')
    new = r.saves / r.dir.name
    check(failures, not new.exists(), 'made %s' % new)
    return r, failures


def lane_archive_member_same_name_7z(args, n):
    """archive_member_same_name through a 7z's listing, with no
    other file of the name beside it."""
    r = Run(args.run_dir, 'archive_member_same_name_7z-%d' % n)
    tool = next(filter(None, map(shutil.which, ('7z', '7zz', '7za', '7zr'))),
                None)
    if not tool:
        return r, ['no 7z tool on the PATH']
    failures = []
    r.content.unlink()
    src = r.dir / 'src'
    for member in ('USA', 'JPN'):
        (src / member).mkdir(parents=True)
        (src / member / 'game.bin').write_bytes(bytes(16))
    pack = r.dir / 'pack.7z'
    subprocess.run([tool, 'a', '-bd', str(pack), 'USA', 'JPN'], cwd=src,
                   check=True, stdout=subprocess.DEVNULL)
    r.content = '%s#USA/game.bin' % pack
    cfg = r.config(sort_savefiles_by_content_enable='true')
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=34))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    srm = r.saves / 'USA' / 'game.srm'
    check(failures, srm.is_file() and srm.read_bytes() == pattern(34),
          'save not written to %s' % srm)
    new = r.saves / r.dir.name
    check(failures, not new.exists(), 'made %s' % new)
    return r, failures


def lane_archive_member_climbs(args, n):
    """A member whose folder climbs ("../up/game.bin", "../game.bin")
    saves in a folder named after the archive and its own, with their
    checksum, alone and as console 2 of a session, however the saves are
    sorted, and when the ROM folder can't be listed: nothing is made
    beside the ROM and save folders, not a recovery file's, a player's or
    a core's folder.  Each member of one file name has a save of its own.  A save already
    outside is loaded and written there.  Blocked, the close puts the
    image beside it; a worker's hold puts it in config/recovery, which
    the close keeps and the next load tells of.  Another game's save under the
    archive's name without its extension is neither loaded nor
    written."""
    r = Run(args.run_dir, 'archive_member_climbs-%d' % n)
    failures = []
    r.content.unlink()
    box = r.dir / 'box'
    saves = box / 'saves'
    beside = {'savefiles_in_content_dir': 'true'}
    content = {'sort_savefiles_by_content_enable': 'true'}
    core = {'sort_savefiles_enable': 'true'}

    def run(name, members, member, want, *, plant=None, listed=True,
            blocked=False, held=False, rom_dir='roms', other=None,
            loose=None, **cfg):
        roms = box / rom_dir
        pack = roms / 'pack.zip'
        first = roms / 'first.bin'
        recovery = r.dir / 'config' / 'recovery'
        port = free_port() if held else None
        if held:
            cfg.update(network_cmd_enable='true', network_cmd_port=str(port))
        # A single game's worker holds only once its memory settles
        for session in (True,) if held else (False, True):
            what = '%s%s' % (name, ' (session)' if session else '')
            if box.exists():
                shutil.rmtree(box)
            roms.mkdir(parents=True)
            saves.mkdir()
            first.write_bytes(b'')
            with zipfile.ZipFile(pack, 'w', zipfile.ZIP_STORED) as z:
                for m in members:
                    z.writestr(m, bytes(16))
            srm = box / want
            for path, data in ((loose, b''), (other, pattern(51))):
                if path:
                    (box / path).parent.mkdir(parents=True, exist_ok=True)
                    (box / path).write_bytes(data)
            there = {rom_dir, 'saves'}
            if plant:
                srm.parent.mkdir(parents=True, exist_ok=True)
                srm.write_bytes(pattern(plant))
                there |= {p.name for p in box.iterdir()}
            if blocked:
                srm.mkdir(parents=True)
                (srm / 'x').write_bytes(b'')
            if recovery.exists():
                shutil.rmtree(recovery)
            loaded = r.dir / 'loaded'
            if loaded.exists():
                loaded.unlink()
            rom = '%s#%s' % (pack, member)
            r.content = first if session else rom
            c = r.config(savefile_directory=saves, **cfg)
            if not listed:
                roms.chmod(0o311)
            env = r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=41,
                        SAVE_E2E_FIRST_RUN=loaded,
                        **({'SAVE_E2E_FRAME_MS': 10} if held else {}))
            extra = ('--session', rom) if session else ()
            r.start(args, c, 6000 if held else 60, env, extra=extra)
            if held:
                # Past a tick: until a worker has held the image
                r.wait_until(lambda: any(
                    recovery.glob('game - * - unsaved.srm')), 60)
                sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                sock.sendto(b'QUIT', ('127.0.0.1', port))
                sock.close()
            rc = r.wait(60)
            roms.chmod(0o755)
            check(failures, rc == 0, '%s: retroarch exit %s' % (what, rc))
            log = r.log.read_text(errors='replace')
            if held:
                recs = sorted(recovery.glob('game - * - unsaved.srm'))
                beside = sorted(box.rglob('game - * - unsaved.srm'))
                check(failures, len(recs) == 1 and not beside
                      and recs[0].read_bytes() == pattern(41),
                      '%s: recovery files %s, beside %s'
                      % (what, recs, beside))
                check(failures, recs and '[SRAM] Unsaved progress: "%s"'
                      % recs[0] in log, '%s: the close did not keep %s'
                      % (what, recs))
                # The hold's notice is on screen only; the next load's
                # is logged
                shutil.rmtree(srm)
                r.start(args, c, 60, env, extra=extra)
                rc = r.wait(60)
                told = [l for l in r.log.read_text(errors='replace')
                        .splitlines() if 'Unsaved progress for' in l
                        and str(srm) in l
                        and recs and str(recs[0].parent) in l]
                check(failures, rc == 0 and len(told) == 1,
                      '%s: next load exit %s, told %s' % (what, rc, told))
                shutil.rmtree(recovery)
            elif blocked:
                recs = [p.relative_to(box) for p in
                        box.rglob('game - * - unsaved.srm')]
                check(failures, len(recs) == 1 and recs[0].parts[0] == 'roms'
                      and srm.parent.name in recs[0].parts,
                      '%s: recovery files %s' % (what, recs))
                check(failures, any("Couldn't save" in l and str(srm) in l
                                    for l in log.splitlines()),
                      '%s: no notice at the close' % what)
            else:
                check(failures, srm.is_file()
                      and srm.read_bytes() == pattern(41),
                      '%s: save not written to %s' % (what, srm))
            if (plant or other) and not session:
                check(failures, loaded.is_file() and loaded.read_bytes()
                      == (pattern(plant) if plant else bytes(SIZE)),
                      '%s: %s not loaded' % (what, srm if plant
                                             else 'an empty save'))
            check(failures, not other
                  or (box / other).read_bytes() == pattern(51),
                  '%s: %s written' % (what, other))
            # A save's record, its copies and its player's folder are
            # beside it
            if plant:
                there |= {'backups', 'player2'}
                files = sorted(str(p.relative_to(box))
                               for p in saves.rglob('game*')
                               if p != box / (other or ''))
                check(failures, not files, '%s: made %s' % (what, files))
            made = {p.name for p in box.iterdir()} - there
            check(failures, not made, '%s: made %s' % (what, sorted(made)))

    def named(readable, folder):
        """The name a climbing folder of pack.zip gets"""
        return '%s_%08x' % (readable, zlib.crc32(b'pack.zip#' + folder))

    up, top = '../up/game.bin', '../game.bin'
    up_dir = named('pack_zip____up', b'../up')
    top_dir = named('pack_zip___', b'..')
    two = (up, 'JPN/game.bin')
    run('beside', two, up, 'roms/%s/game.srm' % up_dir, **beside)
    # Autosave off: no worker holds it before the close
    run('beside, recovery', two, up, 'roms/%s/game.srm' % up_dir,
        blocked=True, autosave_interval='0', **beside)
    run('beside, held', two, up, 'roms/%s/game.srm' % up_dir,
        blocked=True, held=True, **beside)
    run('beside, by core', two, up, 'roms/%s/save_e2e/game.srm' % up_dir,
        **beside, **core)
    run('beside, by content', two, up,
        'roms/%s/%s/game.srm' % (up_dir, up_dir), **beside, **content)
    two = (top, 'game.bin')
    run('top beside', two, top, 'roms/%s/game.srm' % top_dir, **beside)
    run('root beside', two, 'game.bin', 'roms/game.srm', **beside)
    run('top beside, by core', two, top, 'roms/%s/save_e2e/game.srm' % top_dir,
        **beside, **core)
    run('top by content', two, top, 'saves/%s/game.srm' % top_dir, **content)
    run('top by content and core', two, top,
        'saves/%s/save_e2e/game.srm' % top_dir, **content, **core)
    # Two members of one file name: the other's save stays as it is
    up2, top2 = '../../up/game.bin', '../../game.bin'
    run('twice up', (up, up2), up2,
        'roms/%s/game.srm' % named('pack_zip_______up', b'../../up'),
        other='roms/%s/game.srm' % up_dir, **beside)
    run('read alike', ('../up.x/game.bin', '../up/x/game.bin'),
        '../up/x/game.bin',
        'roms/%s/game.srm' % named('pack_zip____up_x', b'../up/x'),
        other='roms/%s/game.srm' % named('pack_zip____up_x', b'../up.x'),
        **beside)
    run('twice up by content', (up, 'up/game.bin'), up,
        'saves/%s/game.srm' % up_dir, other='saves/up/game.srm', **content)
    run('twice top by content', (top, top2), top2,
        'saves/%s/game.srm' % named('pack_zip______', b'../..'),
        other='saves/%s/game.srm' % top_dir, **content)
    run('unlisted', (top,), top, 'saves/roms/game.srm', listed=False,
        **content)
    run('unlisted beside', (up,), up, 'roms/game.srm', listed=False,
        **beside)
    run('old save', (up, 'JPN/game.bin'), up, 'up/game.srm', plant=31,
        **beside)
    run('old save by content', two, top, 'game.srm', plant=31, **content)

    for name, plant in (('', None), (', old save', 31)):
        run('extracted copy' + name, (top, 'JPN/game.bin'), top,
            'game.srm' if plant else 'roms/%s/game.srm' % top_dir,
            plant=plant, loose='roms/pack/game.bin',
            other='roms/pack/game.srm', **beside)
        run('folder of that name' + name, (top, 'pack/game.bin'), top,
            'game.srm' if plant else 'roms/%s/game.srm' % top_dir, plant=plant,
            other='roms/pack/game.srm', **beside)
        run('ROM folder of that name' + name, two, top,
            'game.srm' if plant else 'saves/%s/game.srm' % top_dir,
            plant=plant, rom_dir='pack', other='saves/pack/game.srm',
            **content)
    return r, failures


def log_text(r):
    return r.log.read_text(errors='replace') if r.log.exists() else ''


NOT_A_STATE = b'NOT A STATE ' * 4


def close_after_held_state(args, n, name, port, close, slot=-1,
                           base=None, override=None, info=None,
                           unloadable=False, exits=False):
    """The auto state a close writes lands after a state write still in
    flight, so it is the last write of the .auto, never a mix of the
    two: a Save State to @slot (-1 the Auto slot, None no save) is held
    on the worker in the middle of its write, and @close sends the
    close.  @override is a game override over @base; @unloadable puts an
    .auto there the load fails on, which the close keeps in the
    backups."""
    r = Run(args.run_dir, '%s-%d' % (name, n))
    settings = {'savestate_auto_save': 'true', 'savestate_auto_load': 'true',
                'savestate_file_compression': 'false'}
    settings.update(base or {})
    if info:
        # An info file counts for a core in the cores folder, named as
        # cores are.
        cores = r.dir / 'cores'
        cores.mkdir()
        core = cores / ('save_e2e_libretro' + args.core.suffix)
        shutil.copy(args.core, core)
        (r.dir / 'system' / 'save_e2e_libretro.info').write_text(info)
        args = argparse.Namespace(**dict(vars(args), core=core))
        settings['libretro_directory'] = cores
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                   threaded_data_runloop_enable='true',
                   savestate_thumbnail_enable='false',
                   sort_savestates_enable='false',
                   sort_savestates_by_content_enable='false', **settings)
    if override:
        game_cfg = r.dir / 'config' / 'save_e2e' / 'game.cfg'
        game_cfg.parent.mkdir()
        game_cfg.write_text(''.join('%s = "%s"\n' % kv
                                    for kv in override.items()))
    states = r.dir / 'states'
    auto = states / 'game.state.auto'
    old = NOT_A_STATE if unloadable else None
    if old:
        auto.write_bytes(old)
    held, release = r.dir / 'held', r.dir / 'release'
    mark = r.dir / 'touched'
    env = {}
    if slot is not None:
        env = dict(LD_PRELOAD=args.shim,
                   SAVE_E2E_STALL=auto if slot < 0 else states / 'game.state',
                   SAVE_E2E_STALL_MARK=held,
                   SAVE_E2E_STALL_RELEASE=release)
    env = r.env(SAVE_E2E_TOUCHES='30:81,400:82', SAVE_E2E_FRAME_MS=10, **env)
    # A close's wait runs frames unpaced: no frame limit it can reach.
    r.start(args, cfg, 1000000000, env)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    failures = []

    def send(cmd):
        sock.sendto(cmd, ('127.0.0.1', port))

    check(failures, r.wait_for(Path('%s-81' % mark)), 'no first touch')
    if slot is not None:
        if slot < 0:
            send(b'STATE_SLOT_MINUS')
            time.sleep(0.3)
        send(b'SAVE_STATE')
        check(failures, r.wait_for(held), 'the state write was not held')
        check(failures, not Path('%s-82' % mark).exists(),
              'second touch before the state save: cannot tell them apart')
    check(failures, r.wait_for(Path('%s-82' % mark)), 'no second touch')
    close(send, r)
    if slot is not None:
        time.sleep(1.0)
        check(failures, (auto.read_bytes() if auto.exists() else None)
              == old, 'the close wrote the .auto while a state write was '
              'held')
        release.write_bytes(b'')
    if exits:
        done = r.wait(60) == 0
    else:
        # The next core starts once the close has finished.
        deadline, done = time.time() + 30, False
        while not done and time.time() < deadline:
            done = log_text(r).count(
                '[Core] Version of libretro API') >= 2
            if r.proc.poll() is not None:
                break
            time.sleep(0.05)
        time.sleep(0.2 if done else 0)
        check(failures, r.proc.poll() is None, 'RetroArch quit')
    r.kill()
    r.drain.join()
    data = auto.read_bytes() if auto.exists() else b''
    log = log_text(r)
    check(failures, done, 'the close did not finish')
    check(failures, pattern(82) in data and pattern(81) not in data,
          'the .auto is not the close\'s state (%d bytes)' % len(data))
    check(failures, not data.startswith(b'#RZIPv'), 'the .auto is compressed')
    check(failures, log.count('[State] Auto save state to') == 1,
          '%d auto state writes' % log.count('[State] Auto save state to'))
    if old:
        kept = [p for p in (states / 'backups').rglob('*')
                if p.name.endswith(' - not-loaded.state.auto')
                and p.read_bytes() == old] \
            if (states / 'backups').is_dir() else []
        check(failures, len(kept) == 1, 'the .auto not loaded was not kept')
    check(failures, not [p for p in states.iterdir()
                         if p.name.endswith('.tmp')], 'a temp was left')
    sock.close()
    return r, failures


def close_quit(send, r):
    send(b'QUIT')


def close_unload(send, r):
    send(b'UNLOAD_CORE')


def lane_quit_after_held_state(args, n):
    return close_after_held_state(args, n, 'quit_after_held_state',
                                  free_port(), close_quit, exits=True)


def lane_unload_after_held_state(args, n):
    return close_after_held_state(args, n, 'unload_after_held_state',
                                  free_port(), close_unload)


def lane_load_after_held_state(args, n):
    """Another content loaded closes this one (core deinit)."""
    other = args.run_dir / ('load_after_held_state-%d' % n) / 'other.bin'

    def close(send, r):
        other.write_bytes(b'')
        send(('LOAD_CONTENT %s|%s' % (args.core, other)).encode())
    return close_after_held_state(args, n, 'load_after_held_state',
                                  free_port(), close)


def close_unload_quit(send, r):
    send(b'UNLOAD_CORE')
    deadline = time.time() + 30
    while '[Runtime] Content ran' not in log_text(r) \
            and time.time() < deadline:
        time.sleep(0.05)
    r.proc.send_signal(signal.SIGINT)


def lane_quit_during_unload(args, n):
    """A quit (SIGINT) while Unload Core waits for a state write: one
    auto state, the quit's."""
    return close_after_held_state(args, n, 'quit_during_unload',
                                  free_port(), close_unload_quit, exits=True)


# Auto save and load on in a game override only.
AUTO_OVERRIDE = {'savestate_auto_save': 'true', 'savestate_auto_load': 'true'}
AUTO_OFF = {'savestate_auto_save': 'false', 'savestate_auto_load': 'false'}


def lane_quit_during_unload_override(args, n):
    """The same with auto save on in a game override only: the quit,
    after Unload Core dropped the override, does not save; the close
    still does, once."""
    return close_after_held_state(args, n, 'quit_during_unload_override',
                                  free_port(), close_unload_quit,
                                  base=AUTO_OFF, override=AUTO_OVERRIDE,
                                  exits=True)


def lane_unload_override_kept(args, n):
    """Unload Core with nothing in flight saves at once, with the
    override's settings (an uncompressed state): the .auto the load
    failed on is kept in the backups."""
    return close_after_held_state(
        args, n, 'unload_override_kept', free_port(), close_unload,
        slot=None, base=dict(AUTO_OFF, savestate_file_compression='true'),
        override=dict(AUTO_OVERRIDE, savestate_file_compression='false'),
        unloadable=True)


def lane_unload_override_after_held(args, n):
    """Unload Core while a Save State to slot 0 is written: the close
    saves after the override is gone, as the content was loaded with
    it, and keeps the .auto the load failed on in the backups."""
    return close_after_held_state(args, n, 'unload_override_after_held',
                                  free_port(), close_unload, slot=0,
                                  base=AUTO_OFF, override=AUTO_OVERRIDE,
                                  unloadable=True)


def lane_unload_bypass_after_held(args, n):
    """The same with a core info file that says no save states and the
    savestate bypass on in the override: the close still saves."""
    return close_after_held_state(
        args, n, 'unload_bypass_after_held', free_port(), close_unload,
        slot=0, base={'savestate_auto_load': 'false',
                      'core_info_savestate_bypass': 'false'},
        override={'core_info_savestate_bypass': 'true'},
        info='display_name = "save_e2e"\nsavestate = "false"\n')


def lane_close_while_held(args, n):
    """A close or quit while the content's saves are held (a cloud sync
    still running at the load) waits for nothing and writes no .auto;
    a network SAVE_FILES or LOAD_FILES before it says the saves wait.
    The sync's server takes the connection and never answers. The
    command line's launch waits for the sync on the dummy core, so the
    game is loaded by command, as from the menu."""
    failures = []
    server = socket.socket()
    server.bind(('127.0.0.1', 0))
    server.listen(8)
    conns = []

    def accept():
        while True:
            try:
                conns.append(server.accept()[0])
            except OSError:
                return
    threading.Thread(target=accept, daemon=True).start()
    for i, close in enumerate((b'UNLOAD_CORE', b'QUIT')):
        port = free_port()
        r = Run(args.run_dir, 'close_while_held-%d-%d' % (n, i))
        cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                       savestate_auto_save='true',
                       savestate_auto_load='true',
                       cloud_sync_enable='true', cloud_sync_driver='webdav',
                       webdav_url='http://127.0.0.1:%d/' %
                       server.getsockname()[1])
        auto = r.dir / 'states' / 'game.state.auto'
        # The dummy core's frames are unpaced: no frame limit it can reach
        r.start(args, cfg, 1000000000, r.env(SAVE_E2E_FRAME_MS=10))
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        load = ('LOAD_CONTENT %s|%s' % (args.core, r.content)).encode()
        deadline, held, sent = time.time() + 30, False, 0.0
        while not held and r.proc.poll() is None \
                and time.time() < deadline:
            held = 'before loading saves' in log_text(r) \
                and len(conns) > i
            # Again until it lands: the command port may not be open yet
            if not held and time.time() - sent > 1.0:
                sock.sendto(load, ('127.0.0.1', port))
                sent = time.time()
            time.sleep(0.05)
        check(failures, held, '%s: the saves were not held' % close)
        c = Commands(r, port)
        reply = c.ask(b'SAVE_FILES').strip()
        load_reply = c.ask(b'LOAD_FILES').strip()
        c.sock.close()
        check(failures, reply == 'SAVE_FILES ERROR Waiting for cloud sync '
              'before loading saves...',
              '%s: SAVE_FILES reply %r' % (close, reply))
        check(failures, load_reply == 'LOAD_FILES ERROR Waiting for cloud '
              'sync before loading saves...',
              '%s: LOAD_FILES reply %r' % (close, load_reply))
        time.sleep(0.5)
        sock.sendto(close, ('127.0.0.1', port))
        sock.close()
        if close == b'QUIT':
            done = r.wait(30) is not None
        else:
            # The dummy core may wait on the sync; the close does not.
            deadline, done = time.time() + 30, False
            while not done and time.time() < deadline:
                done = '[Core] Unloading game' in log_text(r)
                if r.proc.poll() is not None:
                    break
                time.sleep(0.05)
        r.kill()
        r.drain.join()
        check(failures, done, '%s: the close waited for the hold' % close)
        check(failures, not auto.exists(), '%s: the .auto was written' % close)
    server.close()
    for c in conns:
        c.close()
    return r, failures


AUTO_STATE_CFG = dict(savestate_auto_save='true', savestate_auto_load='true',
                      savestate_file_compression='false',
                      savestate_thumbnail_enable='false',
                      sort_savestates_enable='false',
                      sort_savestates_by_content_enable='false')


def auto_copies(r, name='game', reason='previous-session'):
    """The <reason> copies of states/<name>.state.auto, oldest first."""
    d = r.dir / 'states' / 'backups'
    if not d.is_dir():
        return []
    return sorted((p for p in d.rglob('*')
                   if p.name.startswith(name + ' - ')
                   and p.name.endswith(' - %s.state.auto' % reason)),
                  key=lambda p: p.name)


def auto_state_clean(failures, r, log):
    """No temps, no recovery files, no failure notices."""
    states = r.dir / 'states'
    check(failures, not [p for p in states.rglob('*')
                         if p.name.endswith('.tmp')], 'a temp was left')
    rec = r.dir / 'config' / 'recovery'
    check(failures, not rec.is_dir() or not any(rec.rglob('*.state*')),
          'a recovery file was made')
    for bad in ('Unsaved progress', 'Could not keep', 'Could not put'):
        check(failures, bad not in log, 'log: %s' % bad)


def lane_auto_load_ignored(args, n):
    """The core takes the auto-load and changes nothing, then the
    session's automatic saves write over the .auto: the old one is
    copied once a session, not when a copy already holds it."""
    r = Run(args.run_dir, 'auto_load_ignored-%d' % n)
    auto = r.dir / 'states' / 'game.state.auto'
    # Its copies are seconds apart: thinning would keep one
    cfg = r.config(savestate_automatic_interval='1',
                   save_backup_retention='1', **AUTO_STATE_CFG)
    failures = []

    def session(seed, copies):
        old = auto.read_bytes()
        env = r.env(SAVE_E2E_IGNORE_LOAD=1, SAVE_E2E_FRAME_MS=10,
                    SAVE_E2E_TOUCHES='30:%d' % seed)
        r.start(args, cfg, 300, env)
        rc = r.wait(60)
        log = r.log.read_text(errors='replace')
        got = auto_copies(r)
        tag = 'session %d: ' % seed
        check(failures, rc == 0, tag + 'retroarch exit %s' % rc)
        check(failures, '(automatic)' in log, tag + 'no interval save')
        check(failures, auto.exists() and pattern(seed) in auto.read_bytes(),
              tag + 'the .auto is not the session\'s state')
        check(failures, len(got) == copies,
              tag + '%d copies, want %d' % (len(got), copies))
        check(failures, not auto_copies(r, reason='not-loaded'),
              tag + 'a not-loaded copy')
        check(failures, any(p.read_bytes() == old for p in got),
              tag + 'the old .auto is lost')
        auto_state_clean(failures, r, log)

    auto.write_bytes(pattern(61))
    session(62, 1)
    session(63, 2)
    # The .auto the newest copy holds: no second copy of it
    copies = auto_copies(r)
    if copies:
        auto.write_bytes(copies[-1].read_bytes())
    session(64, 2)
    return r, failures


def lane_auto_state_policy(args, n):
    """The auto-load skipped by policy, for an entry slot and for a
    recorded replay: the automatic saves write the .auto as in any
    session, and the old one is in the backups, once a session."""
    r = Run(args.run_dir, 'auto_state_policy-%d' % n)
    states = r.dir / 'states'
    auto = states / 'game.state.auto'
    replay = r.dir / 'game.replay'
    # Its copies are seconds apart: thinning would keep one
    cfg = r.config(savestate_automatic_interval='1',
                   save_backup_retention='1', **AUTO_STATE_CFG)
    failures = []
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCHES='30:71'))
    rc = r.wait(60)
    check(failures, rc == 0 and auto.exists(),
          'first session: exit %s, no .auto' % rc)
    if failures:
        return r, failures
    auto.rename(states / 'game.state2')
    for i, (tag, extra) in enumerate((
            ('entry slot: ', ('-e', '2')),
            ('replay: ', ('-R', str(replay))))):
        seed = 72 + i
        old = pattern(61 + i)
        auto.write_bytes(old)
        r.start(args, cfg, 300, r.env(SAVE_E2E_FRAME_MS=10,
                                      SAVE_E2E_TOUCHES='30:%d' % seed),
                extra=extra)
        rc = r.wait(60)
        log = r.log.read_text(errors='replace')
        got = auto_copies(r, reason='not-loaded')
        check(failures, rc == 0, tag + 'retroarch exit %s' % rc)
        check(failures, 'Auto-loading' not in log, tag + 'auto-loaded')
        check(failures, replay.exists() if i else 'entry state' in log,
              tag + 'not started from it')
        check(failures, log.count('(automatic)') > 1,
              tag + '%d interval saves' % log.count('(automatic)'))
        check(failures, pattern(seed) in auto.read_bytes(),
              tag + 'the .auto is not the session\'s state')
        check(failures, len(got) == i + 1 and got[-1].read_bytes() == old,
              tag + '%d copies, or not of the old .auto' % len(got))
        check(failures, not auto_copies(r), tag + 'a previous-session copy')
        auto_state_clean(failures, r, log)
    return r, failures


def lane_auto_state_same(args, n):
    """The session's automatic saves write the state the .auto already
    holds: no copy of it."""
    r = Run(args.run_dir, 'auto_state_same-%d' % n)
    auto = r.dir / 'states' / 'game.state.auto'
    cfg = r.config(savestate_automatic_interval='1', **AUTO_STATE_CFG)
    failures = []
    r.start(args, cfg, 300, r.env(SAVE_E2E_FRAME_MS=10,
                                  SAVE_E2E_TOUCHES='30:81'))
    rc = r.wait(60)
    first = auto.read_bytes() if auto.exists() else b''
    check(failures, rc == 0 and pattern(81) in first,
          'first session: exit %s, no .auto' % rc)
    r.start(args, cfg, 300, r.env(SAVE_E2E_FRAME_MS=10))
    rc = r.wait(60)
    log = r.log.read_text(errors='replace')
    got = auto_copies(r) + auto_copies(r, reason='not-loaded')
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, '[State] Auto save state to' in log, 'no auto save')
    check(failures, auto.read_bytes() == first, 'the .auto changed')
    check(failures, not got, '%d copies' % len(got))
    auto_state_clean(failures, r, log)
    return r, failures


def lane_content_switch_auto_save(args, n):
    """Other content loaded while a game runs: the first game's .auto is
    written once, in its own name, and the one it replaced is copied."""
    r = Run(args.run_dir, 'content_switch_auto_save-%d' % n)
    port = free_port()
    states = r.dir / 'states'
    auto = states / 'game.state.auto'
    other = r.dir / 'other.bin'
    other.write_bytes(b'')
    auto.write_bytes(pattern(71))
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                   **AUTO_STATE_CFG)
    env = r.env(SAVE_E2E_IGNORE_LOAD=1, SAVE_E2E_FRAME_MS=10,
                SAVE_E2E_TOUCHES='30:72')
    r.start(args, cfg, 1000000000, env)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    failures = []
    check(failures, r.wait_for(r.dir / 'touched-72'), 'no touch')
    sock.sendto(('LOAD_CONTENT %s|%s' % (args.core, other)).encode(),
                ('127.0.0.1', port))
    deadline, loaded = time.time() + 30, False
    while not loaded and time.time() < deadline \
            and r.proc.poll() is None:
        loaded = log_text(r).count('[Core] Version of libretro API') >= 2
        time.sleep(0.05)
    check(failures, loaded, 'the other content did not load')
    # The new game's close is not under test
    r.kill()
    r.drain.join()
    sock.close()
    log = log_text(r)
    got = auto_copies(r)
    check(failures, auto.exists() and pattern(72) in auto.read_bytes(),
          'the first game\'s .auto is not its state')
    check(failures, log.count('[State] Auto save state to "%s"' % auto) == 1,
          '%d auto state writes for the first game'
          % log.count('[State] Auto save state to "%s"' % auto))
    check(failures, len(got) == 1 and got[0].read_bytes() == pattern(71),
          '%d copies of the replaced .auto' % len(got))
    check(failures, not (states / 'other.state.auto').exists()
          or pattern(72) not in (states / 'other.state.auto').read_bytes(),
          'the first game\'s state went to the other\'s name')
    auto_state_clean(failures, r, log)
    return r, failures


def lane_symlink_save_kept(args, n):
    """A .srm and a .state1 that are links to files in another folder:
    an autosave, a state save and the close write the files they point
    to, and the links stay."""
    r = Run(args.run_dir, 'symlink_save_kept-%d' % n)
    port = free_port()
    shared = r.dir / 'shared'
    shared.mkdir()
    srm, state = shared / 'real.srm', shared / 'real.state1'
    srm.write_bytes(pattern(91))
    state.write_bytes(b'OLD STATE')
    link_state = r.dir / 'states' / 'game.state1'
    os.symlink(srm, r.srm)
    os.symlink(state, link_state)
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                   savestate_file_compression='false',
                   savestate_thumbnail_enable='false',
                   sort_savestates_enable='false',
                   sort_savestates_by_content_enable='false')
    env = r.env(SAVE_E2E_TOUCHES='30:92,1000:93', SAVE_E2E_FRAME_MS=10)
    r.start(args, cfg, 1000000000, env)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    failures = []

    def holds(path, data, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline and r.proc.poll() is None:
            if path.exists() and data in path.read_bytes():
                return True
            time.sleep(0.05)
        return path.exists() and data in path.read_bytes()

    def send(cmd):
        sock.sendto(cmd, ('127.0.0.1', port))

    check(failures, r.wait_for(r.dir / 'touched-92'), 'no first touch')
    check(failures, holds(srm, pattern(92)), 'the autosave missed the target')
    check(failures, r.srm.is_symlink(), 'the autosave replaced the .srm link')
    send(b'STATE_SLOT_PLUS')
    time.sleep(0.3)
    send(b'SAVE_STATE')
    check(failures, holds(state, pattern(92)),
          'the state save missed the target')
    check(failures, link_state.is_symlink(),
          'the state save replaced the .state1 link')
    check(failures, r.wait_for(r.dir / 'touched-93'), 'no second touch')
    send(b'QUIT')
    rc = r.wait(60)
    sock.close()
    log = log_text(r)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, r.srm.is_symlink() and link_state.is_symlink(),
          'a link was replaced at the close')
    check(failures, srm.read_bytes() == pattern(93),
          'the close did not write the target')
    for d in (r.saves, r.dir / 'states', shared):
        check(failures, not [p for p in d.iterdir()
                             if p.name.endswith('.tmp')],
              'a temp was left in %s' % d.name)
    rec = r.dir / 'config' / 'recovery'
    check(failures, not rec.is_dir() or not any(rec.rglob('*')),
          'a recovery file was made')
    check(failures, 'Unsaved progress' not in log
          and "Couldn't" not in log, 'a failure notice')
    return r, failures


def lane_find_hold_main_loop(args, n):
    """A save missing at its expected path is looked for before it
    loads: with each stat of the candidate held 2 s, the frame loop
    still answers commands, the core runs only after the search, and
    the candidate is offered once, not loaded.  Threads only: without
    them the stats hold the frame loop."""
    r = Run(args.run_dir, 'find_hold_main_loop-%d' % n)
    port = free_port()
    bait = r.dir / 'game.srm'
    bait.write_bytes(pattern(111))
    mark, first = r.dir / 'stat-held', r.dir / 'first-run'
    stall_ms = 2000
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port))
    env = r.env(SAVE_E2E_FRAME_MS=10, SAVE_E2E_FIRST_RUN=first,
                LD_PRELOAD=args.shim, SAVE_E2E_STAT_STALL=bait,
                SAVE_E2E_STAT_STALL_MS=stall_ms,
                SAVE_E2E_STAT_STALL_MARK=mark)
    r.start(args, cfg, 1000000000, env)
    cmds = Commands(r, port)
    failures = []
    check(failures, r.wait_for(mark), 'no stat of the candidate held')
    # The command port opens after the search starts.
    check(failures, cmds.ready(), 'commands never read')
    answered, slowest = [], 0.0
    deadline = time.time() + 30
    while not first.exists() and r.proc.poll() is None \
            and time.time() < deadline:
        start = time.time()
        reply = cmds.ask(b'GET_STATUS')
        took = time.time() - start
        if first.exists():
            break
        slowest = max(slowest, took)
        if reply:
            answered.append(start)
        time.sleep(0.02)
    ran = first.exists()
    check(failures, ran, 'the core did not run within 30 s')
    rc = cmds.quit()
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    if ran and mark.exists():
        gap = (first.stat().st_mtime_ns - mark.stat().st_mtime_ns) // 1000000
        lead = (first.stat().st_mtime - answered[0]) * 1000 if answered else 0
        check(failures, gap >= stall_ms - 100,
              'the core ran %d ms after the search began' % gap)
        check(failures, lead >= 1000 and slowest < 0.1,
              'GET_STATUS in the search: %d answered, the first %d ms '
              'before the core ran, the slowest in %d ms'
              % (len(answered), lead, slowest * 1000))
        check(failures, first.read_bytes() == bytes(SIZE),
              'the candidate was loaded')
    log = log_text(r)
    check(failures, log.count('were found elsewhere') == 1,
          '%d "found elsewhere" notices' % log.count('were found elsewhere'))
    check(failures, bait.read_bytes() == pattern(111),
          'the candidate changed')
    return r, failures


def lane_find_hold_max_frames(args, n):
    """--max-frames counts the frames the content runs: a search that
    holds the save load for longer than those frames take still lets
    the core run them all, and the close writes the save it touched.
    Threads only, as find_hold_main_loop."""
    r = Run(args.run_dir, 'find_hold_max_frames-%d' % n)
    failures = []
    bait = r.dir / 'game.srm'
    bait.write_bytes(pattern(111))
    mark, first = r.dir / 'stat-held', r.dir / 'first-run'
    r.start(args, r.config(), 60,
            r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=112,
                  SAVE_E2E_FIRST_RUN=first, LD_PRELOAD=args.shim,
                  SAVE_E2E_STAT_STALL=bait, SAVE_E2E_STAT_STALL_MS=2000,
                  SAVE_E2E_STAT_STALL_MARK=mark))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, mark.exists(), 'no stat of the candidate held')
    check(failures, first.exists(), 'the core did not run')
    check(failures, r.srm.is_file() and r.srm.read_bytes() == pattern(112),
          'save not written to %s' % r.srm)
    return r, failures


def lane_session_max_frames(args, n):
    """--max-frames counts the frames the content runs: a --session whose
    second console takes longer to come up than those frames take still
    lets both consoles run them all, and the close writes both saves.
    noload-save, so no search for the saves holds their load meanwhile.
    Threads only: the second console's core loads on the task worker."""
    r = Run(args.run_dir, 'session_max_frames-%d' % n)
    failures = []
    second = r.dir / 'second.bin'
    second.write_bytes(b'')
    mark = r.dir / 'dlmopen-held'
    r.start(args, r.config(), 60,
            r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=151,
                  LD_PRELOAD=args.shim, SAVE_E2E_DLMOPEN_STALL_MS=2000,
                  SAVE_E2E_DLMOPEN_STALL_MARK=mark),
            extra=('--sram-mode', 'noload-save', '--session', str(second)))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, mark.exists(), 'no load of the second console held')
    for srm in (r.srm, r.saves / 'second.srm'):
        check(failures, srm.is_file() and srm.read_bytes() == pattern(151),
              'save not written to %s' % srm)
    return r, failures


def lane_find_sibling_core(args, n):
    """The only save, in another core's folder of this system with a
    record of this content: copied to the expected path before the
    first frame, the source untouched."""
    r = Run(args.run_dir, 'find_sibling_core-%d' % n)
    content = pattern(121, 4096)
    r.content.write_bytes(content)
    cores, info = r.dir / 'cores', r.dir / 'info'
    cores.mkdir()
    info.mkdir()
    # An info file is named by core file id: save_e2e_core is save_e2e.
    shutil.copy(args.core, cores / args.core.name)
    (cores / ('other_core_libretro' + args.core.suffix)).write_bytes(b'')
    for name, core in (('save_e2e', 'save_e2e'),
                       ('other_core_libretro', 'Other Core')):
        (info / (name + '.info')).write_text(
            'corename = "%s"\nsystemname = "Save Test"\n' % core)
    src = r.saves / 'Other Core' / 'game.srm'
    src.parent.mkdir()
    src.write_bytes(pattern(122))
    rec = r.saves / 'backups' / 'records' / 'Other Core' / 'game.srm.json'
    rec.parent.mkdir(parents=True)
    rec.write_text(json.dumps({
        'version': 1, 'save': str(src),
        'content': {'crc32': '%08x' % zlib.crc32(content),
                    'path': str(r.content), 'size': len(content)},
        'core': {'name': 'other_core', 'version': '1',
                 'system': 'Save Test'}}))
    mtime = src.stat().st_mtime_ns
    expected, first = r.saves / 'save_e2e' / 'game.srm', r.dir / 'first-run'
    port = free_port()
    cfg = r.config(libretro_directory=cores, libretro_info_path=info,
                   sort_savefiles_enable='true', network_cmd_enable='true',
                   network_cmd_port=str(port))
    # Held frames count toward --max-frames, however long the copy takes:
    # the run ends at the first frame instead
    r.start(args, cfg, 1000000000, r.env(SAVE_E2E_IN_MEMORY=1,
                                         SAVE_E2E_FIRST_RUN=first))
    cmds = Commands(r, port)
    failures = []
    check(failures, r.wait_for(first, 60), 'the core did not run within 60 s')
    check(failures, cmds.ready(), 'commands never read')
    rc = cmds.quit()
    log = log_text(r)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, expected.exists()
          and expected.read_bytes() == pattern(122),
          'expected %s' % ('differs' if expected.exists() else 'missing'))
    check(failures, src.read_bytes() == pattern(122)
          and src.stat().st_mtime_ns == mtime, 'the source changed')
    check(failures, first.exists() and first.read_bytes() == pattern(122),
          'the first frame ran without the copy')
    check(failures, log.count('(copied)') == 1,
          '%d "(copied)" lines' % log.count('(copied)'))
    return r, failures


def archive_member_name_kept(args, n, name, others, add):
    """Sorted by content, a member saved under its archive's folder's
    name, until @add puts a file beside the archive that makes its name
    keep the folder inside: the save is copied to that folder's before
    the first frame, the old one untouched. @others: archives there."""
    r = Run(args.run_dir, '%s-%d' % (name, n))
    failures = []
    roms = r.dir / 'roms'
    roms.mkdir()
    r.content.unlink()

    def archive(path, member):
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_STORED) as z:
            z.writestr(member, bytes(16))

    archive(roms / 'pack.zip', 'Disks/game.bin')
    for i in range(others):
        archive(roms / ('other%02d.zip' % i), 'thing%02d.bin' % i)
    r.content = '%s#Disks/game.bin' % (roms / 'pack.zip')
    old, new = r.saves / 'roms' / 'game.srm', r.saves / 'Disks' / 'game.srm'
    cfg = r.config(sort_savefiles_by_content_enable='true')
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=131))
    rc = r.wait(60)
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    check(failures, old.is_file() and old.read_bytes() == pattern(131)
          and not new.exists(), 'save not written to %s' % old)
    add(roms, archive)
    port, first = free_port(), r.dir / 'first-run'
    cfg = r.config(sort_savefiles_by_content_enable='true',
                   network_cmd_enable='true', network_cmd_port=str(port))
    r.start(args, cfg, 1000000000, r.env(SAVE_E2E_FIRST_RUN=first))
    cmds = Commands(r, port)
    check(failures, r.wait_for(first, 60), 'the core did not run within 60 s')
    check(failures, cmds.ready(), 'commands never read')
    rc = cmds.quit()
    log = log_text(r)
    check(failures, rc == 0, 'then retroarch exit %s' % rc)
    check(failures, first.exists() and first.read_bytes() == pattern(131),
          'the first frame ran without the save')
    check(failures, new.is_file() and new.read_bytes() == pattern(131),
          '%s %s' % (new, 'differs' if new.exists() else 'missing'))
    check(failures, old.is_file() and old.read_bytes() == pattern(131),
          '%s changed' % old)
    check(failures, log.count('(copied)') == 1,
          '%d "(copied)" lines' % log.count('(copied)'))
    return r, failures


def lane_find_archive_member_cap(args, n):
    """The 33rd archive: more than are listed."""
    return archive_member_name_kept(
        args, n, 'find_archive_member_cap', 31,
        lambda roms, archive: archive(roms / 'more.zip', 'more.bin'))


def lane_find_archive_member_loose(args, n):
    """A loose game of the member's name."""
    return archive_member_name_kept(
        args, n, 'find_archive_member_loose', 0,
        lambda roms, archive: (roms / 'game.bin').write_bytes(b'x'))


def lane_fallback_return_offer(args, n):
    """A session on the default folder while the save folder's parent
    was missing, then the folder back with an older save of its own:
    the stand-in's save is offered with one notice, though a save is at
    the expected path; that save loads, and neither file changes."""
    r = Run(args.run_dir, 'fallback_return_offer-%d' % n)
    failures = []
    card = r.dir / 'card'
    default = r.dir / 'xdg-config' / 'retroarch' / 'saves'
    cfg = r.config(savefile_directory=card / 'saves')
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5,
                                 SAVE_E2E_SEED=131))
    rc = r.wait(60)
    check(failures, rc == 0, 'run 0: retroarch exit %s' % rc)
    log = log_text(r)
    check(failures, log.count('not found; saving to') == 1,
          'run 0: %d fallback notices' % log.count('not found; saving to'))
    stood = default / 'game.srm'
    check(failures, stood.is_file() and stood.read_bytes() == pattern(131),
          'run 0: no progress in the default folder')
    check(failures, not card.exists(), 'run 0: made %s' % card)
    if failures:
        return r, failures

    expected = card / 'saves' / 'game.srm'
    expected.parent.mkdir(parents=True)
    expected.write_bytes(pattern(132))
    older = stood.stat().st_mtime - 3600
    os.utime(expected, (older, older))
    kept = [(p, p.read_bytes(), p.stat().st_mtime_ns)
            for p in (expected, stood)]
    first = r.dir / 'first-run'
    r.start(args, cfg, 60, r.env(SAVE_E2E_FIRST_RUN=first))
    rc = r.wait(60)
    check(failures, rc == 0, 'run 1: retroarch exit %s' % rc)
    log = log_text(r)
    check(failures, 'not found;' not in log, 'run 1: fell back again')
    check(failures, log.count('Saves made while') == 1,
          'run 1: %d fallback offers' % log.count('Saves made while'))
    check(failures, 'Saves made while %s was missing are in Save Backups.'
          % (card / 'saves') in log, 'run 1: the offer names another folder')
    check(failures, 'Found "%s" for "%s".' % (stood, expected) in log,
          'run 1: the stand-in\'s save not offered')
    check(failures, log.count('were found elsewhere') == 0,
          'run 1: %d "found elsewhere" notices'
          % log.count('were found elsewhere'))
    check(failures, log.count('(copied)') == 0,
          'run 1: %d "(copied)" lines' % log.count('(copied)'))
    check(failures, first.exists() and first.read_bytes() == pattern(132),
          'run 1: the expected save did not load')
    for p, data, mtime in kept:
        check(failures, p.read_bytes() == data
              and p.stat().st_mtime_ns == mtime, 'run 1: %s changed' % p)
    return r, failures


def lane_use_this_save(args, n):
    """Use This Save from the Quick Menu's Save Backups, through MENU."""
    r = Run(args.run_dir, 'use_this_save-%d' % n)
    failures = []
    port = free_port()
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                   menu_show_confirm='true',
                   **AUTO_STATE_CFG)
    auto = r.dir / 'states' / 'game.state.auto'
    calls = r.dir / 'calls'
    chosen, current = pattern(141), pattern(142)
    r.start(args, cfg, 60, r.env(SAVE_E2E_TOUCH_FRAME=5, SAVE_E2E_SEED=141))
    rc = r.wait(60)
    check(failures, rc == 0 and r.srm.exists()
          and r.srm.read_bytes() == chosen and auto.exists(),
          'session 1: exit %s, no save or .state.auto' % rc)
    if failures:
        return r, failures
    kept = auto.read_bytes()
    target = r.dir / 'save-target'
    r.srm.rename(target)
    try:
        r.srm.symlink_to(os.path.relpath(target, r.srm.parent))
    except OSError as exc:
        # Some Windows runners lack symlink support or privileges.
        if not WINDOWS or getattr(exc, 'winerror', None) not in (1, 5, 50, 1314):
            raise
        target.rename(r.srm)
        target = None
    # The relaunch runs in this process: its core touches nothing
    r.start(args, cfg, 1000000, r.env(
        SAVE_E2E_TOUCH_FRAME=30, SAVE_E2E_SEED=142, SAVE_E2E_TOUCH_ONCE=1,
        SAVE_E2E_MARK=r.dir / 'touched-2', SAVE_E2E_CALLS=calls,
        SAVE_E2E_FRAME_MS=10))
    c = Commands(r, port)

    def count(what):
        if not calls.exists():
            return 0
        return calls.read_text().split().count(what)

    def until(cond, timeout=30):
        deadline = time.time() + timeout
        while time.time() < deadline and r.proc.poll() is None:
            if cond():
                return True
            time.sleep(0.05)
        return cond()

    def menu(cmd):
        """@cmd's reply: a MENU listing, '' when none came."""
        c.send(cmd)
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                reply = c.sock.recv(65536).decode(errors='replace')
            except socket.timeout:
                continue
            if reply.startswith('MENU'):
                return reply
        return ''

    def entry(listing, label):
        """@listing's entry number whose label ends in @label, or None."""
        for line in listing.splitlines():
            parts = line.split('\t')
            if len(parts) == 3 and parts[0].isdigit() \
                    and parts[1].endswith(label):
                return parts[0].encode()
        return None

    def walk():
        """The failed step, or None once the dialog was confirmed."""
        if not c.ready():
            return 'commands not read'
        # The auto state load makes it a before-state-load copy
        if not until(lambda: r.srm.read_bytes() == current
                     and any(p.read_bytes() == chosen
                             for p in r.copies('before-state-load'))):
            return 'session 2: no copy of the first save'
        # The entry shows once the copy is listed
        deadline = time.time() + 30
        rows = None
        while rows is None and time.time() < deadline:
            listing = menu(b'MENU open')
            quick = entry(listing, 'Quick Menu')
            if quick:
                listing = menu(b'MENU a ' + quick)
            backups = entry(listing, 'Save Backups')
            if backups:
                rows = menu(b'MENU a ' + backups)
            else:
                menu(b'MENU close')
                time.sleep(0.2)
        if rows is None:
            return 'no Save Backups in the Quick Menu'
        row = entry(rows, ' - before-state-load')
        if not row:
            return 'no before-state-load row:\n' + rows
        menu(b'MENU a ' + row)
        if not until(lambda: 'Press again to use this save'
                     in menu(b'MENU show'), 5):
            return 'no confirm dialog after a on the row'
        menu(b'MENU a')
        if not until(lambda: count('load') >= 2):
            return 'no relaunch after a in the dialog'
        return None

    try:
        step = walk()
        check(failures, step is None, step or '')
        if step is None:
            check(failures, c.ready(), 'no commands after the relaunch')
            check(failures, r.srm.read_bytes() == chosen,
                  'the .srm does not hold the chosen save')
            if target is not None:
                check(failures, r.srm.is_symlink()
                      and target.read_bytes() == chosen,
                      'restore did not update the target in place')
            replaced = r.copies('replaced')
            check(failures, len(replaced) == 1
                  and replaced[0].read_bytes() == current,
                  '%d replaced copies, want 1 holding the current save'
                  % len(replaced))
            got = [count(w) for w in ('load', 'unload', 'reset',
                                      'unserialize')]
            check(failures, got == [2, 1, 0, 1],
                  'load, unload, reset, unserialize: %s, want [2, 1, 0, 1]'
                  % got)
            # Set aside, kept, so no old state loads over the chosen save
            aside = sorted((r.dir / 'states' / 'backups').glob(
                'game - * - replaced.state.auto'))
            check(failures, not auto.exists() and len(aside) == 1
                  and aside[0].read_bytes() == kept,
                  '.state.auto %s, %d replaced copies of it, want 1 '
                  'holding it' % ('still there' if auto.exists()
                                  else 'gone', len(aside)))
    finally:
        c.sock.close()
        r.kill()
        r.drain.join()
    return r, failures


def lane_rewind_after_late_fill(args, n):
    """A blob registered in play is filled from its file at the next
    frame start. A rewind after that fill does not take the core back to
    the blob it held before, and the close leaves the file as it was."""
    r = Run(args.run_dir, 'rewind_after_late_fill-%d' % n)
    failures = []
    blob_path = r.saves / 'game.blob'
    calls = r.dir / 'calls'
    blob_path.write_bytes(pattern(41, 80))
    port = free_port()
    # One state at the load, the next only 32768 frames on: the rewind
    # takes the core back to the load's state, before the fill
    cfg = r.config(network_cmd_enable='true', network_cmd_port=str(port),
                   rewind_enable='true', rewind_granularity='32768',
                   core_info_savestate_bypass='true')
    r.start(args, cfg, 20000, r.env(SAVE_E2E_SRAM=0, SAVE_E2E_BLOB=80,
                                    SAVE_E2E_BLOB_FRAME=30, SAVE_E2E_SEED=40,
                                    SAVE_E2E_FRAME_MS=10,
                                    SAVE_E2E_CALLS=calls))
    c = Commands(r, port)
    check(failures, c.ready(), 'no network commands')
    check(failures, r.wait_for(r.dir / 'touched-filled'), 'no fill')
    c.send(b'REWIND')
    check(failures, r.wait_until(lambda: calls.exists()
                                 and 'unserialize' in calls.read_text()),
          'no rewind')
    rc = c.quit()
    check(failures, rc == 0, 'retroarch exit %s' % rc)
    data = blob_path.read_bytes() if blob_path.exists() else b''
    check(failures, data == pattern(41, 80),
          'the save holds %s' % ('the formatted blob'
                                 if data == pattern(42, 80) else
                                 '%d other bytes' % len(data)))
    return r, failures


LANES = {
    'owed_copy_fails_then_kill': lane_owed_copy_fails_then_kill,
    'auto_load_ignored': lane_auto_load_ignored,
    'auto_state_policy': lane_auto_state_policy,
    'auto_state_same': lane_auto_state_same,
    'symlink_save_kept': lane_symlink_save_kept,
    'content_switch_auto_save': lane_content_switch_auto_save,
    'autosave_full_disk': lane_autosave_full_disk,
    'autosave_kill_mid_write': lane_autosave_kill_mid_write,
    'no_rewrite_at_launch': lane_no_rewrite_at_launch,
    'unreadable_backed_up': lane_unreadable_backed_up,
    'late_core_backed_up': lane_late_core_backed_up,
    'late_core_autosaved': lane_late_core_autosaved,
    'noload_save_backed_up': lane_noload_save_backed_up,
    'explicit_save_copies': lane_explicit_save_copies,
    'explicit_save_copy_fails': lane_explicit_save_copy_fails,
    'explicit_save_blob_absent_rtc': lane_explicit_save_blob_absent_rtc,
    'explicit_save_hold_fails': lane_explicit_save_hold_fails,
    'explicit_save_held_and_memory': lane_explicit_save_held_and_memory,
    'cut_copy_old_core': lane_cut_copy_old_core,
    'recovery_announced': lane_recovery_announced,
    'recovery_announced_after_write': lane_recovery_announced_after_write,
    'state_load_copy': lane_state_load_copy,
    'retention_setting': lane_retention_setting,
    'changed_elsewhere': lane_changed_elsewhere,
    'flush_points': lane_flush_points,
    'nosave_netplay_disconnect': lane_nosave_netplay_disconnect,
    'windows_locked_close': lane_windows_locked_close,
    'config_keeps_folder': lane_config_keeps_folder,
    'folder_check_each_load': lane_folder_check_each_load,
    'folder_check_override': lane_folder_check_override,
    'folder_off_recovers': lane_folder_off_recovers,
    'folder_off_unchanged': lane_folder_off_unchanged,
    'folder_off_session': lane_folder_off_session,
    'relative_paths': lane_relative_paths,
    'relative_config_no_folder': lane_relative_config_no_folder,
    'relative_default_config': lane_relative_default_config,
    'archive_member_old_folder': lane_archive_member_old_folder,
    'archive_member_old_folder_item': lane_archive_member_old_folder_item,
    'archive_member_same_name': lane_archive_member_same_name,
    'archive_member_same_name_7z': lane_archive_member_same_name_7z,
    'archive_member_climbs': lane_archive_member_climbs,
    'quit_after_held_state': lane_quit_after_held_state,
    'unload_after_held_state': lane_unload_after_held_state,
    'load_after_held_state': lane_load_after_held_state,
    'close_while_held': lane_close_while_held,
    'quit_during_unload': lane_quit_during_unload,
    'quit_during_unload_override': lane_quit_during_unload_override,
    'unload_override_kept': lane_unload_override_kept,
    'unload_override_after_held': lane_unload_override_after_held,
    'unload_bypass_after_held': lane_unload_bypass_after_held,
    'find_hold_main_loop': lane_find_hold_main_loop,
    'find_hold_max_frames': lane_find_hold_max_frames,
    'session_max_frames': lane_session_max_frames,
    'find_sibling_core': lane_find_sibling_core,
    'find_archive_member_cap': lane_find_archive_member_cap,
    'find_archive_member_loose': lane_find_archive_member_loose,
    'fallback_return_offer': lane_fallback_return_offer,
    'use_this_save': lane_use_this_save,
    'rewind_after_late_fill': lane_rewind_after_late_fill,
}
HELD_LANES = ('autosave_kill_mid_write', 'quit_after_held_state',
              'unload_after_held_state', 'load_after_held_state',
              'quit_during_unload', 'quit_during_unload_override',
              'unload_override_after_held', 'unload_bypass_after_held',
              'recovery_announced_after_write', 'find_hold_main_loop',
              'find_hold_max_frames', 'session_max_frames')
# Lanes a build without threads cannot pass: most wait for the interval
# autosave, which only a build with threads has.
THREAD_LANES = {'find_hold_main_loop', 'find_hold_max_frames',
                'session_max_frames',
                'archive_member_old_folder_item', 'archive_member_same_name',
                'archive_member_same_name_7z', 'archive_member_climbs',
                'auto_load_ignored', 'late_core_autosaved',
                'load_after_held_state', 'owed_copy_fails_then_kill',
                'quit_after_held_state', 'quit_during_unload',
                'quit_during_unload_override', 'relative_default_config',
                'relative_paths', 'symlink_save_kept',
                'unload_after_held_state', 'unload_bypass_after_held',
                'unload_override_after_held', 'use_this_save'}
# Lanes that need Windows, and the ones Windows cannot run.
WINDOWS_LANES = {'windows_locked_close'}
POSIX_LANES = {'autosave_full_disk', 'autosave_kill_mid_write',
               'symlink_save_kept', 'owed_copy_fails_then_kill',
               'no_rewrite_at_launch', 'unreadable_backed_up',
               'explicit_save_copies', 'folder_check_each_load',
               'folder_check_override', 'folder_off_recovers',
               'folder_off_unchanged', 'folder_off_session',
               'relative_default_config', 'archive_member_same_name_7z',
               'fallback_return_offer'} | set(HELD_LANES)


def has_threads(args):
    """The binary's --features lists threads only when built with them."""
    r = Run(args.run_dir, 'features')
    out = subprocess.run([str(args.retroarch), '--features'], cwd=r.dir,
                         env=r.env(), stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         timeout=60).stdout.decode(errors='replace')
    shutil.rmtree(r.dir)
    return 'Threading support: yes' in out


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--retroarch', required=True, type=Path)
    p.add_argument('--run-dir', required=True, type=Path)
    p.add_argument('--core', type=Path, default=HERE / (
        'save_e2e_core.dll' if WINDOWS else 'save_e2e_core.so'))
    p.add_argument('--shim', type=Path, default=HERE / 'stall_shim.so')
    p.add_argument('--item-core', type=Path, default=HERE / (
        'save_core.dll' if WINDOWS else 'save_core.so'))
    p.add_argument('--lane', action='append', choices=sorted(LANES))
    p.add_argument('--runs', type=int, default=1)
    p.add_argument('--frames', type=int, default=0,
                   help='no_rewrite_at_launch frames (10 ms each)')
    p.add_argument('--keep', action='store_true',
                   help='keep passing run folders')
    args = p.parse_args()
    args.retroarch = args.retroarch.resolve()
    args.core = args.core.resolve()
    args.shim = args.shim.resolve()
    args.item_core = args.item_core.resolve()
    args.run_dir = args.run_dir.resolve()
    lanes = [l for l in args.lane or sorted(LANES)
             if l not in (POSIX_LANES if WINDOWS else WINDOWS_LANES)]
    need = [args.retroarch, args.core]
    if set(HELD_LANES) & set(lanes):
        need.append(args.shim)
    if 'archive_member_old_folder_item' in lanes:
        need.append(args.item_core)
    for f in need:
        if not f.exists():
            p.error('%s not found' % f)
    if THREAD_LANES & set(lanes) and not has_threads(args):
        for lane in sorted(THREAD_LANES & set(lanes)):
            print('SKIP %s: %s has no threads' % (lane, args.retroarch))
        lanes = [l for l in lanes if l not in THREAD_LANES]
    bad = 0
    for lane in lanes:
        for n in range(args.runs):
            r, failures = LANES[lane](args, n)
            taken = port_taken(r) if failures else None
            if taken:
                failures = [taken]
            if failures:
                bad += 1
                print('FAIL %s run %d: %s (%s)' % (lane, n,
                                                  '; '.join(failures), r.dir))
            else:
                print('pass %s run %d' % (lane, n))
                if not args.keep:
                    shutil.rmtree(r.dir)
    print('%d of %d runs failed' % (bad, len(lanes) * args.runs))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
