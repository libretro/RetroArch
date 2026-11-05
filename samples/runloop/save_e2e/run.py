#!/usr/bin/env python3
"""Save lanes against a built retroarch binary (Linux).

Null drivers, no display, audio off, every folder RetroArch uses and
XDG_CONFIG_HOME/HOME inside a fresh run folder per run.  Build the core
and the shim first: make -C samples/runloop/save_e2e.

  run.py --retroarch ./retroarch --run-dir <dir> [--lane L] [--runs N]
"""
import argparse
import os
import resource
import shutil
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SIZE = 8192
DIRS = ('saves', 'states', 'system', 'assets', 'config', 'remaps',
        'playlists', 'cache', 'screenshots', 'thumbnails', 'logs', 'home',
        'xdg-config', 'xdg-data', 'xdg-cache', 'xdg-state')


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

    def config(self, **extra):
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
            'autosave_interval': '1', 'save_file_compression': 'false',
        }
        values.update(extra)
        cfg = d / 'retroarch.cfg'
        cfg.write_text(''.join('%s = "%s"\n' % (k, v)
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
        env.update({k: str(v) for k, v in extra.items()})
        return env

    def start(self, args, cfg, frames, env, prefix=(), preexec=None):
        cmd = list(prefix) + [str(args.retroarch), '--config', str(cfg),
                              '-L', str(args.core), str(self.content),
                              '--max-frames=%d' % frames, '-v']
        self.proc = subprocess.Popen(cmd, cwd=self.dir, env=env,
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
            for chunk in iter(lambda: self.proc.stdout.read(4096), b''):
                f.write(chunk)

    def wait(self, timeout):
        try:
            rc = self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.kill()
            rc = None
        self.drain.join()
        return rc

    def kill(self):
        """SIGKILL our own recorded pid, nothing else."""
        if self.proc.poll() is None:
            os.kill(self.proc.pid, signal.SIGKILL)
        self.proc.wait()

    def temps(self):
        return sorted(p.name for p in self.saves.iterdir()
                      if p.name.endswith('.tmp'))


def check(failures, cond, what):
    if not cond:
        failures.append(what)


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
    cfg = r.config(save_file_compression='true')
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


LANES = {
    'autosave_full_disk': lane_autosave_full_disk,
    'autosave_kill_mid_write': lane_autosave_kill_mid_write,
    'no_rewrite_at_launch': lane_no_rewrite_at_launch,
}


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--retroarch', required=True, type=Path)
    p.add_argument('--run-dir', required=True, type=Path)
    p.add_argument('--core', type=Path, default=HERE / 'save_e2e_core.so')
    p.add_argument('--shim', type=Path, default=HERE / 'stall_shim.so')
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
    args.run_dir = args.run_dir.resolve()
    for f in (args.retroarch, args.core, args.shim):
        if not f.exists():
            p.error('%s not found' % f)
    lanes = args.lane or sorted(LANES)
    bad = 0
    for lane in lanes:
        for n in range(args.runs):
            r, failures = LANES[lane](args, n)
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
