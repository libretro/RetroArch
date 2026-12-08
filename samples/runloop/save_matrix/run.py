#!/usr/bin/env python3
"""Check synthetic save scenarios against a linked RetroArch frontend."""

import argparse
import json
import os
import re
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from contextlib import nullcontext
from dataclasses import dataclass, field, replace
from fnmatch import fnmatchcase
from pathlib import Path, PurePosixPath

from native_sharing import NativeSharing, native_windows

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from save_e2e.run import Run, free_port, pattern

RECOVERY_DIRS = ('config/recovery', 'xdg-config/retroarch/config/recovery',
                 'xdg-config/retroarch/recovery', 'appdata/recovery')
ARTIFACT_ROOTS = ('saves', 'system', 'content', *RECOVERY_DIRS)
VIRTUAL_ROOTS = {'s': 'saves', 'sys': 'system', 'c': 'content'}
TIMEOUT = 45
SAVE_FILES_REPLIES = {
    'ok': b'OK\n',
    'memory': b"SAVE_FILES ERROR couldn't save a save file; progress kept in memory only",
}
SAVE_FILES_COMMAND_ERROR = '[ERROR] [Command] Command "" failed.'
UNLOAD_HELD = '[smc] unload gate held'
UNLOAD_RELEASED = '[smc] unload gate released'
UNLOAD_TIMED_OUT = '[smc] unload gate timed out'
CORE_GATE_KILL_STATUS = 73 if os.name == 'nt' else -signal.SIGKILL


def rows(table):
    result = {}
    for number, raw in enumerate(table.read_text().splitlines(), 1):
        line = raw.partition('#')[0].strip()
        if not line:
            continue
        words = line.split()
        if words[0] == 'row':
            if len(words) < 3 or not re.fullmatch(r'[a-z0-9][a-z0-9_-]*', words[1]):
                raise ValueError(f'{table}:{number}: invalid row header')
            name = words[1]
            if name in result:
                raise ValueError(f'{table}:{number}: duplicate row {name}')
            result[name] = (set(words[2:]), [])
        elif result:
            result[name][1].append(line)
        else:
            raise ValueError(f'{table}:{number}: content outside a row')
    return result


def artifact_path(text):
    path = PurePosixPath(text)
    if ('\\' in text or ':' in text or '..' in path.parts
            or not any(path.is_relative_to(root) and path != PurePosixPath(root)
                       for root in (*ARTIFACT_ROOTS, 'recovery'))):
        raise ValueError(f'not a save artifact path: {text}')
    return path


def shared_path(text, name):
    root, _, relative = text.removeprefix('/').partition('/')
    if not text.startswith('/') or root not in VIRTUAL_ROOTS:
        raise ValueError(f'unknown virtual artifact root: {text}')
    return f'{VIRTUAL_ROOTS[root]}/{relative.replace("{row}", name)}'


def fnv1a(data):
    value = 2166136261
    for byte in data:
        value = (value ^ byte) * 16777619 & 0xffffffff
    return value


@dataclass(frozen=True)
class Image:
    item: str
    generation: int
    segments: tuple
    path: PurePosixPath
    prefix: int = 0

    @classmethod
    def parse(cls, text, partial=False):
        item, generation, sizes, *rest = text.split(None, 4 if partial else 3)
        sizes = tuple(map(int, sizes.split(',')))
        generation = int(generation)
        if (not 0 <= generation <= 0xffffffff or len(sizes) > 4
                or any(not 0 <= n <= 0xffffffff for n in sizes)
                or not sum(sizes)):
            raise ValueError(f'invalid image layout or generation for {item}')
        if partial:
            prefix, path = rest
            prefix = int(prefix)
            if not 0 < prefix < sum(sizes):
                raise ValueError(f'invalid partial image length for {item}')
        else:
            path, = rest
            prefix = 0
        return cls(item, generation, sizes, artifact_path(path), prefix)

    def bytes(self, seed):
        item_hash = fnv1a(self.item.encode('utf-8'))
        image = bytearray()
        for index, size in enumerate(self.segments):
            value = (seed ^ item_hash ^ (self.generation * 2654435761)
                     ^ (index << 24)) & 0xffffffff
            if size >= 16:
                image.extend(struct.pack('<2sBBIII', b'SM', index, 1,
                                         item_hash, self.generation, size))
                size -= 16
            image.extend(pattern(value, size))
        return image[:self.prefix] if self.prefix else image


@dataclass
class Scenario:
    source: list = field(default_factory=list)
    initial: list = field(default_factory=list)
    images: dict = field(default_factory=dict)
    held_images: dict = field(default_factory=dict)
    before_save_images: dict = field(default_factory=dict)
    unload_image: Image = None
    capture_image: Image = None
    save_wait: PurePosixPath = None
    drain: PurePosixPath = None
    restart_images: dict = field(default_factory=dict)
    loads: dict = field(default_factory=dict)
    initial_log: list = field(default_factory=list)
    restart_log: list = field(default_factory=list)
    receipts: list = field(default_factory=list)
    hold: PurePosixPath = None
    release: str = ''
    unreadable_notice: str = ''
    errors: int = None
    seed: int = 0
    stop: tuple = ()
    protect_content: bool = False
    read_only_restart: bool = False
    strict_artifacts: bool = False
    restart_unchanged: PurePosixPath = None
    cuts: list = field(default_factory=list)

    @classmethod
    def parse(cls, name, lines):
        case = cls()
        for line in lines:
            command, _, value = line.replace('\t', ' ').partition(' ')
            if command == 'pre':
                kind, args = value.split(None, 1)
                if kind in ('put', 'file'):
                    target, item, generation, sizes = args.split()
                    path = (f'saves/{name}.{target}' if kind == 'put'
                            else shared_path(target, name))
                    args = f'{item} {generation} {sizes} {path}'
                elif kind != 'image':
                    raise ValueError(f'unsupported precondition: {line}')
                image = Image.parse(args)
                if '*' in str(image.path) or image.path.parts[0] == 'recovery':
                    raise ValueError(f'precondition needs a literal path: {image.path}')
                case.initial.append(image)
            elif command == 'cut':
                boundary, generation = value.split()
                case.cuts.append((boundary, int(generation)))
            elif command == 'expect':
                kind, _, args = value.lstrip().partition(' ')
                args = args.lstrip()
                if not kind:
                    raise ValueError('empty expectation')
                if kind in ('register', 'absent') or (
                        kind == 'l1'
                        and args.startswith(('image ', 'retired-write '))):
                    continue
                if all(
                    re.fullmatch(r'(undo|rec|notices|errs|faults)=\d+', field)
                    for field in value.split()
                ):
                    for field in value.split():
                        key, _, count = field.partition('=')
                        if key == 'errs':
                            if case.errors is not None:
                                raise ValueError('duplicate error count')
                            case.errors = int(count)
                    continue
                linked_only = kind == 'l3'
                if linked_only:
                    kind, args = args.split(None, 1)
                held = kind == 'image' and args.startswith('held ')
                before_save = kind == 'image' and args.startswith('before-save ')
                if kind == 'image' and args.startswith(
                        ('close /', 'kill /', 'held /', 'before-save /')):
                    _, path, item, generation, sizes = args.split()
                    args = f'{item} {generation} {sizes} {shared_path(path, name)}'
                elif held:
                    args = args.removeprefix('held ')
                elif before_save:
                    args = args.removeprefix('before-save ')
                if kind in ('image', 'partial'):
                    image = Image.parse(args, partial=kind == 'partial')
                    images = (case.before_save_images if before_save else
                              case.held_images if held else case.images)
                    if image.path in images:
                        raise ValueError(f'duplicate image path: {image.path}')
                    images[image.path] = image
                elif linked_only and kind == 'restart-image':
                    image = Image.parse(args)
                    if (image.path.parent != PurePosixPath('saves/backups')
                            or image.path in case.restart_images):
                        raise ValueError(f'invalid restart backup path: {image.path}')
                    case.restart_images[image.path] = image
                elif linked_only and kind == 'unload-image' and case.unload_image is None:
                    case.unload_image = Image.parse(args)
                elif linked_only and kind == 'capture-image' and case.capture_image is None:
                    case.capture_image = Image.parse(args)
                elif kind == 'load':
                    item, generation, *paths = args.split()
                    if item in case.loads:
                        raise ValueError(f'duplicate restart observation for {item}')
                    path = None
                    if paths:
                        target, = paths
                        path = artifact_path(shared_path(target, name))
                    case.loads[item] = (generation, path)
                elif kind == 'drain' and case.drain is None:
                    case.drain = artifact_path(shared_path(args, name))
                elif kind == 'unreadable-notice' and args and not case.unreadable_notice:
                    case.unreadable_notice = args
                elif kind == 'content' and not args:
                    case.protect_content = True
                elif kind == 'initial-log':
                    case.initial_log.append(args)
                elif kind == 'restart-log':
                    case.restart_log.append(args)
                elif (linked_only and kind == 'restart-mode' and args == 'load-nosave'
                      and not case.read_only_restart):
                    case.read_only_restart = True
                elif (linked_only and kind == 'artifacts' and args == 'strict'
                      and not case.strict_artifacts):
                    case.strict_artifacts = True
                elif linked_only and kind == 'restart-unchanged' and not case.restart_unchanged:
                    case.restart_unchanged = artifact_path(shared_path(args, name))
                elif linked_only and kind == 'hold' and not case.hold:
                    case.hold = artifact_path(args)
                    if not case.hold.name.endswith('.auto.tmp'):
                        raise ValueError(f'expected a named autosave temp: {case.hold}')
                elif linked_only and kind == 'release' and args and not case.release:
                    case.release = args
                elif linked_only and kind == 'save-files':
                    status, marker = args.split(None, 1)
                    if status not in SAVE_FILES_REPLIES:
                        raise ValueError(f'unknown SAVE_FILES receipt: {status}')
                    case.receipts.append((status, marker))
                elif linked_only and kind == 'save-wait' and not case.save_wait:
                    if any(char in args for char in '*?['):
                        raise ValueError('save-wait needs a literal path')
                    case.save_wait = artifact_path(shared_path(args, name))
                elif kind == 'stop' and not case.stop:
                    method, _, point = args.partition(' ')
                    if method == 'receipt' and not point:
                        case.stop = (method, None)
                    elif method in ('stall', 'recovery'):
                        case.stop = (method, artifact_path(point))
                    elif method in ('close', 'kill', 'unload', 'capture-blob', 'legacy-load'):
                        case.stop = (method, int(point))
                    else:
                        raise ValueError(f'unknown stop method: {method}')
                else:
                    raise ValueError(f'unsupported or duplicate expectation: {line}')
            else:
                case.source.append(line)
                if command == 'seed':
                    case.seed = int(value, 0)
        if not case.stop or not case.images or not case.loads:
            raise ValueError('expected a stop, complete save images and restart loads')
        if case.restart_unchanged:
            path = case.restart_unchanged
            image = case.images.get(path)
            if (not image or image.prefix or path in case.restart_images or path == case.hold
                    or any(char in str(path) for char in '*?[')):
                raise ValueError(f'restart-unchanged needs a complete image at a literal path: {path}')
        for path, image in case.restart_images.items():
            original = case.images.get(path)
            if (not original or original.prefix or image.item != original.item
                    or image.segments != original.segments
                    or image.generation == original.generation):
                raise ValueError(f'restart backup needs a different image at a checked path: {path}')
        method, point = case.stop
        if case.hold:
            if not ((method == 'close' and (case.release in case.initial_log
                           or case.release == f'[smc] shutdown frame {point}'))
                    or (method in ('kill', 'receipt') and not case.release
                        and case.hold in case.images)):
                raise ValueError('hold needs a close release marker or a kill temp image')
        elif case.release:
            raise ValueError('release needs a hold')
        if case.held_images and (case.hold not in case.held_images
                                 or method != 'close'
                                 or case.release != f'[smc] shutdown frame {point}'):
            raise ValueError('held images need a held temp and release at shutdown')
        if case.drain and (case.drain != case.hold or case.drain not in case.held_images):
            raise ValueError('drain must name the exact held temp at shutdown')
        if method == 'receipt':
            markers = [marker for _, marker in case.receipts]
            if not markers or len(set(markers)) != len(markers):
                raise ValueError('receipt stop needs distinct SAVE_FILES markers')
            if markers != [marker for marker in case.initial_log if marker in markers]:
                raise ValueError('SAVE_FILES markers must appear in the initial log expectations in order')
        elif case.receipts:
            raise ValueError('SAVE_FILES needs a receipt stop')
        if case.before_save_images:
            if len(case.receipts) != 1:
                raise ValueError('before-save images need one receipt')
            if case.hold and case.hold not in case.before_save_images:
                raise ValueError('before-save images need the held temp')
        if case.save_wait and case.save_wait not in case.before_save_images:
            raise ValueError('save-wait needs a before-save image at the named path')
        if case.stop[0] == 'stall':
            partial = case.images.get(case.stop[1])
            if not partial or not partial.prefix:
                raise ValueError('stall must expect the partial temporary file')
        if case.stop[0] == 'recovery':
            recovery = case.images.get(case.stop[1])
            if not recovery or recovery.prefix or recovery.path.parts[0] != 'recovery':
                raise ValueError('recovery stop must expect a complete fallback image')
        if (method == 'unload') != (case.unload_image is not None):
            raise ValueError('unload stop needs a distinct unload image')
        if (method == 'capture-blob') != (case.capture_image is not None):
            raise ValueError('BLOB capture stop needs a distinct captured image')
        return case

    def restart(self):
        return ['restart', *(line for line in self.source
                  if line.split()[0] not in ('at', 'every', 'frames')), 'frames 2']


def child_env(run, wine_prefix, **extra):
    env = run.env(**extra)
    # No inherited test interposition or Wine server from another run.
    for key in list(env):
        if key.startswith(('SAVE_E2E_', 'SAVE_MATRIX_', 'WINE')) and key not in extra:
            del env[key]
    if wine_prefix:
        env.update(WINEPREFIX=str(wine_prefix), WINEDEBUG='-all')
    return env


def require_marker(log, marker):
    hits = [i for i, line in enumerate(log.splitlines()) if line.endswith(marker)]
    if not hits:
        raise ValueError(f'missing {marker}')
    if len(hits) != 1:
        raise ValueError(f'repeated {marker}')
    return hits[0]


def wait_live(proc, reached, point):
    deadline = time.monotonic() + TIMEOUT
    while proc.poll() is None:
        if reached() and proc.poll() is None:
            return
        if time.monotonic() >= deadline:
            raise ValueError(f'frontend did not reach {point}')
        time.sleep(0.01)
    raise ValueError(f'frontend exited before {point}')


def terminate_core_gate(proc):
    if os.name != 'nt':
        proc.kill()
        return

    import _winapi

    # Popen.kill() can accept an already-dead process's exit status 1.
    try:
        _winapi.TerminateProcess(proc._handle, CORE_GATE_KILL_STATUS)
    except PermissionError:
        # Let the caller report the child's real exit and any watchdog marker.
        # A failed termination cannot be credited with the reserved status.
        if proc.poll() in (None, CORE_GATE_KILL_STATUS):
            raise


def launch_command(ra, core, run, wine_prefix, interval, network, *,
                   read_only=False, unbounded=False, log_file=None):
    def path_format(path):
        return 'Z:' + path.as_posix() if wine_prefix else str(path)

    cfg = run.config(path_format=path_format, autosave_interval=str(interval),
                     video_vsync='false', audio_sync='false',
                     load_dummy_on_core_shutdown='false', **network)
    argv = [str(ra), '--config', path_format(cfg), '-L', path_format(core),
            path_format(run.content)]
    if not unbounded:
        argv.append('--max-frames=10000')
    argv.append('-v')
    if read_only:
        argv.append('--sram-mode=load-nosave')
    if log_file is not None:
        argv.extend(('--log-file', path_format(log_file)))
    if wine_prefix:
        argv.insert(0, 'wine')
    return argv


def launch(ra, core, run, wine_prefix, label, *, interval=0, shim=None, stall=None,
           recovery=None, hold=None, release='', receipts=(), check_held=None,
           drain=False, check_before_save=None, receipt_error=False,
           wait_after_save=None, script=None,
           cut_marker=None, landed=False, read_only=False, rename_target=None,
           file_log=False, check_core_gate=None, release_gate=False,
           gate_kind='unload', gate_save_after=None, check_gate_save=None):
    log = run.dir / f'{label}.log'
    network = {}
    if receipts or gate_save_after:
        port = free_port()
        network.update(network_cmd_enable='true', network_cmd_port=str(port),
                       network_cmd_bind_address='127.0.0.1')
    argv = launch_command(ra, core, run, wine_prefix, interval, network,
                          read_only=read_only, unbounded=bool(gate_save_after),
                          log_file=log if file_log else None)
    extra = {}
    if script:
        extra['SAVE_MATRIX_SCRIPT'] = 'Z:' + script.as_posix() if wine_prefix else script
    if gate_kind != 'unload':
        extra['SAVE_MATRIX_CALLBACK_WITNESS'] = gate_kind
    if check_core_gate:
        gate_release = run.dir / f'release-{gate_kind}'
        key = ('SAVE_MATRIX_UNLOAD_RELEASE' if gate_kind == 'unload'
               else 'SAVE_MATRIX_CALLBACK_RELEASE')
        extra[key] = 'Z:' + gate_release.as_posix() if wine_prefix else gate_release
    if stall or hold:
        mark = run.dir / (f'{label}.stalled' if cut_marker else 'stalled')
        extra.update(LD_PRELOAD=shim, SAVE_E2E_STALL_MARK=mark)
        extra['SAVE_E2E_STALL' if stall else 'SAVE_E2E_RENAME_STALL'] = run.dir / (stall or hold)
        if rename_target:
            extra['SAVE_E2E_RENAME_TARGET'] = run.dir / rename_target
        if release:
            release_file = run.dir / 'release-writer'
            extra['SAVE_E2E_STALL_RELEASE'] = release_file
        if drain:
            join_mark = run.dir / 'join-writer'
            extra['SAVE_E2E_JOIN_MARK'] = join_mark
        if landed:
            extra['SAVE_E2E_RENAME_LANDED'] = '1'
    env = child_env(run, wine_prefix, **extra)
    output = run.dir / f'{label}.stdout' if file_log else log
    with output.open('wb') as stream, subprocess.Popen(
            argv, cwd=run.content.parent, env=env, stdin=subprocess.DEVNULL,
            stdout=stream, stderr=subprocess.STDOUT) as proc:
        try:
            if check_core_gate:
                gate_held = f'[smc] {gate_kind} gate held'

                def logged(text):
                    return any(line.endswith(text) for line in
                               log.read_text(errors='replace').splitlines())

                connection = socket.socket(socket.AF_INET, socket.SOCK_DGRAM) \
                    if gate_save_after else nullcontext()
                with connection as client:
                    if gate_save_after:
                        client.connect(('127.0.0.1', port))
                        client.settimeout(TIMEOUT)
                        wait_live(proc, lambda: logged(gate_save_after) or logged(gate_held),
                                  gate_save_after)
                        if logged(gate_held):
                            raise ValueError(f'{gate_held} before {gate_save_after}')
                        client.send(b'SAVE_FILES')
                    wait_live(proc, lambda: logged(gate_held), f'the core {gate_kind} gate')
                    check_core_gate(log.read_text(errors='replace'))
                    if release_gate:
                        gate_release.touch()
                        if gate_save_after:
                            try:
                                reply = client.recv(4096)
                            except OSError as error:
                                raise ValueError(f'SAVE_FILES after {gate_held}: {error}') from error
                            if reply != SAVE_FILES_REPLIES['ok']:
                                raise ValueError(f'SAVE_FILES after {gate_held}: {reply!r}')
                            check_gate_save(log.read_text(errors='replace'))
                    if not release_gate or gate_save_after:
                        terminate_core_gate(proc)
            elif stall:
                wait_live(proc, mark.is_file, 'the write barrier')
                proc.kill()
            elif recovery:
                wait_live(proc, recovery, 'the complete recovery image')
                proc.kill()
            elif cut_marker:
                wait_live(proc, mark.is_file, f'the rename barrier for {hold}')
                wait_live(proc, lambda: any(
                    line.endswith(cut_marker) for line in
                    log.read_text(errors='replace').splitlines()), cut_marker)
                proc.kill()
            elif receipts:
                def logged(text):
                    return any(line.endswith(text) for line in
                               log.read_text(errors='replace').splitlines())

                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.connect(('127.0.0.1', port))
                    client.settimeout(TIMEOUT)
                    for receipt, marker in receipts:
                        wait_live(proc, lambda: logged(marker), marker)
                        if check_before_save:
                            if hold:
                                wait_live(proc, mark.is_file, f'the rename barrier for {hold}')
                            check_before_save(proc)
                        client.send(b'SAVE_FILES')
                        try:
                            reply = client.recv(4096)
                        except OSError as error:
                            raise ValueError(f'SAVE_FILES after {marker}: {error}') from error
                        if reply != SAVE_FILES_REPLIES[receipt]:
                            raise ValueError(f'SAVE_FILES after {marker}: expected '
                                             f'{SAVE_FILES_REPLIES[receipt]!r}, got {reply!r}')
                        if receipt_error:
                            wait_live(proc, lambda: logged(SAVE_FILES_COMMAND_ERROR),
                                      SAVE_FILES_COMMAND_ERROR)
                if wait_after_save:
                    wait_live(proc, wait_after_save, 'SAVE_FILES completion')
                terminate_core_gate(proc)
            elif release:
                def ready():
                    return mark.is_file() and any(
                        line.endswith(release) for line in log.read_text(errors='replace').splitlines())

                wait_live(proc, ready, release)
                if drain:
                    wait_live(proc, join_mark.is_file, f'close join of the writer held at {hold}')
                if check_held:
                    check_held()
                release_file.touch()
            status = proc.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired as error:
            raise ValueError(f'frontend timed out: {log}') from error
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=TIMEOUT)
    if hold and not mark.is_file():
        raise ValueError(f'frontend did not reach the rename barrier for {hold}')
    return status, log.read_text(errors='replace')


def save_artifacts(run, wine_prefix, *, strict=False):
    actual = {}
    roots = [(name, run.dir / name) for name in ARTIFACT_ROOTS]
    if wine_prefix:
        roots.extend(('appdata/recovery', path) for path in
                     wine_prefix.glob('drive_c/users/*/AppData/Roaming/recovery'))
    for name, root in roots:
        for path in root.rglob('*'):
            if strict and (path.is_symlink() or not (path.is_file() or path.is_dir())):
                raise ValueError(f'unexpected non-regular save artifact: {path}')
            if path == run.content or not path.is_file():
                continue
            if not strict and name in ('saves', 'content'):
                records = root / 'backups/records'
                if ((path.suffix == '.json' and path.is_relative_to(records))
                         or (path.parent == records and path.name.endswith('.json.tmp'))):
                    continue
            key = PurePosixPath(name, path.relative_to(root).as_posix())
            if key in actual:
                raise ValueError(f'duplicate save artifact path: {key}')
            actual[key] = path
    return actual


def matching_paths(expected, actual):
    parents = tuple(map(PurePosixPath, RECOVERY_DIRS)) \
        if expected.parent == PurePosixPath('recovery') else (expected.parent,)
    return [path for path in actual if path.parent in parents
            and fnmatchcase(path.name, expected.name)]


def complete_recovery(run, image, expected):
    actual = save_artifacts(run, None)
    for key in matching_paths(image.path, actual):
        try:
            if actual[key].read_bytes() == expected:
                return True
        except FileNotFoundError:
            continue
    return False


def check_images(run, images, seed, wine_prefix=None, *, restart=False, held_temp=None,
                 record=None, strict=False):
    actual = save_artifacts(run, wine_prefix, strict=strict or record is not None)
    if record is not None and actual.pop(record, None) is None:
        raise ValueError(f'missing provenance record: {record}')
    verified = {}
    for image in images.values():
        matches = matching_paths(image.path, actual)
        if not matches and restart and (image.prefix or image.path == held_temp):
            continue
        if len(matches) != 1:
            raise ValueError(f'{image.item} at {image.path}: expected one artifact, '
                             f'found {len(matches)}')
        path = actual.pop(matches[0])
        expected = image.bytes(seed)
        length = path.stat().st_size
        if length != len(expected):
            raise ValueError(f'{image.item} at {image.path}: {length} bytes; '
                             f'expected {len(expected)} for generation {image.generation}')
        if path.read_bytes() != expected:
            raise ValueError(f'{image.item} at {image.path}: wrong bytes for '
                             f'generation {image.generation}')
        verified[image.path] = path
    if actual:
        raise ValueError('unexpected save artifacts: ' + ', '.join(map(str, sorted(actual))))
    return verified


def expected_load_image(case, item, generation, path):
    images = {image.segments: image for image in case.images.values()
              if not image.prefix and image.item == item
              and (not path or image.path == path)
              and str(image.generation) == generation}
    if len(images) != 1:
        raise ValueError(f'expected one layout for {item} generation {generation}')
    return next(iter(images.values()))


def check_loaded_images(case, log, stop, root):
    for item, (generation, path) in case.loads.items():
        if path:
            marker = f'[smc] path {item} {root}/{path}'
            if require_marker(log.replace('\\', '/'), marker) >= stop:
                raise ValueError(f'path observed after checkpoint: {item}')
        if generation == 'none':
            continue
        expected = expected_load_image(case, item, generation, path).bytes(case.seed)
        marker = f'[smc] loaded bytes {item} {len(expected)} {fnv1a(expected):08x}'
        if require_marker(log, marker) >= stop:
            raise ValueError(f'load bytes observed after checkpoint: {item}')


def make_run(base, name, source):
    run = Run(base, name)
    run.content.unlink()
    run.content = run.dir / 'content' / f'{name}.smc'
    run.content.parent.mkdir()
    (run.content.parent / 'absolute').mkdir()
    run.content.write_bytes(('\n'.join(source) + '\n').encode('utf-8'))
    return run


def check_loads(case, log, stop, root):
    observations = {}
    for index, line in enumerate(log.splitlines()):
        match = re.search(r'\[smc\] loaded (\S+) (?:gen (\d+)|(none))$', line)
        if not match:
            continue
        item, generation, none = match.groups()
        if item in observations or index >= stop:
            raise ValueError(f'unexpected load observation: {line}')
        observations[item] = generation or none
    expected_loads = {}
    for item, (generation, path) in case.loads.items():
        if generation != 'none':
            image = expected_load_image(case, item, generation, path)
            if any(size < 16 for size in image.segments):
                expected_loads[item] = 'none'
                continue
        expected_loads[item] = generation
    if observations != expected_loads:
        raise ValueError(f'loaded {observations}; expected {expected_loads}')
    check_loaded_images(case, log, stop, root)


def run_row(args, base, wine_prefix, name, tags, case):
    run = make_run(base, name, case.source)
    content = run.content.read_bytes() if case.protect_content else None
    seed_time = int(time.time()) - 4 * len(case.initial)
    for index, image in enumerate(case.initial):
        path = run.dir / image.path
        if path == run.content:
            raise ValueError(f'precondition overlaps the scenario content: {image.path}')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(image.bytes(case.seed))
        modified = seed_time + index * 4
        os.utime(path, (modified, modified))
    method, point = case.stop
    stall = point if method == 'stall' else None
    recovery_ready = None
    if method == 'recovery':
        image = case.images[point]
        expected = image.bytes(case.seed)

        def recovery_ready():
            return complete_recovery(run, image, expected)

    def check_held():
        check_images(run, case.held_images, case.seed, wine_prefix)

    def check_before_save(proc):
        if case.save_wait:
            image = case.before_save_images[case.save_wait]
            expected = image.bytes(case.seed)
            path = run.dir / image.path
            wait_live(proc, lambda: path.read_bytes() == expected,
                      f'{image.path} generation {image.generation} before SAVE_FILES')
        check_images(run, case.before_save_images, case.seed, wine_prefix)

    recovery_parents = tuple(map(PurePosixPath, RECOVERY_DIRS))

    def receipt_settled():
        try:
            actual = save_artifacts(run, wine_prefix)
        except (FileNotFoundError, PermissionError):
            return False
        for key in actual:
            if key.name.endswith(('.tmp', '.auto.tmp')):
                return False
            if key.parent in recovery_parents and not any(
                    matching_paths(path, {key: actual[key]})
                    for path in case.images if path.parent == PurePosixPath('recovery')):
                return False
        return True

    receipt_error = (len(case.receipts) == 1 and case.receipts[0][0] == 'memory'
                     and case.errors is not None)
    status, log = launch(args.retroarch, args.core, run, wine_prefix, 'initial',
                         interval=int('autosave' in tags), shim=args.shim, stall=stall,
                         recovery=recovery_ready, hold=case.hold, release=case.release,
                          receipts=case.receipts,
                          check_held=check_held if case.held_images else None,
                          drain=case.drain is not None,
                          check_before_save=check_before_save if case.before_save_images else None,
                          receipt_error=receipt_error,
                          wait_after_save=receipt_settled if (method == 'receipt' and not case.hold) else None)
    windows = os.name == 'nt' or wine_prefix is not None
    if method == 'close':
        expected_status = 0
    elif method == 'receipt':
        expected_status = CORE_GATE_KILL_STATUS
    else:
        expected_status = 9 if windows else -signal.SIGKILL
    if status != expected_status:
        raise ValueError(f'{method}: frontend exited {status}; expected {expected_status}')
    if method != 'close' and '[smc] shutdown frame ' in log:
        raise ValueError('frontend began shutdown before interruption')
    if method in ('stall', 'recovery', 'receipt'):
        stop_line = len(log.splitlines())
    else:
        marker = 'shutdown' if method == 'close' else 'kill'
        stop_line = require_marker(log, f'[smc] {marker} frame {point}')
    require_marker(log, '[smc] features 0x0000000000000010')
    root = ('Z:' if wine_prefix else '') + run.dir.as_posix()
    previous = -1
    for marker in case.initial_log:
        if '{root}' in marker:
            index = require_marker(log.replace('\\', '/'), marker.replace('{root}', root))
        else:
            index = require_marker(log, marker)
        if index <= previous:
            raise ValueError(f'out of order: {marker}')
        if case.hold and index >= stop_line:
            raise ValueError(f'observed after stop: {marker}')
        previous = index
    if case.unreadable_notice:
        suffix = f'/{case.unreadable_notice}; it will be backed up before the game saves.'
        hits = [line for line in log.replace('\\', '/').splitlines()
                if "[WARN] [SRAM] Couldn't read " in line and line.endswith(suffix)]
        if len(hits) != 1:
            raise ValueError(
                f'initial: expected one unreadable notice for {case.unreadable_notice}, '
                f'got {len(hits)}')
    if receipt_error and (require_marker(log, SAVE_FILES_COMMAND_ERROR)
                          <= require_marker(log, case.receipts[0][1])):
        raise ValueError('command error appeared before SAVE_FILES')
    if case.errors is not None:
        # The dispatcher logs a failed action after sending the negative receipt.
        wanted = case.errors + int(receipt_error)
        errors = log.count('[ERROR]')
        if errors != wanted:
            raise ValueError(f'initial: expected {wanted} errors, got {errors}')
    if case.protect_content and run.content.read_bytes() != content:
        raise ValueError(f'initial: content fixture changed: {run.content}')
    verified = check_images(run, case.images, case.seed, wine_prefix,
                            strict=case.strict_artifacts)
    recovery_key = point if method == 'recovery' else None
    if any('{recovery' in marker for marker in case.restart_log) and recovery_key is None:
        candidates = [path for path in verified if path.parent == PurePosixPath('recovery')]
        if len(candidates) != 1:
            raise ValueError('restart notice needs one declared fallback recovery image')
        recovery_key = candidates[0]

    content = ('\n'.join(case.restart()) + '\n').encode('utf-8')
    run.content.write_bytes(content)
    # A byte-identical backup at the cut must not mask loading from it.
    for path, image in case.restart_images.items():
        verified[path].write_bytes(image.bytes(case.seed))
    unchanged = ()
    if case.read_only_restart:
        unchanged = verified.values()
    elif case.restart_unchanged:
        unchanged = (verified[case.restart_unchanged],)
    before_restart = {path: file_identity(path) for path in unchanged}
    status, restart_log = launch(args.retroarch, args.core, run, wine_prefix, 'restart',
                                 read_only=case.read_only_restart)
    if status:
        raise ValueError(f'restart: frontend exited {status}')
    if case.protect_content and run.content.read_bytes() != content:
        raise ValueError(f'restart: content fixture changed: {run.content}')
    require_marker(restart_log, '[smc] features 0x0000000000000010')
    shutdown = require_marker(restart_log, '[smc] shutdown frame 2')
    check_loads(case, restart_log, shutdown, root)
    for expected in case.restart_log:
        marker = expected.replace('{root}', root)
        if '{recovery' in expected:
            recovery_path = verified[recovery_key]
            marker = marker.replace('{recovery}', recovery_path.as_posix())
            marker = marker.replace('{recovery_dir}', recovery_path.parent.as_posix())
        index = require_marker(restart_log.replace('\\', '/'), marker)
        if expected.startswith(('Unsaved progress for ', 'Unsaved progress: ')) and index >= shutdown:
            raise ValueError(f'restart: recovery notice after shutdown: {marker}')
    restarted = check_images(run, case.images | case.restart_images, case.seed,
                             wine_prefix, restart=True, held_temp=case.hold,
                             strict=case.strict_artifacts)
    for path, identity in before_restart.items():
        if file_identity(path) != identity:
            raise ValueError(f'restart rewrote {path}')
    if recovery_key is not None and restarted[recovery_key] != verified[recovery_key]:
        raise ValueError(f'restart: announced recovery moved to {restarted[recovery_key]}')
    if 'benign' in tags:
        for line in (log + restart_log).splitlines():
            if any(marker in line for marker in
                   ('[ERROR]', '[smc] issue ', '[WARN] [SRAM]')):
                raise ValueError(f'benign row: {line}')


def file_identity(path):
    info = path.stat()
    return info.st_dev, info.st_ino, info.st_mtime_ns


def run_unload_cut(args, base, wine_prefix, name, tags, case):
    unload = case.unload_image
    primary = case.images.get(unload.path)
    if (case.initial or len(case.images) != 1 or 'autosave' in tags
            or not primary or primary.prefix or primary.item != unload.item
            or primary.path.parent != PurePosixPath('saves')
            or any(char in primary.path.name for char in '*?[')
            or primary.segments != unload.segments or primary.generation == unload.generation
            or case.loads != {primary.item: (str(primary.generation), primary.path)}):
        raise ValueError('unload cut needs one unseeded primary and two distinct generations')
    image = unload.bytes(case.seed)
    if image == primary.bytes(case.seed):
        raise ValueError('pre-unload and unload images must have distinct bytes')
    inspect = (f'[smc] inspect {unload.item} frame {case.stop[1]} {len(image)} '
               f'{fnv1a(image):08x} blob loads 0')
    record = PurePosixPath('saves/backups/records') / (primary.path.name + '.json')
    for phase, release in (('cut', False), ('released', True)):
        run = make_run(base / phase, name, case.source)
        root = ('Z:' if wine_prefix else '') + run.dir.as_posix()
        content = run.content.read_bytes()
        path = run.dir / primary.path
        record_path = run.dir / record
        held = None
        markers = ['[smc] features 0x0000000000000010',
                   *(marker.replace('{root}', root) for marker in case.initial_log),
                   inspect, UNLOAD_HELD]

        def check_held(log):
            nonlocal held
            require_log_order(log.replace('\\', '/'), *markers)
            if UNLOAD_RELEASED in log or '[smc] load callbacks:' in log:
                raise ValueError('core unload passed the gate before the check')
            check_images(run, case.images, case.seed, wine_prefix, record=record)
            held = (file_identity(path), file_identity(record_path), record_path.read_bytes())

        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'initial',
                             check_core_gate=check_held, release_gate=release)
        if UNLOAD_TIMED_OUT in log:
            raise ValueError(f'{phase}: core unload gate timed out (frontend exited {status})')
        expected_status = 0 if release else CORE_GATE_KILL_STATUS
        if status != expected_status:
            raise ValueError(f'{phase}: frontend exited {status}; expected {expected_status}')
        if release:
            require_log_order(log, UNLOAD_HELD, UNLOAD_RELEASED, '[smc] blob_load callbacks: 0')
        elif UNLOAD_RELEASED in log or '[smc] load callbacks:' in log:
            raise ValueError('core unload passed the gate before the kill')
        if '[ERROR]' in log or run.content.read_bytes() != content:
            raise ValueError(f'{phase}: frontend error or modified content')

        expected = unload if release else primary
        images = {expected.path: expected}
        check_images(run, images, case.seed, wine_prefix, record=record)
        persisted = (file_identity(path), file_identity(record_path), record_path.read_bytes())
        if not release and persisted != held:
            raise ValueError('save artifacts changed between the unload gate and process death')
        restart = replace(case, images=images,
                          loads={expected.item: (str(expected.generation), expected.path)})
        content = ('\n'.join(case.restart()) + '\n').encode('utf-8')
        run.content.write_bytes(content)
        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'restart',
                             read_only=True)
        if status or '[ERROR]' in log or run.content.read_bytes() != content:
            raise ValueError(f'{phase}: read-only restart failed or modified content')
        require_marker(log, '[smc] features 0x0000000000000010')
        shutdown = require_marker(log, '[smc] shutdown frame 2')
        check_loads(restart, log, shutdown, root)
        check_images(run, images, case.seed, wine_prefix, record=record)
        if (file_identity(path), file_identity(record_path), record_path.read_bytes()) != persisted:
            raise ValueError(f'{phase}: read-only restart rewrote save artifacts')


def callback_artifacts(run, case, image, wine_prefix, record=None):
    check_images(run, {image.path: image}, case.seed, wine_prefix,
                 record=record, strict=True)
    save_id = file_identity(run.dir / image.path)
    if record is None:
        return save_id
    path = run.dir / record
    return save_id, file_identity(path), path.read_bytes()


def check_callback_log(log):
    check_undo_log(log)
    if any(marker in log for marker in
           ('[SRAM] Saving ', '[SRAM] Saved successfully', '[smc] write ',
            '[smc] blob_save captured ')):
        raise ValueError('unexpected save activity')


def run_blob_capture_cut(args, base, wine_prefix, name, case):
    primary, = case.images.values()
    captured = case.capture_image
    if (case.initial or primary.path != PurePosixPath('saves', name + '.a')
            or primary.prefix or primary.generation != 1
            or captured != replace(primary, generation=2)
            or case.loads != {primary.item: ('1', primary.path)}):
        raise ValueError('BLOB capture cut needs one primary and generations 1 and 2')
    item = primary.item
    record = PurePosixPath('saves/backups/records', primary.path.name + '.json')
    feature = '[smc] features 0x0000000000000010'
    write = f'[smc] write {item} gen 2 frame 3'
    image = captured.bytes(case.seed)
    witness = f'[smc] blob_save captured {item} {len(image)} {fnv1a(image):08x}'
    held = '[smc] blob_save gate held'
    released = '[smc] blob_save gate released'
    for phase, release in (('cut', False), ('released', True)):
        run = make_run(base / phase, name, case.source)
        root = ('Z:' if wine_prefix else '') + run.dir.as_posix()
        content = run.content.read_bytes()
        saving = f'[SRAM] Saving "{root}/{primary.path}".'
        saved = f'[SRAM] Saved successfully to "{root}/{primary.path}".'
        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'bootstrap')
        if status:
            raise ValueError(f'{phase}: bootstrap exited {status}')
        require_log_order(log.replace('\\', '/'), feature, f'[smc] write {item} gen 1 frame 3',
                          f'[smc] shutdown frame {case.stop[1]}', saved)
        check_undo_log(log)
        frozen = callback_artifacts(run, case, primary, wine_prefix, record)
        provenance = json.loads(frozen[2])
        expected = {'version': 1, 'save': f'{root}/{primary.path}',
                    'content': {'crc32': f'{zlib.crc32(content):08x}',
                                'path': f'{root}/content/{name}.smc', 'size': len(content)},
                    'core': {'name': 'save_matrix', 'version': '1'},
                    'type': {'id': item, 'size': 0, 'storage': 3}}
        if not isinstance(provenance, dict):
            raise ValueError('bootstrap: invalid BLOB provenance')
        facts = {key: provenance.get(key) for key in expected}
        for part, key in ((facts, 'save'), (facts.get('content'), 'path')):
            if isinstance(part, dict) and isinstance(part.get(key), str):
                # Wine/native JSON uses Windows path separators.
                part[key] = part[key].replace('\\', '/')
        if facts != expected:
            raise ValueError(f'bootstrap: wrong BLOB provenance in {record}')

        script = run.dir / 'live.smc'
        script.write_text('\n'.join([*case.restart()[:-1], 'frames 0',
                                     f'at 3 write {item}', '']), encoding='utf-8')

        def check_live(log, published=False):
            check_undo_log(log)
            log = log.replace('\\', '/')
            markers = (feature, write, witness, held)
            if published:
                markers += (released, saving, saved)
            require_log_order(log, *markers)
            check_loads(case, log, require_marker(log, write), root)
            if (log.count('[smc] blob_save captured ') != 1
                    or '[smc] shutdown frame ' in log or '[Core] Unloading game...' in log
                    or log.count('[SRAM] Saving ') != int(published)
                    or log.count('[SRAM] Saved successfully') != int(published)
                    or log.count(released) != int(published)):
                raise ValueError('capture crossed the wrong save or close boundary')

        def check_held(log):
            check_live(log)
            if callback_artifacts(run, case, primary, wine_prefix, record) != frozen:
                raise ValueError('BLOB primary or provenance changed before capture returned')

        published = None

        def check_published(log):
            nonlocal published
            check_live(log, published=True)
            published = callback_artifacts(run, case, captured, wine_prefix, record)
            current = json.loads(published[2])
            if (not isinstance(current, dict)
                    or {k: v for k, v in current.items() if k != 'last_written'}
                    != {k: v for k, v in json.loads(frozen[2]).items() if k != 'last_written'}):
                raise ValueError('released capture changed BLOB provenance')

        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'initial',
                             script=script, check_core_gate=check_held, release_gate=release,
                             gate_kind='blob_save', gate_save_after=write,
                             check_gate_save=check_published)
        check_callback_status(status, log, 'blob_save', killed=True)
        check_live(log, published=release)
        expected_image = captured if release else primary
        persisted = published if release else frozen
        if callback_artifacts(run, case, expected_image, wine_prefix, record) != persisted:
            raise ValueError(f'{phase}: save artifacts changed before process death')

        data = expected_image.bytes(case.seed)
        first_frame = f'[smc] inspect {item} frame 1 {len(data)} {fnv1a(data):08x} blob loads 1'
        script = run.dir / 'restart.smc'
        script.write_text('\n'.join([*case.restart(), f'at 1 inspect {item}', '']),
                          encoding='utf-8')
        restart = replace(case, images={primary.path: expected_image},
                          loads={item: (str(expected_image.generation), primary.path)})
        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'restart',
                             script=script, read_only=True, gate_kind='blob_save')
        if status or run.content.read_bytes() != content:
            raise ValueError(f'{phase}: read-only restart failed or modified content')
        check_callback_log(log)
        require_log_order(log, feature, first_frame, '[smc] shutdown frame 2',
                          '[smc] blob_load callbacks: 1')
        check_loads(restart, log, require_marker(log, first_frame), root)
        if callback_artifacts(run, case, expected_image, wine_prefix, record) != persisted:
            raise ValueError(f'{phase}: read-only restart changed BLOB artifacts')


def check_callback_status(status, log, kind, *, killed):
    if f'[smc] {kind} gate timed out' in log:
        raise ValueError(f'{kind} watchdog timed out (frontend exited {status})')
    expected = CORE_GATE_KILL_STATUS if killed else 0
    if status != expected:
        raise ValueError(f'{kind}: frontend exited {status}; expected {expected}')


def run_legacy_load_cut(args, base, wine_prefix, name, case):
    legacy, = case.images.values()
    if (case.initial != [legacy] or legacy.path != PurePosixPath('system/previous.bin')
            or legacy.prefix or case.loads != {legacy.item: (str(legacy.generation), None)}):
        raise ValueError('legacy cut needs one eligible legacy source and no primary')
    item = legacy.item
    data = legacy.bytes(case.seed)
    digest = f'{len(data)} {fnv1a(data):08x}'
    before = replace(legacy, generation=0).bytes(case.seed)
    witness = f'[smc] legacy_load payload {item} index 1 {digest} into {fnv1a(before):08x}'
    held_marker = '[smc] legacy_load gate held'
    released_marker = '[smc] legacy_load gate released'
    copied = f'[smc] legacy {item} index 1 len {len(data)}'
    first_frame = f'[smc] inspect {item} frame 1 {digest} blob loads 0'
    for phase, release in (('cut', False), ('released', True)):
        run = make_run(base / phase, name, case.source)
        root = ('Z:' if wine_prefix else '') + run.dir.as_posix()
        path = run.dir / legacy.path
        path.write_bytes(data)
        content = run.content.read_bytes()
        frozen = callback_artifacts(run, case, legacy, wine_prefix)
        prefix = ('[smc] features 0x0000000000000010', '[smc] register same - -> ok',
                  f'[smc] path {item} {root}/system/primary.bin',
                  '[smc] callback legacy_load item 0 index 1', witness)
        converted = (f'[SRAM] Converted "{root}/{legacy.path}" to '
                     f'"{root}/system/primary.bin"; the old file is kept.')

        def check_phase(log, *, gated, completed):
            check_callback_log(log)
            log = log.replace('\\', '/')
            markers = prefix + ((held_marker,) if gated else ())
            if gated and completed:
                markers += (released_marker,)
            if completed:
                markers += (copied, converted, '[smc] callback loaded item 0',
                            f'[smc] loaded bytes {item} {digest}', first_frame,
                            f'[smc] shutdown frame {case.stop[1]}',
                            '[smc] load callbacks: legacy_load 1 loaded 1')
            require_log_order(log, *markers)
            if (log.count('[smc] callback legacy_load ') != 1
                    or log.count('[smc] legacy_load payload ') != 1
                    or log.count(held_marker) != int(gated)
                    or log.count(released_marker) != int(gated and completed)):
                raise ValueError('unexpected legacy callback or gate marker')
            if completed:
                check_loads(case, log, require_marker(log, first_frame), root)
            elif any(marker in log for marker in
                     ('[smc] legacy ', '[SRAM] Converted ', '[smc] callback loaded ',
                      '[smc] loaded ', '[smc] inspect ', '[smc] shutdown frame ',
                      '[Core] Unloading game...')):
                raise ValueError('legacy load passed the gate before the cut')
            if callback_artifacts(run, case, legacy, wine_prefix) != frozen:
                raise ValueError(f'{phase}: legacy source or artifact inventory changed')
            if run.content.read_bytes() != content:
                raise ValueError(f'{phase}: frontend modified content')

        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'initial',
                             read_only=True, gate_kind='legacy_load', release_gate=release,
                             check_core_gate=lambda log: check_phase(log, gated=True,
                                                                     completed=False))
        check_callback_status(status, log, 'legacy_load', killed=not release)
        check_phase(log, gated=True, completed=release)
        status, log = launch(args.retroarch, args.core, run, wine_prefix, 'restart',
                             read_only=True, gate_kind='legacy_load')
        check_callback_status(status, log, 'legacy_load', killed=False)
        check_phase(log, gated=False, completed=True)


def temp_age_proof(path):
    # The sweep compares whole seconds with a strict less-than.
    # Wait out that second without changing the writer's mtime.
    modified = path.stat().st_mtime_ns // 1_000_000_000
    delay = modified + 1 - time.time()
    if 0 < delay <= 1:
        time.sleep(delay)
    restart_after = int(time.time())
    if restart_after <= modified:
        raise ValueError('temp mtime does not precede restart')
    return f'; swept temp (mtime {modified}, restart >= {restart_after})'


def run_chain(args, base, name, case):
    run = make_run(base, name, case.source)
    primary, = case.images.values()
    temp_path = primary.path.with_name(primary.path.name + '.auto.tmp')
    record = PurePosixPath('saves/backups/records') / primary.path.relative_to('saves')
    record = record.with_name(record.name + '.json')
    script = run.dir / 'restart.smc'
    script.write_text('\n'.join(case.restart()) + '\n', encoding='utf-8')
    status, log = launch(args.retroarch, args.core, run, None, 'initial')
    if status:
        raise ValueError(f'initial: frontend exited {status}')
    require_marker(log, '[smc] features 0x0000000000000010')
    require_marker(log, f'[smc] shutdown frame {case.stop[1]}')
    check_images(run, case.images, case.seed, record=record)
    source = case.restart()[:-1]

    for boundary, generation in case.cuts:
        label = f'{generation}-{boundary}'
        step = run.dir / f'{label}.smc'
        writes = generation - primary.generation
        write_marker = f'[smc] write {primary.item} gen {generation} frame 3'
        landed = boundary == 'landed'
        marker = (f'[smc] park {primary.item} gen {generation} landed' if landed
                  else f'[smc] park {primary.item} held seen')
        park = str(generation) if landed else 'held'
        step.write_text('\n'.join([
            *source, 'frames 9000',
            *([f'at 3 write {primary.item}'] * writes),
            f'at 4 park {primary.item} {park}',
        ]) + '\n', encoding='utf-8')
        try:
            status, log = launch(args.retroarch, args.core, run, None, label,
                                 interval=1, shim=args.shim, hold=temp_path,
                                 cut_marker=marker, landed=landed, script=step)
            if status != -signal.SIGKILL or '[smc] shutdown frame ' in log:
                raise ValueError(f'expected SIGKILL before shutdown, got {status}')
            require_marker(log, '[smc] features 0x0000000000000010')
            first_write = require_marker(
                log, f'[smc] write {primary.item} gen {primary.generation + 1} frame 3')
            if require_marker(log, write_marker) >= require_marker(log, marker):
                raise ValueError('cut marker appeared before the candidate write')
            check_loads(replace(case, images={primary.path: primary},
                                loads={primary.item: (str(primary.generation), primary.path)}),
                        log, first_write, run.dir.as_posix())
            cut_images = {}
            age_proof = ''
            if landed:
                primary = replace(primary, generation=generation)
            else:
                cut_images[temp_path] = replace(primary, generation=generation,
                                                path=temp_path)
            disk = {primary.path: primary}
            verified = check_images(run, disk | cut_images, case.seed, record=record)
            if not landed:
                age_proof = temp_age_proof(verified[temp_path])
            primary_file = verified[primary.path]
            identity = file_identity(primary_file)
            status, log = launch(args.retroarch, args.core, run, None, f'{label}-restart',
                                 script=script)
            if status:
                raise ValueError(f'restart: frontend exited {status}')
            require_marker(log, '[smc] features 0x0000000000000010')
            shutdown = require_marker(log, '[smc] shutdown frame 2')
            check_loads(replace(case, images=disk,
                                loads={primary.item: (str(primary.generation), primary.path)}),
                        log, shutdown, run.dir.as_posix())
            if not landed and (run.dir / temp_path).exists():
                raise ValueError(f'restart did not sweep {temp_path}')
            check_images(run, disk, case.seed, record=record)
            if file_identity(primary_file) != identity:
                raise ValueError(f'restart changed primary identity: {primary.path}')
            print(f'     {name}: {label}, restarted generation {primary.generation}{age_proof}',
                  flush=True)
        except (ValueError, OSError, subprocess.SubprocessError) as error:
            raise ValueError(f'{label}: {error}') from error


def validate_special_expectations(lines, runner):
    for line in lines:
        words = line.split()
        if words[0] not in ('expect', 'pre', 'cut'):
            continue
        if words[0] == 'cut' and runner == 'interruption chain':
            continue
        if words[0] == 'pre' and runner == 'legacy load cut':
            continue
        if words[:2] == ['expect', 'l3']:
            words.pop(1)
        if words[0] == 'expect' and (words[1] in ('stop', 'load')
                or (words[1] == 'capture-image' and runner == 'BLOB capture cut')
                or (words[1] == 'image'
                    and words[2] not in ('held', 'before-save')
                    and not (words[2] == 'kill' and words[3].startswith('/')))):
            continue
        raise ValueError(f'{runner} does not support {line}')


def validate_chain(tags, case):
    if not {'chain', 'linux', 'shim', 'threads', 'autosave'} <= tags:
        raise ValueError('interruption chain requires Linux, shim and threaded autosave')
    if case.strict_artifacts:
        raise ValueError('interruption chain does not support expect l3 artifacts strict')
    if case.restart_unchanged:
        raise ValueError('interruption chain does not support expect l3 restart-unchanged')
    boundaries = [boundary for boundary, _ in case.cuts]
    if (len(boundaries) < 4 or boundaries != ['pre-rename', 'landed'] * (len(boundaries) // 2)
            or case.initial or case.stop[0] != 'close' or len(case.images) != 1):
        raise ValueError('chain needs one bootstrap image and at least two alternating cut pairs')
    primary, = case.images.values()
    generations = [generation for _, generation in case.cuts]
    first = primary.generation + 1
    if (case.loads != {primary.item: (str(primary.generation), primary.path)}
            or primary.prefix or not primary.path.is_relative_to('saves')
            or any(char in str(primary.path) for char in '*?[')
            or generations != list(range(first, first + len(case.cuts)))
            or generations[-1] > 0xffffffff):
        raise ValueError('chain needs a fixed primary and consecutive generations')


def validate_live_undo(tags, case):
    if (not {'live-undo', 'linux', 'shim'} <= tags
            or {'chain', 'threads', 'autosave'} & tags):
        raise ValueError('live undo cut requires a native Linux shim in either threading mode')
    if case.stop != ('close', 4) or len(case.loads) != 1 or len(case.images) != 3:
        raise ValueError('live undo cut needs a bootstrap close and three generation images')
    (item, (generation, path)), = case.loads.items()
    if (generation != '1' or not path or path.parent != PurePosixPath('saves')
            or any(char in str(path) for char in '*?[')):
        raise ValueError('live undo cut must reload generation 1 from a literal save path')
    temp = path.with_name(path.name + '.tmp')
    undo = (PurePosixPath('saves/backups') /
            f'{path.stem} - * - 0001-* - save_matrix - core-changed{path.suffix}')
    primary = case.images.get(path)
    if (not primary or len(primary.segments) != 1 or case.images != {
            path: Image(item, 1, primary.segments, path),
            undo: Image(item, 2, primary.segments, undo),
            temp: Image(item, 3, primary.segments, temp)}):
        raise ValueError('live undo cut needs full primary, core-changed undo and .tmp images')
    return primary, undo, temp


def require_log_order(log, *markers):
    previous = -1
    for marker in markers:
        index = require_marker(log, marker)
        if index <= previous:
            raise ValueError(f'out of order: {marker}')
        previous = index


def check_undo_log(log, notice=None):
    warnings = [line for line in log.splitlines() if '[WARN] [SRAM]' in line]
    if warnings != ([notice] if notice else []):
        raise ValueError(f'unexpected SRAM notices: {warnings}')
    for line in log.splitlines():
        if any(marker in line for marker in ('[ERROR]', '[smc] issue ', '(unsaved)')):
            raise ValueError(line)


def check_live_undo_phase(log, primary):
    if ('[Core] Unloading game...' in log or '[smc] load callbacks:' in log or
            f'[smc] slot 0 frame 7 binding {primary.path.name}' in log):
        raise ValueError('live undo cut reached unload')
    if '[INFO] [SRAM] Saved successfully' in log:
        raise ValueError('live undo cut reached successful replacement')


def run_live_undo(args, base, name, case, primary, undo, temp):
    run = make_run(base, name, case.source)
    root = run.dir.as_posix()
    item = primary.item
    primary_file = run.dir / primary.path
    record = PurePosixPath('saves/backups/records') / (primary.path.name + '.json')
    record_file = run.dir / record
    feature = '[smc] features 0x0000000000000010'
    disk = {primary.path: primary}
    content = run.content.read_bytes()
    status, log = launch(args.retroarch, args.core, run, None, 'bootstrap')
    if status:
        raise ValueError(f'bootstrap: frontend exited {status}')
    require_log_order(log, feature, f'[smc] write {item} gen 1 frame 3',
                      f'[smc] shutdown frame {case.stop[1]}',
                      f'[INFO] [SRAM] Saved successfully to "{primary_file}".')
    check_undo_log(log)
    check_images(run, disk, case.seed, record=record)
    primary_id = file_identity(primary_file)
    record_id = file_identity(record_file)
    record_bytes = record_file.read_bytes()
    provenance = json.loads(record_bytes)
    expected = {
        'version': 1, 'save': str(primary_file),
        'content': {'crc32': f'{zlib.crc32(content):08x}', 'path': str(run.content),
                    'size': len(content)},
        'core': {'name': 'save_matrix', 'version': '1'},
        'type': {'id': item, 'size': 0, 'storage': 3},
    }
    if not isinstance(provenance, dict) or any(
            provenance.get(key) != value for key, value in expected.items()):
        raise ValueError(f'bootstrap: wrong BLOB provenance in {record}')

    restart = case.restart()
    step = run.dir / 'cut.smc'
    step.write_text('\n'.join([
        *restart[:-1], 'frames 9000', f'at 3 write {item}', f'at 4 register type {item}',
        f'at 5 inspect {item}', f'at 6 write {item}', 'at 7 shutdown',
        'at unload inspect slot 0', '',
    ]), encoding='utf-8')
    shutdown = '[smc] shutdown frame 7'
    status, log = launch(args.retroarch, args.core, run, None, 'cut', shim=args.shim,
                         hold=temp, rename_target=primary.path, cut_marker=shutdown,
                         script=step)
    check_live_undo_phase(log, primary)
    if status != -signal.SIGKILL:
        raise ValueError(f'cut: expected SIGKILL at replacement, got {status}')
    write = f'[smc] write {item} gen 2 frame 3'
    write_at = require_marker(log, write)
    # Live SET resolves the same path again and emits its own load observations.
    incumbent = '\n'.join(log.splitlines()[:write_at])
    check_loads(replace(case, images=disk), incumbent, write_at, root)
    length, = primary.segments
    require_log_order(incumbent, f'[smc] path {item} {primary_file}',
                      f'[smc] callback blob_load item 0 len {length}',
                      f'[smc] loaded {item} gen 1')
    successor = '\n'.join(log.splitlines()[write_at:])
    second = case.images[undo].bytes(case.seed)
    digest = fnv1a(second)
    accepted = f'[smc] register type {item} -> ok'
    resolved = f'[smc] path {item} {primary_file}'
    notice = (f'[WARN] [SRAM] The save type of "{primary_file}" changed; '
              f'a copy is kept in "{run.saves / "backups"}".')
    require_log_order(log, feature, write)
    require_log_order(
        successor, write,
        f'[INFO] [SRAM] save_matrix: save item 0 "{item}" ("{item}"): '
        f'buffer, {length} bytes in 1 segment, file "{primary_file}".',
        f'[smc] SET captured {item} gen 2 frame 4', accepted,
        resolved, f'[smc] loaded {item} gen 2',
        f'[smc] loaded bytes {item} {length} {digest:08x}',
        f'[smc] inspect {item} frame 5 {length} {digest:08x} blob loads 1',
        f'[smc] write {item} gen 3 frame 6', shutdown,
        f'[INFO] [SRAM] Backed up "{primary_file}" (core-changed) before writing it.',
        notice, f'[INFO] [SRAM] Saving "{primary_file}".')
    check_undo_log(log, notice)
    verified = check_images(run, case.images, case.seed, record=record)
    if file_identity(primary_file) != primary_id:
        raise ValueError('cut replaced the bootstrap primary')
    if (record_file.read_bytes(), file_identity(record_file)) != (record_bytes, record_id):
        raise ValueError('cut changed bootstrap provenance')
    undo_file = verified[undo]
    undo_id = file_identity(undo_file)
    age_proof = temp_age_proof(verified[temp])
    script = run.dir / 'restart.smc'
    script.write_text('\n'.join(restart) + '\n', encoding='utf-8')
    status, log = launch(args.retroarch, args.core, run, None, 'restart', script=script)
    if status:
        raise ValueError(f'restart: frontend exited {status}')
    shutdown_at = require_marker(log, '[smc] shutdown frame 2')
    require_log_order(log, feature, resolved, f'[smc] callback blob_load item 0 len {length}',
                      '[smc] shutdown frame 2')
    check_loads(replace(case, images=disk), log, shutdown_at, root)
    check_undo_log(log)
    if (run.dir / temp).exists():
        raise ValueError(f'restart did not sweep {temp}')
    restarted = check_images(run, disk | {undo: case.images[undo]}, case.seed, record=record)
    if file_identity(primary_file) != primary_id:
        raise ValueError('restart changed primary identity')
    if restarted[undo] != undo_file or file_identity(undo_file) != undo_id:
        raise ValueError('restart changed undo path or identity')
    if (record_file.read_bytes(), file_identity(record_file)) != (record_bytes, record_id):
        raise ValueError('restart changed bootstrap provenance')
    print(f'     {name}: held pre-unload replacement, restarted generation 1{age_proof}',
          flush=True)


def validate_native_sharing(tags, case, lines):
    if (not {'threads', 'autosave', 'l3', 'l3-only'} <= tags
            or {'linux', 'shim', 'chain', 'live-undo', 'smoke'} & tags):
        raise ValueError('native sharing requires threaded linked Windows autosave')
    validate_special_expectations(lines, 'native sharing')
    if len(case.images) != 1 or case.stop != ('close', 4):
        raise ValueError('native sharing needs one bootstrap image and a frame-4 close')
    primary, = case.images.values()
    if (primary.generation != 1 or primary.segments != (NativeSharing.IMAGE_SIZE,)
            or primary.path.parent != PurePosixPath('saves')
            or any(char in str(primary.path) for char in '*?[')
            or case.loads != {primary.item: ('1', primary.path)}):
        raise ValueError('native sharing needs a fixed generation-1 primary')
    length, = primary.segments
    if case.source != ['smc 1', f'seed {case.seed}', 'frames 4',
                       f'item {primary.item} storage=buffer size={length}',
                       f'at 3 write {primary.item}']:
        raise ValueError('native sharing needs one uncompressed BUFFER and one bootstrap write')


def run_native_sharing(args, base, name, case):
    run = make_run(base, name, case.source)
    primary, = case.images.values()
    disk = case.images
    new = replace(primary, generation=2)
    published = {primary.path: new}
    primary_file = (run.dir / primary.path).resolve()
    record = PurePosixPath('saves/backups/records') / (primary.path.name + '.json')
    content = run.content.read_bytes()
    feature = '[smc] features 0x0000000000000010'
    status, log = launch(args.retroarch, args.core, run, None, 'bootstrap', file_log=True)
    if status:
        raise ValueError(f'bootstrap: frontend exited {status}')
    require_log_order(log, feature, f'[smc] write {primary.item} gen 1 frame 3',
                      '[smc] shutdown frame 4')
    check_images(run, disk, case.seed, record=record)
    identity = file_identity(primary_file)
    record_file = run.dir / record
    provenance = json.loads(record_file.read_bytes())
    length, = primary.segments
    if not isinstance(provenance, dict) or any(
            provenance.get(key) != value for key, value in {
                'version': 1, 'save': str(primary_file),
                'content': {'crc32': f'{zlib.crc32(content):08x}', 'path': str(run.content),
                            'size': len(content)},
                'core': {'name': 'save_matrix', 'version': '1'},
                'type': {'id': primary.item, 'size': length, 'storage': 2},
            }.items()):
        raise ValueError(f'bootstrap: wrong BUFFER provenance in {record}')

    def stable_provenance(info):
        return {key: value for key, value in info.items() if key != 'last_written'}

    def check_published():
        check_images(run, published, case.seed, record=record)
        current = json.loads(record_file.read_bytes())
        if (not isinstance(current, dict) or run.content.read_bytes() != content
                or stable_provenance(current) != stable_provenance(provenance)):
            raise ValueError('publication or restart changed content or provenance')
        return current

    write = f'[smc] write {primary.item} gen 2 frame 3'

    def check_exercise_log():
        log = live_log.read_text(errors='replace')
        require_marker(log, feature)
        require_marker(log, '[smc] register same - -> ok')
        check_loads(case, log, require_marker(log, write), run.dir.as_posix())
        if (sum('[smc] write ' in line for line in log.splitlines()) != 1
                or any(marker in log for marker in (
                    '[smc] shutdown', '[Core] Unloading', '[smc] blob_load callbacks:',
                    'SAVE_FILES', '[SRAM] Saving '))):
            raise ValueError('exercise included another write, a close or an explicit save')

    step = run.dir / 'exercise.smc'
    step.write_text('\n'.join([*case.restart()[:-1], f'at 3 write {primary.item}', '']),
                    encoding='utf-8')
    sharing = NativeSharing(run.dir, primary_file, new.bytes(case.seed))
    live_log = run.dir / 'exercise.log'
    argv = launch_command(args.retroarch, args.core, run, None, 1, {},
                          unbounded=True, log_file=live_log)
    with sharing.arm() as extra, (run.dir / 'exercise.stdout').open('wb') as output:
        env = child_env(run, None, SAVE_MATRIX_SCRIPT=step, **extra)
        # Keep the same child alive across release and the publication check.
        proc = None
        try:
            hold = nullcontext() if args.no_hold else sharing.open_primary(share_delete=False)
            with hold as held:
                proc = subprocess.Popen(argv, cwd=run.content.parent, env=env,
                                        stdin=subprocess.DEVNULL, stdout=output,
                                        stderr=subprocess.STDOUT)
                wait_live(proc, lambda: sharing.signaled('ready'), 'sharing observer startup receipt')
                sharing.receipt('ready', proc.pid)
                wait_live(proc, lambda: sharing.signaled('denied') or sharing.signaled('published'),
                          'the first MoveFileExW receipt')
                phase = 'denied' if sharing.signaled('denied') else 'published'
                receipt = sharing.receipt(phase, proc.pid)
                check_exercise_log()
                denied_thread = None
                if held is not None:
                    if phase != 'denied':
                        raise ValueError(f'MoveFileExW succeeded with the primary held: {receipt}')
                    if receipt['error'] != 5:  # ERROR_ACCESS_DENIED on the open NTFS target
                        raise ValueError(f'MoveFileExW did not report ERROR_ACCESS_DENIED: {receipt}')
                    denied_thread = receipt['thread']
                    old = primary.bytes(case.seed)
                    with sharing.open_primary(share_delete=True) as at_path:
                        if (sharing.read_primary(held, length) != old
                                or sharing.read_primary(at_path, length) != old
                                or file_identity(primary_file) != identity
                                or sharing.signaled('published')):
                            raise ValueError('bootstrap primary changed during the hold')
                    print(f'     {name}: verified complete generation 1 and primary identity '
                          'while the hold denied replacement', flush=True)
                elif phase != 'published':
                    raise ValueError(f'MoveFileExW failed in the no-hold control: {receipt}')
            if denied_thread is not None:
                wait_live(proc, lambda: sharing.signaled('published'),
                          'autonomous MoveFileExW retry receipt')
                if sharing.receipt('published', proc.pid)['thread'] != denied_thread:
                    raise ValueError('denial and autonomous retry came from different threads')
            wait_live(proc, lambda: sharing.signaled('settled'), 'the publisher settling')
            published_record = check_published()
            new_identity = file_identity(primary_file)
            if new_identity[:2] == identity[:2]:
                raise ValueError('publication did not replace the primary file ID')
            if proc.poll() is not None:
                raise ValueError('frontend exited before the live primary was verified')
            proc.kill()
        finally:
            if proc is not None:
                if proc.poll() is None:
                    proc.kill()
                proc.wait(timeout=TIMEOUT)
            sharing.check_failure()
        if args.no_hold and sharing.signaled('denied'):
            receipt = sharing.receipt('denied', proc.pid)
            raise ValueError(f'MoveFileExW failed in the no-hold control: {receipt}')

    check_exercise_log()
    if check_published() != published_record or file_identity(primary_file) != new_identity:
        raise ValueError('termination changed the published primary or provenance')

    restart = run.dir / 'restart.smc'
    restart.write_text('\n'.join([*case.restart(), '']), encoding='utf-8')
    status, log = launch(args.retroarch, args.core, run, None, 'restart',
                         script=restart, read_only=True, file_log=True)
    if status:
        raise ValueError(f'restart: frontend exited {status}')
    require_marker(log, feature)
    check_loads(replace(case, images=published, loads={primary.item: ('2', primary.path)}),
                log, require_marker(log, '[smc] shutdown frame 2'), run.dir.as_posix())
    if check_published() != published_record or file_identity(primary_file) != new_identity:
        raise ValueError('read-only restart changed the published primary or provenance')
    mode = 'without a hold' if args.no_hold else 'after release'
    print(f'     {name}: worker published generation 2 {mode}, verified live and on read-only restart',
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('retroarch', type=Path)
    parser.add_argument('core', type=Path)
    parser.add_argument('run_dir', type=Path)
    parser.add_argument('--table', type=Path, default=HERE / 'scenarios.smt')
    parser.add_argument('--only')
    parser.add_argument('--smoke', action='store_true')
    parser.add_argument('--require-threads', action='store_true')
    parser.add_argument('--shim', type=Path)
    parser.add_argument('--no-hold', action='store_true',
                        help='run the k-share-buffer control without an open primary handle')
    args = parser.parse_args()
    if args.no_hold and (args.only != 'k-share-buffer' or args.smoke):
        parser.error('--no-hold requires --only k-share-buffer without --smoke')
    args.retroarch = args.retroarch.resolve(strict=True)
    args.core = args.core.resolve(strict=True)
    if args.shim:
        args.shim = args.shim.resolve(strict=True)
    args.run_dir.mkdir(parents=True, exist_ok=True)
    base = Path(tempfile.mkdtemp(prefix='matrix-', dir=args.run_dir.resolve()))
    wine_prefix = (base / '_wine' if sys.platform.startswith('linux')
                   and args.retroarch.suffix.lower() == '.exe' else None)
    selection = rows(args.table)
    failures = count = 0
    threaded = dynamic = None
    print(f'Artifacts: {base}', flush=True)
    for name, (tags, lines) in selection.items():
        if ('l3' not in tags or (args.smoke and 'smoke' not in tags)
                or (args.only is not None and args.only != name)):
            continue
        try:
            sharing = 'native-windows' in tags
            if sharing and not native_windows():
                if args.only:
                    raise ValueError('sharing regression requires native Windows Python (Wine excluded)')
                print(f'skip {name}: sharing regression requires native Windows')
                continue
            case = Scenario.parse(name, lines)
            live_undo = None
            if sharing:
                validate_native_sharing(tags, case, lines)
            elif 'live-undo' in tags:
                validate_special_expectations(lines, 'live undo cut')
                live_undo = validate_live_undo(tags, case)
            elif case.cuts or 'chain' in tags:
                validate_chain(tags, case)
                validate_special_expectations(lines, 'interruption chain')
            if ('linux' in tags or case.hold or case.stop[0] in ('stall', 'recovery')) and (
                    wine_prefix or not sys.platform.startswith('linux')):
                print(f'skip {name}: filesystem cut requires native Linux')
                continue
            if 'threads' in tags:
                if threaded is None:
                    run = Run(base, '_features')
                    command = [str(args.retroarch), '--features']
                    if wine_prefix:
                        command.insert(0, 'wine')
                    text = subprocess.check_output(
                        command, cwd=run.dir, env=child_env(run, wine_prefix),
                        stderr=subprocess.STDOUT, timeout=TIMEOUT, text=True)
                    if not ('Features:' in text and 'Dynamic run-time loading' in text):
                        raise ValueError('could not read frontend feature list')
                    support = re.findall(r'Threading support:[ \t]*(\S+)', text)
                    if support not in ([], ['no'], ['yes']):
                        raise ValueError(f'unrecognized threading support: {support}')
                    threaded = support == ['yes']
                    dynamic = bool(re.search(
                        r'Dynamic run-time loading[^:\n]*:[ \t]*yes[ \t]*$', text, re.M))
                if sharing and not dynamic:
                    raise ValueError('frontend has no dynamic loading support')
                if not threaded:
                    if args.require_threads or (sharing and args.only):
                        raise ValueError('frontend has no threading support')
                    print(f'skip {name}: frontend has no threading support')
                    continue
            if ('shim' in tags or case.hold or case.stop[0] == 'stall') and not args.shim:
                raise ValueError('exact filesystem cut requires --shim')
            if sharing:
                run_native_sharing(args, base, name, case)
            elif live_undo:
                run_live_undo(args, base, name, case, *live_undo)
            elif case.cuts:
                run_chain(args, base, name, case)
            elif case.stop[0] == 'unload':
                run_unload_cut(args, base, wine_prefix, name, tags, case)
            elif case.stop[0] == 'capture-blob':
                validate_special_expectations(lines, 'BLOB capture cut')
                run_blob_capture_cut(args, base, wine_prefix, name, case)
            elif case.stop[0] == 'legacy-load':
                validate_special_expectations(lines, 'legacy load cut')
                run_legacy_load_cut(args, base, wine_prefix, name, case)
            else:
                run_row(args, base, wine_prefix, name, tags, case)
        except (ValueError, OSError, subprocess.SubprocessError) as error:
            print(f'FAIL {name}: {error}', flush=True)
            failures += 1
        else:
            print(f'ok   {name}', flush=True)
        count += 1
    if not count:
        print('No applicable rows selected', file=sys.stderr)
    print(f'save_matrix run.py: {count} rows, {failures} findings')
    return int(not count or failures != 0)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError) as error:
        sys.exit(str(error))
