#!/usr/bin/env python3
"""Write the deterministic Save API scenario table to stdout."""

import argparse
import sys
from itertools import chain, combinations, product
from pathlib import Path


def pairs(row):
    return set(combinations(enumerate(row), 2))


def registration_shapes():
    # Splits apply to buffers only. Each segment must have room for a
    # generation stamp so the core can report what loaded on restart.
    candidates = [shape for shape in product(('buffer', 'blob'),
                                            (64, 1000, 196608),
                                            (1, 2, 3), (1, 2, 3), (1, 3))
                  if shape[0] == 'buffer' or shape[2] == 1]
    coverage = {row: pairs(row) for row in candidates}
    remaining = set().union(*coverage.values())
    selected = []
    while remaining:
        row = max(candidates, key=lambda row: len(coverage[row] & remaining))
        remaining.difference_update(coverage[row])
        selected.append(row)
    return sorted(selected)


def section(name, tags, frames, *body, seed=23):
    return [f'row {name} {tags} l3 l3-only', 'smc 1', f'seed {seed}',
            f'frames {frames}', *body]


def close_row(name, tags, frames, items, writes, expected):
    return section(name, tags, frames, *items, *writes,
                   f'expect stop close {frames}', *expected)


def registration_row(shape):
    storage, size, count, num_items, generation = shape
    name = f'r-{storage}-{size}-{count}-{num_items}-{generation}'
    segment, extra = divmod(size, count)
    sizes = ','.join(map(str, [segment] * (count - 1) + [segment + extra]))
    items = 'abc'[:num_items]
    tags = 'R l3 benign'
    if shape == ('blob', 196608, 1, 3, 3):
        tags += ' smoke'
    return [f'row {name} {tags}', 'smc 1', 'seed 23', 'frames 8',
            *(f'item {item} storage={storage} size={size} segs={count}' for item in items),
            *(f'at {frame} write {item}' for frame in range(3, 3 + generation)
              for item in items),
            'expect l3 stop close 8',
            *(line for item in items for line in
              (f'expect image close /s/{{row}}.{item} {item} {generation} {sizes}',
                f'expect l3 load {item} {generation}'))]


def ownership_rows():
    roots = (
        ('a', 'save_dir', 'path=card.bin', '/s/card.bin'),
        ('b', 'system_dir', 'path=firmware.bin', '/sys/firmware.bin'),
        ('c', 'content_dir', 'path=cart.bin', '/c/cart.bin'),
        ('d', 'absolute', '', '/c/absolute/abs-d.bin'),
    )
    for layout in (('buffer', 'blob'), ('blob', 'buffer')):
        name = f'r-rooted-{layout[0]}'
        lines = [
            f'row {name} R l3 smoke benign', 'smc 1', 'seed 43', 'frames 8',
            'item control size=48',
        ]
        exercise = [
            'at 2 write control',
            'expect image close /s/{row}.control control 1 48',
            'expect load control 1', 'expect register 0 - accepted',
            'expect l3 stop close 8', 'expect l3 initial-log [smc] register same - -> ok',
        ]
        for index, (item, root, option, path) in enumerate(roots):
            storage = layout[index % 2]
            sizes = '32,32' if storage == 'buffer' else '64'
            descriptor = f'item {item} root={root} storage={storage} segs={sizes}'
            if storage == 'blob':
                descriptor = f'item {item} root={root} storage=blob size=64'
            lines.append(f'{descriptor} {option}'.rstrip())
            generation = index + 1
            exercise.extend(f'at {frame} write {item}' for frame in range(3, 3 + generation))
            exercise.extend((f'expect image close {path} {item} {generation} {sizes}',
                             f'expect load {item} {generation}'))
        yield '\n'.join(lines + exercise)
    yield """row r-protected R l3 smoke benign
smc 1
seed 47
frames 8
item folder storage=core_folder timing=unknown root=save_dir path=owned
item content storage=in_content timing=unknown root=content_file size=64
item device storage=external timing=unknown root=system_dir path=device.bin size=48
item control storage=buffer size=64 segs=2
pre file /s/owned/member.bin folder 5 64
pre file /sys/device.bin device 7 48
at 3 write folder
at 4 write content
at 5 write device
at 6 write control
expect content
expect image close /s/owned/member.bin folder 5 64
expect image close /sys/device.bin device 7 48
expect image close /s/{row}.control control 1 32,32
expect load control 1
expect register 0 - accepted
expect l3 stop close 8
expect l3 initial-log [smc] register same - -> ok
expect l3 initial-log [smc] write folder gen 1 frame 3
expect l3 initial-log [smc] write content gen 1 frame 4
expect l3 initial-log [smc] write device gen 1 frame 5"""
    for stop in ('close', 'kill'):
        generation = 8 if stop == 'close' else 7
        control = ['at 4 write control', 'expect image close /s/{row}.control control 1 48',
                   'expect load control 1'] if stop == 'close' else ['at 6 kill']
        yield '\n'.join([
            f'row r-core-file-unload-{stop} R l3 smoke benign', 'smc 1', 'seed 53',
            'frames 8', 'item cart storage=core_file timing=at_unload root=save_dir '
            'path=unload.bin size=64',
            *(['item control size=48'] if stop == 'close' else []),
            'pre file /s/unload.bin cart 7 64', 'at 3 write cart', *control,
            f'expect image {stop} /s/unload.bin cart {generation} 64',
            f'expect load cart {generation}', 'expect register 0 - accepted',
            f'expect l3 stop {stop} {8 if stop == "close" else 6}',
            'expect l3 initial-log [smc] loaded cart gen 7',
            'expect l3 initial-log [smc] write cart gen 8 frame 3',
        ])


def lifecycle_rows():
    primary = 'a 1 32,32 saves/l3-cut.a'
    temporary = 'saves/l3-cut.a.auto.tmp'
    yield close_row(
        'l3-clean', 'L smoke benign', 8,
        ['item a size=64 segs=2', 'item b size=48'],
        ['at 3 write a', 'at 5 write b'],
        ['expect image a 1 32,32 saves/l3-clean.a',
         'expect image b 1 48 saves/l3-clean.b', 'expect load a 1', 'expect load b 1'])
    yield section(
        'l3-cut', 'K threads autosave smoke', 9000, 'item a size=64 segs=2',
        'at 3 write a', 'at 4 write a', f'pre image {primary}',
        f'expect stop stall {temporary}', 'expect initial-log [smc] write a gen 3 frame 4',
        f'expect image {primary}',
        'expect image a 1 32,32 saves/backups/l3-cut - * - save_matrix - core-changed.a',
        f'expect partial a 3 32,32 32 {temporary}', 'expect load a 1')
    primary = 'a 1 32,32 saves/l3-stop.a'
    yield section(
        'l3-stop', 'K smoke', 8, 'item a size=64 segs=2',
        'at 3 write a', 'at 6 kill', f'pre image {primary}', 'expect stop kill 6',
        'expect initial-log [smc] write a gen 2 frame 3',
        f'expect image {primary}', 'expect load a 1')
    name = 'k-idle-core_file'
    yield section(
        name, 'K smoke benign', 8,
        'item cart storage=core_file timing=through root=save_dir path=owned.bin size=64',
        'item control storage=buffer size=48',
        'pre file /s/owned.bin cart 7 64', 'pre put control control 3 48',
        'at 3 write cart', 'at 3 park cart 8', 'at 4 write control', 'at 6 kill',
        'expect content', 'expect stop kill 6',
        'expect image kill /s/owned.bin cart 8 64',
        'expect image kill /s/{row}.control control 3 48',
        'expect l3 artifacts strict', 'expect l3 restart-unchanged /s/owned.bin',
        'expect load cart 8 /s/owned.bin', 'expect load control 3 /s/{row}.control',
        'expect initial-log [smc] register same - -> ok',
        'expect initial-log [smc] path cart {root}/saves/owned.bin',
        f'expect initial-log [smc] path control {{root}}/saves/{name}.control',
        'expect initial-log [smc] loaded cart gen 7',
        'expect initial-log [smc] loaded bytes cart 64 99261141',
        'expect initial-log [smc] loaded control gen 3',
        'expect initial-log [smc] loaded bytes control 48 3b2ef1ed',
        'expect initial-log [smc] write cart gen 8 frame 3',
        'expect initial-log [smc] park cart gen 8 landed',
        'expect initial-log [smc] write control gen 4 frame 4',
        'expect initial-log [smc] kill frame 6', seed=53)
    primary = 'a 1 32,32 saves/l3-recovery.a'
    recovery = 'a 2 32,32 saves/backups/l3-recovery - 2026-01-01 00-00-00 - save_matrix - unsaved.a'
    yield section(
        'l3-recovery', 'L smoke', 8, 'item a size=64 segs=2',
        f'pre image {primary}', f'pre image {recovery}', 'expect stop close 8',
        f'expect image {primary}', f'expect image {recovery}', 'expect load a 1',
        'expect restart-log Unsaved progress for l3-recovery.a is in Save Backups. '
        '("{root}/saves/l3-recovery.a" -> "{root}/saves/backups")',
        'expect restart-log Unsaved progress: "{root}/'
        + recovery.split(None, 3)[3] + '"')
    name = 'l3-recovery-write'
    primary = f'a 1 32,32 saves/{name}.a'
    blocker = 'blocker 0 1 saves/backups'
    recovery = f'recovery/{name} - * - save_matrix - unsaved.a'
    yield section(
        name, 'K threads autosave smoke', 9000, 'item a size=64 segs=2',
        'at 3 write a', f'pre image {primary}', f'pre image {blocker}',
        f'expect stop recovery {recovery}', 'expect initial-log [smc] write a gen 2 frame 3',
        f'expect image {primary}', f'expect image {blocker}',
        f'expect image a 2 32,32 {recovery}', 'expect load a 1',
        f'expect restart-log Unsaved progress for {name}.a is in Save Backups. '
        f'("{{root}}/saves/{name}.a" -> "{{recovery_dir}}")',
        'expect restart-log Unsaved progress: "{recovery}"')


def unload_cut_rows():
    for storage, size, layout in (('buffer', 'segs=24,40', '24,40'),
                                  ('blob', 'size=80', '80')):
        name = f'k-close-{storage}'
        yield section(
            name, 'K smoke', 8,
            f'item a storage={storage} {size} flags=unload_writes',
            'at 3 write a', 'at unload write a', 'at unload inspect a',
            'expect stop unload 8',
            f'expect image a 1 {layout} saves/{name}.a',
            f'expect l3 unload-image a 2 {layout} saves/{name}.a',
            'expect load a 1 /s/{row}.a',
            'expect initial-log [smc] register same - -> ok',
            f'expect initial-log [smc] path a {{root}}/saves/{name}.a',
            'expect initial-log [smc] write a gen 1 frame 3',
            'expect initial-log [smc] shutdown frame 8',
            f'expect initial-log [SRAM] Saved successfully to "{{root}}/saves/{name}.a".',
            'expect initial-log [Core] Unloading game...',
            'expect initial-log [smc] write a gen 2 frame 8')


def callback_cut_rows():
    # Claim both legacy slots so the receipt measures only the BLOB write.
    yield section(
        'k-capture-blob', 'K smoke', 4,
        'item a root=save_dir path=k-capture-blob.a storage=blob size=80 legacy_memory=save_ram',
        'legacy a k-capture-blob.srm',
        'item clock root=save_dir path=k-capture-blob.rtc storage=core_file timing=through '
        'size=32 legacy_memory=rtc',
        'at 3 write a', 'expect stop capture-blob 4',
        'expect image a 1 80 saves/k-capture-blob.a',
        'expect l3 capture-image a 2 80 saves/k-capture-blob.a',
        'expect load a 1 /s/{row}.a')
    yield section(
        'k-legacy-load-buffer', 'K smoke', 2,
        'item a storage=buffer size=64 segs=24,40 root=system_dir path=primary.bin',
        'legacy a missing.bin previous.bin', 'pre file /sys/previous.bin a 7 24,40',
        'at 1 inspect a', 'expect stop legacy-load 2',
        'expect image a 7 24,40 system/previous.bin', 'expect load a 7')


def interruption_chain_rows():
    for storage, size, layout in (('buffer', 'segs=24,40', '24,40'),
                                  ('blob', 'size=80', '80')):
        name = f'k-chain-{storage}'
        yield close_row(
            name, 'K chain linux shim threads autosave smoke', 4,
            [f'item a storage={storage} {size}'], ['at 3 write a'],
            [f'expect image close /s/{{row}}.a a 1 {layout}',
             'expect load a 1 /s/{row}.a',
             'cut pre-rename 2', 'cut landed 3',
             'cut pre-rename 4', 'cut landed 5'])


def live_undo_cut_row():
    return section(
        'k-undo-blob', 'K live-undo linux shim smoke', 4,
        'item a root=save_dir path=typed.bin storage=blob size=48',
        'at 3 write a', 'expect stop close 4',
        'expect image close /s/typed.bin a 1 48',
        'expect image a 2 48 saves/backups/typed - * - 0001-* - save_matrix - core-changed.bin',
        'expect image a 3 48 saves/typed.bin.tmp',
        'expect load a 1 /s/typed.bin', seed=67)


def native_sharing_row():
    return close_row(
        'k-share-buffer', 'K native-windows threads autosave', 4,
        ['item a storage=buffer size=64'], ['at 3 write a'],
        ['expect image close /s/{row}.a a 1 64',
         'expect load a 1 /s/k-share-buffer.a'])


def in_memory_rows():
    yield """row l-benign L golden benign
smc 1
seed 1
frames 20
autosave 1
item a storage=buffer size=64 segs=2
at 3 write a
at 8 host save_files
at 10 register same a
at 12 write a
at unload register same
expect image close /s/{row}.a a 2 32,32
expect register 0 - accepted
expect register 10 - accepted
expect register 20 unload accepted"""
    yield """row l-type L
smc 1
seed 2
frames 20
item a storage=buffer size=64
at 3 write a
at 5 host save_files
at 6 register same a
at 8 register type a
at 12 write a
expect absent 8 undo:/s/backups/{row}
expect undo=1 rec=0 notices=1 errs=0
expect image close /s/{row}.a a 2 64
expect image close undo:core-changed:/s/backups/{row} a 1 64
expect register 0 - accepted
expect register 6 - accepted
expect register 8 - accepted"""
    yield """row k-settled K threads
smc 1
seed 3
frames 40
autosave 1
item a storage=blob size=48
at 2 host hold renamed /s/{row}.a.auto.tmp
at 3 write a
at 10 host flush
at 11 host wait held
at 11 write a
at 12 host pause
expect undo=0 rec=0 notices=0 errs=0
expect image settled /s/{row}.a a 2 48"""
    yield """row k-mid-write K threads
smc 1
seed 4
frames 40
autosave 1
item a storage=buffer size=64
pre put a a 1 64
at 2 host hold rename /s/{row}.a.auto.tmp
at 3 write a
at 4 host flush
at 5 host wait held
at 5 host kill
expect undo=0 rec=0 notices=0 errs=0
expect image kill /s/{row}.a a 1 64
expect image kill /s/{row}.a.auto.tmp a 2 64"""
    for fault, hits in (('short', 1), ('rename', 2)):
        yield f"""row f-{fault} F
smc 1
seed 5
frames 20
item a storage=buffer size=64
pre put a a 1 64
at 2 write a
at 4 host fault {fault} /s/{{row}}.a.tmp
at 5 host pause
expect undo=0 rec=1 notices=1 errs=1 faults={hits}
expect image settled /s/{{row}}.a a 1 64
expect image settled rec:/s/backups/ a 2 64"""
    # The hard error disarms after one return. Short and rename persist:
    # the stream writes once; replacement retries after moving the old
    # primary aside. Recovery queues one notice.
    for fault, hits in (('write-once', 1), ('rename', 2), ('short', 1)):
        yield f"""row f-{fault.replace('-', '_')}-close-buffer F
smc 1
seed 117
frames 3
item a storage=buffer root=save_dir path=final.bin segs=32,32 flags=unload_writes
pre file /s/final.bin a 1 32,32
at 3 host fault {fault} /s/final.bin.tmp
at unload write a
expect image close /s/final.bin a 1 32,32
expect image close rec-of:/s/final.bin a 2 32,32
expect load a 1 /s/final.bin
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] shutdown frame 3
expect initial-log [SRAM] %s %s "/s/final.bin" (unchanged, skipping write).
expect initial-log [smc] write a gen 2 frame 3
expect initial-log [smc] load callbacks: legacy_load 0 loaded 1
expect initial-log [SRAM] Saving "/s/final.bin".
expect initial-log [SRAM] final.bin /s/backups ("/s/final.bin" -> "/s/backups")
expect undo=0 rec=1 notices=1 errs=1 final-faults={hits}"""
    yield """row f-short-worker-buffer F threads
smc 1
seed 79
frames 5
fps 1
autosave 1
item a storage=buffer size=64 segs=2
pre put a a 1 32,32
at 2 write a
at 3 host fault short-worker /s/{row}.a.auto.tmp
at 3 host hold retry /s/{row}.a.auto.tmp
at 3 host wait worker
at 3 host release
at 3 host hold renamed /s/{row}.a.auto.tmp
at 3 host wait worker
at 3 host wait image /s/{row}.a
at 3 host release
expect undo=0 rec=0 notices=1 errs=0 faults=1
expect image retry /s/{row}.a a 1 32,32
expect image close /s/{row}.a a 2 32,32
expect load a 2 /s/{row}.a
expect initial-log [smc] write a gen 2 frame 2"""
    # Arm the publication gate before the first fill for the new generation.
    yield """row f-thread-worker-buffer F threads golden
smc 1
seed 127
frames 6
fps 1
gen monotonic
autosave 1
item a storage=buffer size=64 segs=2
pre put a a 1 32,32
pre fault worker-start /s/{row}.a
at 4 host check worker_failed
at 4 write a
at 5 host hold renamed /s/{row}.a.auto.tmp
at 6 host wait worker
at 6 host check worker_published
expect undo=0 rec=0 notices=0 errs=0 faults=0
expect image retry /s/{row}.a a 1 32,32
expect image settled /s/{row}.a a 2 32,32
expect load a 2 /s/{row}.a
expect initial-log [smc] write a gen 2 frame 4
expect restart-log [smc] loaded a gen 2"""
    for site in ('image', 'handle', 'list', 'waits'):
        # Arrays disable autosave until reapplied, even after a changed image.
        recovery = ('at 6 host check worker_inactive\nat 6 host autosave_reapply\n'
                    if site in ('list', 'waits') else '')
        yield f"""row f-worker-{site}-alloc F threads golden
smc 1
seed 127
frames 6
fps 1
gen monotonic
autosave 1
item a storage=buffer size=64 segs=2
pre put a a 1 32,32
pre fault worker-{site} /s/{{row}}.a
at 4 host check worker_failed
at 4 write a
at 5 host hold renamed /s/{{row}}.a.auto.tmp
{recovery}at 6 host wait worker
at 6 host check worker_published
expect undo=0 rec=0 notices=0 errs=0 faults=0
expect image retry /s/{{row}}.a a 1 32,32
expect image settled /s/{{row}}.a a 2 32,32
expect load a 2 /s/{{row}}.a
expect initial-log [smc] write a gen 2 frame 4
expect restart-log [smc] loaded a gen 2"""
    for name, mode, call, errors, callback in (
        ('zero-size', 'blob_size=zero', 2, 0, 'blob_size a returned zero'),
        ('save-refused', 'blob_save=fail', 1, 1, 'blob_save a returned false'),
    ):
        yield f"""row f-blob-{name} F
smc 1
seed 83
frames 8
item a storage=blob size=48 max=96 {mode}@{call}
pre put a a 1 48
at 2 write a
at 3 host save_files
at 3 host check retry
at 5 host pause
expect undo=0 rec=0 notices=0 errs={errors}
expect image retry /s/{{row}}.a a 1 48
expect image settled /s/{{row}}.a a 2 48
expect load a 2 /s/{{row}}.a
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] write a gen 2 frame 2
expect initial-log [smc] {callback} on call {call} for gen 2 frame 2"""
    for storage, seed, sizes, digest in (
        ('buffer', 71, '32,32', '12183f04'),
        ('blob', 73, '64', 'd7a6b00e'),
    ):
        yield f"""row f-read-load-{storage} F
smc 1
seed {seed}
frames 8
item a storage={storage} root=save_dir path=reading.bin segs={sizes}
pre file /s/reading.bin a 4 {sizes}
pre fault read /s/reading.bin
at 3 inspect a
at 3 write a
expect undo=1 rec=0 notices=1 errs=1 faults=1
expect unreadable-notice reading.bin
expect image close /s/reading.bin a 1 {sizes}
expect image close undo:unreadable:/s/backups/reading a 4 {sizes}
expect load a 1 /s/reading.bin
expect initial-log [smc] inspect a frame 3 64 {digest} blob loads 0
expect initial-log [smc] write a gen 1 frame 3"""
    yield """row c-callback C
smc 1
seed 6
frames 20
item a storage=blob size=64
at 2 write a
at 4 in blob_size register same
at 5 host save_files
expect undo=0 rec=0 notices=0 errs=1
expect image close /s/{row}.a a 1 64
expect register 0 - accepted
expect register 5 blob_size refused"""
    yield """row l-switch L
smc 1
seed 7
frames 20
item a size=64
at 3 write a
at 5 host switch other
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.a a 1 64
expect image close /s/other.a a 1 64
expect register 0 - accepted
expect register 5 - accepted"""
    yield """row l-legacy L l3 smoke
smc 1
seed 31
frames 8
item a storage=buffer size=64
legacy a old
pre put old a 2 64
at 3 write a
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.a a 3 64
expect image close /s/{row}.old a 2 64
expect l3 stop close 8
expect l3 initial-log [smc] legacy a index 0 len 64
expect l3 initial-log [smc] loaded a gen 2
expect l3 load a 3"""
    yield """row l-legacy-next L l3 smoke benign
smc 1
seed 41
frames 8
item a storage=blob size=64
legacy a old older
refuse a 1
pre put old a 1 64
pre put older a 4 64
at 3 write a
expect image close /s/{row}.a a 5 64
expect image close /s/{row}.old a 1 64
expect image close /s/{row}.older a 4 64
expect l3 stop close 8
expect l3 initial-log [smc] legacy a index 0 refused
expect l3 initial-log [smc] legacy a index 1 len 64
expect l3 initial-log [smc] loaded a gen 4
expect l3 initial-log [smc] write a gen 5 frame 3
expect l3 load a 5"""
    yield """row l-legacy-rooted L l3 smoke benign
smc 1
seed 73
frames 8
item a storage=buffer size=64 segs=2 root=system_dir path=system-new.bin
item b storage=buffer size=48 root=content_dir path=content-new.bin
legacy a missing.bin previous.bin
legacy b missing.bin previous.bin
pre file /s/missing.bin a 9 32,32
pre file /sys/previous.bin a 4 32,32
pre file /c/previous.bin b 7 48
at 3 write a
at 4 write b
expect image close /s/missing.bin a 9 32,32
expect image close /sys/previous.bin a 4 32,32
expect image close /c/previous.bin b 7 48
expect image close /sys/system-new.bin a 5 32,32
expect image close /c/content-new.bin b 8 48
expect load a 5 /sys/system-new.bin
expect load b 8 /c/content-new.bin
expect register 0 - accepted
expect l3 stop close 8
expect initial-log [smc] callback legacy_load item 0 index 1
expect initial-log [smc] legacy a index 1 len 64
expect initial-log [smc] callback legacy_load item 1 index 1
expect initial-log [smc] legacy b index 1 len 48
expect initial-log [smc] loaded bytes a 64 8fb6edcc
expect initial-log [smc] loaded bytes b 48 37f01927
expect initial-log [smc] load callbacks: legacy_load 2 loaded 2
expect l3 restart-log [smc] load callbacks: legacy_load 0 loaded 2"""
    yield """row l-legacy-retire-rtc L l3 smoke
smc 1
seed 79
frames 8
item replacement storage=buffer size=64 root=system_dir path=clock-new.bin legacy_memory=rtc
item clock memory=rtc size=64
item ram memory=save_ram size=64
pre file /s/{row}.rtc clock 7 64
at 2 inspect replacement
at 3 write clock
at 4 write ram
at 5 write replacement
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.rtc clock 7 64
expect image close /s/{row}.srm ram 1 64
expect image close /sys/clock-new.bin replacement 1 64
expect load replacement 1 /sys/clock-new.bin
expect register 0 - accepted
expect l3 stop close 8
expect initial-log [smc] inspect replacement frame 2 64 c04d3479 blob loads 0
expect initial-log [smc] write clock gen 1 frame 3
expect initial-log [smc] write ram gen 1 frame 4
expect initial-log [smc] write replacement gen 1 frame 5
expect initial-log [smc] load callbacks: legacy_load 0 loaded 1
expect l3 restart-log [smc] load callbacks: legacy_load 0 loaded 1"""
    yield """row c-legacy-load-register-blob C l3 smoke benign
smc 1
seed 67
frames 8
item a storage=blob size=48 max=96
legacy a old
pre put old a 4 64
at 0 in legacy_load register same a
at 3 inspect a
at 3 write a
expect image close /s/{row}.old a 4 64
expect image close /s/{row}.a a 5 64
expect load a 5 /s/{row}.a
expect register 0 - accepted
expect register 0 legacy_load accepted
expect l3 stop close 8
expect initial-log [smc] register same - -> ok
expect initial-log [smc] callback legacy_load item 0 index 0
expect initial-log [smc] register same a -> ok
expect initial-log [smc] legacy a index 0 len 64
expect initial-log [smc] loaded bytes a 64 d2b6b158
expect initial-log [smc] callback loaded item 0
expect initial-log [smc] inspect a frame 3 64 d2b6b158 blob loads 0
expect initial-log [smc] write a gen 5 frame 3
expect initial-log [smc] load callbacks: legacy_load 1 loaded 1
expect l3 restart-log [smc] callback loaded item 0
expect l3 restart-log [smc] load callbacks: legacy_load 0 loaded 1"""
    yield """row r-core-file-mixed R l3 smoke benign
smc 1
seed 37
frames 8
item a storage=core_file timing=through root=save_dir path=cart.bin size=64
item b storage=buffer size=64 segs=2
at 3 write a
at 4 write b
expect register 0 - accepted
expect image close /s/cart.bin a 1 64
expect image close /s/{row}.b b 1 32,32
expect l3 stop close 8
expect l3 initial-log [smc] write a gen 1 frame 3
expect l3 initial-log [smc] write b gen 1 frame 4
expect l3 load a 1
expect l3 load b 1"""
    yield """row c-close-callback C l3 smoke
smc 1
seed 8
frames 8
item a storage=blob size=64
at 2 write a
at 4 in blob_size register same
expect undo=0 rec=0 notices=0 errs=1
expect image close /s/{row}.a a 1 64
expect register 0 - accepted
expect register 8 blob_size refused
expect l3 stop close 8
expect l3 initial-log [smc] register same - -> ok
expect l3 initial-log [smc] register same - -> refused
expect l3 load a 1"""
    yield """row v-not-persisted V benign
smc 1
seed 9
frames 8
item a size=64
item b storage=not_persisted size=48
at 3 write a
at 4 write b
expect image close /s/{row}.a a 1 64"""
    yield """row s-short S benign
smc 1
seed 10
frames 8
item a size=1
at 3 write a
at 4 write a
expect image close /s/{row}.a a 2 1"""
    yield """row s-repeated S soak benign
smc 1
seed 11
frames 240
autosave 1
item a size=65536 segs=2
every 2 write a
expect image close /s/{row}.a a 120 32768,32768"""


def live_add_rows():
    for boundary in ('before-fill', 'after-fill', 'close'):
        close = boundary == 'close'
        filled = boundary != 'before-fill'
        stop = 'close' if close else 'kill'
        frame = 8 if close else 6 if filled else 5
        yield '\n'.join([
            f'row l-add-live-{boundary} L l3 smoke threads autosave benign',
            'smc 1', 'seed 59', 'frames 8', 'autosave 1',
            'item a root=save_dir path=incumbent.bin size=64 segs=2',
            'initial item b root=save_dir path=new.bin storage=blob size=48 off=1',
            'restart item b root=save_dir path=new.bin storage=blob size=48',
            'pre file /s/incumbent.bin a 1 32,32',
            'pre file /s/new.bin b 7 48',
            'at 2 host hold rename /s/incumbent.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            'at 5 register add b',
            'at 5 inspect a held',
            'at 5 inspect b',
            *(['at 6 inspect b'] if filled else []),
            *(['at 6 write b', 'at 6 park b 8', 'at 8 host flush',
               'at 8 host wait image /s/new.bin']
              if close else [f'at {frame} kill']),
            f'expect image {stop} /s/incumbent.bin a {2 if close else 1} 32,32',
            f'expect image {stop} /s/new.bin b {8 if close else 7} 48',
            *([] if close else ['expect image kill /s/incumbent.bin.auto.tmp a 2 32,32']),
            f'expect load a {2 if close else 1} /s/incumbent.bin',
            f'expect load b {8 if close else 7} /s/new.bin',
            f'expect l3 stop {stop} {frame}',
            'expect l3 hold saves/incumbent.bin.auto.tmp',
            'expect l3 image a 1 32,32 saves/backups/incumbent - * - save_matrix - core-changed.bin',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            'expect initial-log [smc] register add b -> ok',
            'expect initial-log [smc] inspect a frame 5 writer held',
            'expect initial-log [smc] inspect b frame 5 48 9a63a653 blob loads 0',
            *(['expect initial-log [smc] loaded bytes b 48 4af84fc5',
               'expect initial-log [smc] inspect b frame 6 48 4af84fc5 blob loads 1']
              if filled else []),
            *(['expect l3 image b 7 48 saves/backups/new - * - save_matrix - core-changed.bin',
               'expect initial-log [smc] write b gen 8 frame 6',
               'expect initial-log [smc] park b gen 8 landed',
               'expect l3 release [smc] park b gen 8 landed'] if close else []),
        ])


def callback_bound_rows():
    for callback in ('loaded', 'legacy_load', 'blob_load'):
        legacy = callback == 'legacy_load'
        from_loaded = callback == 'loaded'
        length, digest = (64, 'd2b6b158') if legacy else (48, '9c68bf9e')
        load = [f'loaded bytes a {length} {digest}']
        register = 'register bound a -> ok'
        notify_a = 'callback loaded item 0'
        if from_loaded:
            trace = ['callback blob_load item 0 len 48', *load, notify_a, register]
        elif legacy:
            trace = ['callback legacy_load item 0 index 0', register,
                     'legacy a index 0 len 64', *load, f'{notify_a} after bound']
        else:
            trace = ['callback blob_load item 0 len 48', register, *load,
                     f'{notify_a} after bound']
        trace += [
            'callback loaded item 1 after bound',
            'loaded bytes b 48 0a52cbc1',
            f'inspect a frame 3 {length} {digest} blob loads {int(not legacy)}',
            'write a gen 5 frame 3',
            f'load callbacks: legacy_load {int(legacy)} loaded 2',
            f'blob_load callbacks: {int(not legacy)}',
        ]
        name = f"c-{callback.replace('_', '-')}-change-blob"
        yield '\n'.join([
            f'row {name} C l3 smoke benign',
            'smc 1', 'seed 67', 'frames 8',
            'initial item a storage=blob size=48 max=48',
            'restart item a storage=blob size=80 max=96',
            'item b storage=buffer size=48',
            *(['legacy a old', 'pre put old a 4 64'] if legacy else ['pre put a a 4 48']),
            'pre put b b 7 48',
            f'at 0 in {callback} register bound a',
            'at 3 inspect a',
            'at 3 write a 80',
            'expect register 0 - accepted',
            f'expect register 0 {callback} accepted',
            'expect undo=0 rec=0 notices=0 errs=0',
            *(['expect image close /s/{row}.old a 4 64'] if legacy else []),
            'expect image close /s/{row}.a a 5 80',
            'expect image close /s/{row}.b b 7 48',
            *([] if legacy else [
                f'expect l3 image a 4 48 saves/backups/{name} - * - save_matrix - core-changed.a',
            ]),
            'expect load a 5 /s/{row}.a',
            'expect load b 7 /s/{row}.b',
            'expect l3 stop close 8',
            'expect initial-log [smc] register same - -> ok',
            *(f'expect initial-log [smc] {marker}' for marker in trace),
            'expect l3 restart-log [smc] callback blob_load item 0 len 80',
            'expect l3 restart-log [smc] callback loaded item 0',
            'expect l3 restart-log [smc] callback loaded item 1',
            'expect l3 restart-log [smc] load callbacks: legacy_load 0 loaded 2',
            'expect l3 restart-log [smc] blob_load callbacks: 1',
        ])


def callback_buffer_row():
    return """row c-legacy-load-change-buffer C l3 smoke benign
smc 1
seed 71
frames 8
initial item a storage=buffer size=48 segs=2
restart item a storage=buffer size=96 segs=2
item b storage=buffer size=48 segs=2
legacy a old
pre put old a 23 64
pre put b b 7 24,24
at 0 in legacy_load register grow a
at 1 inspect a
at 8 inspect a
expect register 0 - accepted
expect register 0 legacy_load accepted
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.old a 23 64
expect image close /s/{row}.a a 23 48,48
expect image close /s/{row}.b b 7 24,24
expect load a 23 /s/{row}.a
expect load b 7 /s/{row}.b
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] callback legacy_load item 0 index 0
expect initial-log [smc] register grow a -> ok
expect initial-log [smc] legacy a index 0 len 64
expect initial-log [smc] legacy converted a 64 51f42ab5 -> 96 ef6d7f8c
expect initial-log [smc] callback loaded item 0 after grow
expect initial-log [smc] loaded bytes a 96 ef6d7f8c
expect initial-log [smc] callback loaded item 1 after grow
expect initial-log [smc] loaded bytes b 48 799fc9a4
expect initial-log [smc] inspect a frame 1 96 ef6d7f8c blob loads 0
expect initial-log [smc] inspect a frame 8 96 ef6d7f8c blob loads 0
expect initial-log [smc] load callbacks: legacy_load 1 loaded 2
expect restart-log [smc] callback loaded item 0
expect restart-log [smc] loaded bytes a 96 ef6d7f8c
expect restart-log [smc] callback loaded item 1
expect restart-log [smc] loaded bytes b 48 799fc9a4
expect restart-log [smc] load callbacks: legacy_load 0 loaded 2"""


def live_resize_rows(action, old_length, new_length, digest):
    for stop in ('kill', 'close'):
        close = stop == 'close'
        copies_cut = close and new_length < old_length
        frame = 8 if close else 6
        generation, length = (3, new_length) if close else (1, old_length)
        benign = '' if copies_cut else ' benign'
        yield '\n'.join([
            f'row l-{action}-live-{stop} L l3 smoke threads autosave{benign}',
            'smc 1', 'seed 61', 'frames 8', 'autosave 1',
            f'initial item a root=save_dir path=resize.bin storage=blob size={old_length} max=96',
            f'restart item a root=save_dir path=resize.bin storage=blob size={length} max=96',
            'item b root=save_dir path=control.bin size=64 segs=2',
            f'pre file /s/resize.bin a 1 {old_length}',
            'pre file /s/control.bin b 7 32,32',
            'at 2 host hold rename /s/resize.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            f'at 5 register {action} a',
            'at 5 inspect a held',
            'at 6 inspect a',
            *(['at 6 write b', 'at 6 park b 8', 'at 8 host flush',
               'at 8 host wait image /s/control.bin'] if close else ['at 6 kill']),
            f'expect image {stop} /s/resize.bin a {generation} {length}',
            f'expect image {stop} /s/control.bin b {8 if close else 7} 32,32',
            *([] if close else [f'expect image kill /s/resize.bin.auto.tmp a 2 {old_length}']),
            *([f'expect l1 image close undo:cut:/s/backups/resize a 2 {old_length}',
               f'expect l3 image a 2 {old_length} saves/backups/resize - * - save_matrix - cut.bin',
               'expect undo=1 rec=0 notices=1 errs=0'] if copies_cut else []),
            f'expect load a {generation} /s/resize.bin',
            f'expect load b {8 if close else 7} /s/control.bin',
            f'expect l3 stop {stop} {frame}',
            'expect l3 hold saves/resize.bin.auto.tmp',
            f'expect l3 image a 1 {old_length} saves/backups/resize - * - save_matrix - core-changed.bin',
            'expect initial-log [smc] register same - -> ok',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            f'expect initial-log [smc] register {action} a -> ok',
            'expect initial-log [smc] inspect a frame 5 writer held',
            f'expect initial-log [smc] inspect a frame 6 {new_length} {digest} blob loads 1',
            *(['expect l3 image b 7 32,32 saves/backups/control - * - save_matrix - core-changed.bin',
               'expect initial-log [smc] write b gen 8 frame 6',
               'expect initial-log [smc] park b gen 8 landed',
               'expect l3 release [smc] park b gen 8 landed'] if close else []),
        ])


def live_type_rows():
    for boundary, frame in (('before-fill', 5), ('after-fill', 6), ('close', 8)):
        close = boundary == 'close'
        filled = boundary != 'before-fill'
        stop = 'close' if close else 'kill'
        storage = 'buffer' if close else 'blob'
        generation = 4 if close else 1
        control_generation = 8 if close else 7
        benign = '' if close else ' benign'
        yield '\n'.join([
            f'row l-type-live-{boundary} L l3 smoke threads autosave{benign}',
            'smc 1', 'seed 67', 'frames 8', 'autosave 1',
            'initial item a root=save_dir path=typed.bin storage=blob size=48',
            f'restart item a root=save_dir path=typed.bin storage={storage} size=48',
            'item b root=save_dir path=control.bin size=64 segs=2',
            'pre file /s/typed.bin a 1 48',
            'pre file /s/control.bin b 7 32,32',
            'at 2 host hold rename /s/typed.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            # The departing BLOB has newer bytes than the held worker.
            'at 5 write a',
            'at 5 register type a',
            'at 5 inspect a',
            'at 5 inspect a held',
            *(['at 6 inspect a', 'at 6 inspect a held'] if filled else []),
            *(['at 6 write a', 'at 6 write b', 'at 6 park b 8',
               'at 8 host flush', 'at 8 host wait image /s/control.bin']
              if close else [f'at {frame} kill']),
            f'expect image {stop} /s/typed.bin a {generation} 48',
            f'expect image {stop} /s/control.bin b {control_generation} 32,32',
            *(['expect l1 image close undo:core-changed:/s/backups/typed a 3 48',
               'expect undo=1 rec=0 notices=1 errs=0'] if close else
              ['expect image kill /s/typed.bin.auto.tmp a 2 48',
               'expect undo=0 rec=0 notices=0 errs=0']),
            f'expect load a {generation} /s/typed.bin',
            f'expect load b {control_generation} /s/control.bin',
            f'expect l3 stop {stop} {frame}',
            'expect l3 hold saves/typed.bin.auto.tmp',
            # The recordless seed was copied before the held rename.
            'expect l3 image a 1 48 saves/backups/typed - * - 0001-* - save_matrix - core-changed.bin',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            'expect initial-log [smc] write a gen 3 frame 5',
            'expect initial-log [smc] register type a -> ok',
            'expect initial-log [smc] inspect a frame 5 48 9c68bf9e blob loads 1',
            'expect initial-log [smc] inspect a frame 5 writer held',
            *(['expect initial-log [smc] loaded bytes a 48 ae0b6087',
               'expect initial-log [smc] inspect a frame 6 48 ae0b6087 blob loads 1',
               'expect initial-log [smc] inspect a frame 6 writer held'] if filled else []),
            *(['expect l3 image a 3 48 saves/backups/typed - * - 0002-* - save_matrix - core-changed.bin',
               'expect l3 image b 7 32,32 saves/backups/control - * - save_matrix - core-changed.bin',
               'expect initial-log [smc] write a gen 4 frame 6',
               'expect initial-log [smc] write b gen 8 frame 6',
               'expect initial-log [smc] park b gen 8 landed',
               'expect l3 release [smc] park b gen 8 landed'] if close else []),
        ])


def live_move_rows():
    for boundary, frame in (('before-fill', 5), ('after-fill', 6), ('close', 8)):
        close = boundary == 'close'
        filled = boundary != 'before-fill'
        stop = 'close' if close else 'kill'
        generation = 8 if close else 7
        control_generation = 12 if close else 11
        yield '\n'.join([
            f'row l-move-live-{boundary} L l3 smoke threads autosave benign',
            'smc 1', 'seed 71', 'frames 8', 'autosave 1',
            'initial item a root=save_dir path=origin.bin size=64 segs=2',
            'restart item a root=save_dir path=moved.bin size=64 segs=2',
            'item b root=save_dir path=control.bin size=64 segs=2',
            'pre file /s/origin.bin a 1 32,32',
            'pre file /s/moved.bin a 7 32,32',
            'pre file /s/control.bin b 11 32,32',
            'at 2 host hold rename /s/origin.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            'at 5 write a',
            'at 5 register move a moved.bin',
            'at 5 inspect a held',
            'at 5 inspect a',
            *(['at 6 inspect a'] if filled else []),
            *(['at 6 write a', 'at 6 write b', 'at 6 park a 8',
               'at 7 park b 12', 'at 8 host flush',
               'at 8 host wait image /s/moved.bin',
               'at 8 host wait image /s/control.bin']
              if close else [f'at {frame} kill']),
            f'expect image {stop} /s/origin.bin a {3 if close else 1} 32,32',
            f'expect image {stop} /s/moved.bin a {generation} 32,32',
            f'expect image {stop} /s/control.bin b {control_generation} 32,32',
            *([] if close else ['expect image kill /s/origin.bin.auto.tmp a 2 32,32']),
            f'expect load a {generation} /s/moved.bin',
            f'expect load b {control_generation} /s/control.bin',
            f'expect l3 stop {stop} {frame}',
            'expect l3 hold saves/origin.bin.auto.tmp',
            'expect l3 image a 1 32,32 saves/backups/origin - * - save_matrix - core-changed.bin',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            'expect initial-log [smc] write a gen 3 frame 5',
            'expect initial-log [smc] register move a -> ok',
            'expect initial-log [smc] inspect a frame 5 writer not held',
            'expect initial-log [smc] inspect a frame 5 64 c693b470 blob loads 0',
            *(['expect initial-log [smc] loaded bytes a 64 4066d564',
               'expect initial-log [smc] inspect a frame 6 64 4066d564 blob loads 0']
              if filled else []),
            *(['expect l3 image a 7 32,32 saves/backups/moved - * - save_matrix - core-changed.bin',
               'expect l3 image b 11 32,32 saves/backups/control - * - save_matrix - core-changed.bin',
               'expect initial-log [smc] write a gen 8 frame 6',
               'expect initial-log [smc] write b gen 12 frame 6',
               'expect initial-log [smc] park a gen 8 landed',
               'expect initial-log [smc] park b gen 12 landed',
               'expect l3 release [smc] park b gen 12 landed'] if close else []),
        ])


def departure_rows():
    for writer, storage, size, sizes in (('idle', 'buffer', 64, '32,32'),
                                         ('live', 'blob', 48, '48'),
                                         ('retired', 'buffer', 64, '32,32')):
        held = writer != 'idle'
        tags = ' threads autosave' if held else ''
        frame = 9 if held else 3
        final_generation = 3 if held else 2
        sibling_generation = 8 if held else 7
        item = f'item a root=save_dir path=departed.bin storage={storage} size={size}'
        if storage == 'buffer':
            item += ' segs=2'
        yield '\n'.join([
            f'row l-drop-{writer}-kill L l3 smoke benign{tags}',
            'smc 1', 'seed 97', f'frames {frame + 1}',
            f'initial {item}', f'restart {item}',
            'item b root=save_dir path=sibling.bin size=64 segs=2',
            f'pre file /s/departed.bin a 1 {sizes}',
            'pre file /s/sibling.bin b 7 32,32',
            *(['autosave 1',
               'at 2 host hold rename /s/departed.bin.auto.tmp',
               'at 3 write a',
               'at 4 host flush',
               'at 5 host wait held',
               'at 5 park a held',
               'at 6 write b',
               'at 8 host flush',
               'at 8 park b 8',
               'at 9 host wait image /s/sibling.bin'] if held else []),
            f'at {frame} write a',
            *([f'at {frame} in blob_save inspect a'] if storage == 'blob' else []),
            f'at {frame} register drop a',
            f'at {frame} inspect b binding',
            f'at {frame} kill',
            f'expect l1 image pending /s/departed.bin a {final_generation} {sizes}',
            f'expect image kill /s/departed.bin a 1 {sizes}',
            f'expect image kill /s/sibling.bin b {sibling_generation} 32,32',
            *([f'expect image kill /s/departed.bin.auto.tmp a 2 {sizes}',
               'expect l3 hold saves/departed.bin.auto.tmp',
               f'expect l3 image a 1 {sizes} saves/backups/departed - * - save_matrix - core-changed.bin',
               'expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin',
               'expect initial-log [smc] write a gen 2 frame 3',
               'expect initial-log [smc] park a held seen',
               'expect initial-log [smc] write b gen 8 frame 6',
               'expect initial-log [smc] park b gen 8 landed'] if held else []),
            'expect load a 1 /s/departed.bin',
            f'expect load b {sibling_generation} /s/sibling.bin',
            f'expect l3 stop kill {frame}',
            f'expect initial-log [smc] write a gen {final_generation} frame {frame}',
            *([f'expect initial-log [smc] inspect a frame {frame} 48 2f665349 blob loads 1']
              if storage == 'blob' else []),
            'expect initial-log [smc] register drop a -> ok',
            f'expect initial-log [smc] inspect b frame {frame} sole binding sibling.bin',
        ])


def ownership_transition_rows():
    for kind, held in (('conflict', True), ('refused', False), ('refused', True)):
        conflict = kind == 'conflict'
        writer = 'live' if held else 'idle'
        tags = ' threads autosave' if held else ''
        frame = 9 if held else 3
        sibling = 8 if held else 7
        # The held refusal witnesses both old BLOB save callbacks.
        blob_sibling = held and not conflict
        shape = 'storage=blob' if blob_sibling else 'segs=2'
        sizes = '64' if blob_sibling else '32,32'
        yield '\n'.join([
            f'row l-{kind}-{writer}-kill L l3 smoke{tags}',
            'smc 1', 'seed 97', f'frames {frame + 1}',
            'item a root=save_dir path=incumbent.bin storage=blob size=48',
            f'item b root=save_dir path=sibling.bin size=64 {shape}',
            'pre file /s/incumbent.bin a 1 48',
            f'pre file /s/sibling.bin b 7 {sizes}',
            *(['autosave 1',
               'at 2 host hold rename /s/incumbent.bin.auto.tmp',
               'at 3 write a',
               'at 4 host flush',
               'at 5 host wait held',
               'at 5 park a held',
               'at 6 write b',
               'at 8 host flush',
               'at 8 park b 8',
               'at 9 host wait image /s/sibling.bin'] if held else ['at 3 write b']),
            *([f'at {frame} write a'] if not conflict else []),
            f'at {frame} register {kind} a',
            f'at {frame} inspect slot 0',
            f'at {frame} inspect slot 1',
            *(['at 9 inspect slot 2', 'at 9 inspect a held'] if conflict else []),
            f'at {frame} kill',
            'expect image kill /s/incumbent.bin a 1 48',
            f'expect image kill /s/sibling.bin b {sibling} {sizes}',
            *(['expect image kill /s/incumbent.bin.auto.tmp a 2 48',
               'expect l3 hold saves/incumbent.bin.auto.tmp',
               'expect l3 image a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin',
               'expect l3 restart-image a 11 48 saves/backups/incumbent - * - save_matrix - core-changed.bin',
               f'expect l3 image b 7 {sizes} saves/backups/sibling - * - save_matrix - core-changed.bin',
               'expect initial-log [smc] write a gen 2 frame 3',
               'expect initial-log [smc] park a held seen',
               'expect initial-log [smc] write b gen 8 frame 6',
               'expect initial-log [smc] park b gen 8 landed']
              if held else ['expect initial-log [smc] write b gen 8 frame 3']),
            'expect load a 1 /s/incumbent.bin',
            f'expect load b {sibling} /s/sibling.bin',
            f'expect l3 stop kill {frame}',
            'expect undo=0 rec=0 notices=1 errs=1',
            *(['expect l3 initial-log Item left out; it is not saved.',
               'expect l3 initial-log The core\'s save "a_x" could not be set up and is not being saved. Details are in the log.',
               'expect initial-log [smc] register conflict a -> ok',
               'expect initial-log [smc] issue item 2 field 22 verdict 1',
               'expect initial-log [smc] slot 0 frame 9 binding incumbent.bin',
               'expect initial-log [smc] slot 1 frame 9 binding sibling.bin',
               'expect initial-log [smc] slot 2 frame 9 binding none',
               'expect initial-log [smc] inspect a frame 9 writer held'] if conflict else [
               f'expect l1 image pending /s/incumbent.bin a {3 if held else 2} 48',
               *([] if held else ['expect l1 image pending /s/sibling.bin b 8 32,32']),
               f'expect initial-log [smc] write a gen {3 if held else 2} frame {frame}',
               'expect l3 initial-log Registration refused.',
               'expect l3 initial-log The core\'s save setup was refused; its saves may not be written. Details are in the log.',
               f'expect initial-log [smc] SET captured a gen {3 if held else 2} frame {frame}',
               *(['expect initial-log [smc] SET captured b gen 8 frame 9'] if blob_sibling else []),
               'expect initial-log [smc] register refused a -> refused',
               'expect initial-log [smc] issue item 4294967295 field 3 verdict 0',
               f'expect initial-log [smc] slot 0 frame {frame} binding none',
               f'expect initial-log [smc] slot 1 frame {frame} binding none',
            ]),
        ])


def save_receipt_row():
    return '''row l-save-files-receipt L l3 smoke threads
smc 1
seed 89
frames 6
item a root=save_dir path=held.bin storage=blob size=96 max=96 legacy_memory=rtc
item b root=save_dir path=sibling.bin size=64 segs=2 legacy_memory=save_ram
legacy a l-save-files-receipt.rtc
legacy b l-save-files-receipt.srm
pre file /s/held.bin a 1 96
at 2 host hold rename /s/held.bin.auto.tmp
at 3 register cut a
at 3 park a held
at 4 host save_files ok
at 4 host wait held
at 3 write a
at 3 write b
at 3 park b 2
at 5 host save_files memory
at 5 host kill
expect image kill /s/held.bin a 1 96
expect image kill /s/held.bin.auto.tmp a 2 48
expect image kill /s/sibling.bin b 1 32,32
expect l1 image kill undo:cut:/s/backups/held a 1 96
expect l1 image kill rec:/cfg/recovery/held a 2 48
expect l3 image a 1 96 saves/backups/held - * - save_matrix - cut.bin
expect l3 image a 2 48 recovery/held - * - save_matrix - unsaved.bin
expect load a 1 /s/held.bin
expect load b 1 /s/sibling.bin
expect l3 stop receipt
expect l3 hold saves/held.bin.auto.tmp
expect l3 save-files ok [smc] park a held pending
expect l3 save-files memory [smc] park b gen 2 pending
expect initial-log [smc] register cut a -> ok
expect initial-log [smc] park a held pending
expect initial-log [smc] park a held seen
expect initial-log [smc] write a gen 3 frame 3
expect initial-log [smc] write b gen 1 frame 3
expect initial-log [smc] park b gen 2 pending
expect l3 restart-log Unsaved progress for held.bin is in Save Backups. ("{root}/saves/held.bin" -> "{recovery_dir}")
expect l3 restart-log Unsaved progress: "{recovery}"'''


def ownership_close_rows():
    for kind in ('conflict', 'refused'):
        conflict = kind == 'conflict'
        sizes = '32,32' if conflict else '64'
        final_sizes = sizes if conflict else '128'
        unload = ' flags=unload_writes' if conflict else ''
        yield '\n'.join([
            f'row l-{kind}-live-close L l3 smoke threads autosave',
            'smc 1', 'seed 97', 'frames 10', 'autosave 1',
            f'item a root=save_dir path=incumbent.bin storage=blob size=48{unload}',
            *([f'item b root=save_dir path=sibling.bin size=64 segs=2{unload}']
               if conflict else [
                   'initial item b root=save_dir path=sibling.bin storage=blob size=64 max=128',
                   'restart item b root=save_dir path=sibling.bin storage=blob size=128 max=128',
               ]),
            'pre file /s/incumbent.bin a 1 48',
            f'pre file /s/sibling.bin b 7 {sizes}',
            'at 2 host hold rename /s/incumbent.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            'at 6 write b',
            'at 8 host flush',
            'at 8 park b 8',
            'at 9 host wait held_image /s/sibling.bin',
            *([] if conflict else [
                # No frame-start snapshot can resize b's old writer between
                # these SETs. Refusal has to retain its larger image separately.
                'at 9 register grow b',
                'at 9 inspect slot 0',
                'at 9 inspect slot 1',
                'at 9 inspect a held',
                'at 9 write a',
            ]),
            f'at 9 register {kind} a',
            'at 9 inspect slot 0',
            'at 9 inspect slot 1',
            *(['at 9 inspect slot 2', 'at 9 inspect a held'] if conflict else []),
            *(['at unload write a', 'at unload write b'] if conflict else []),
            'expect image held /s/incumbent.bin a 1 48',
            'expect image held /s/incumbent.bin.auto.tmp a 2 48',
            f'expect image held /s/sibling.bin b 8 {sizes}',
            'expect l3 image held a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin',
            f'expect l3 image held b 7 {sizes} saves/backups/sibling - * - save_matrix - core-changed.bin',
            'expect image close /s/incumbent.bin a 3 48',
            f'expect image close /s/sibling.bin b 9 {final_sizes}',
            'expect load a 3 /s/incumbent.bin',
            'expect load b 9 /s/sibling.bin',
            'expect l3 stop close 10',
            'expect l3 hold saves/incumbent.bin.auto.tmp',
            'expect l3 release [smc] shutdown frame 10',
            *([] if conflict else ['expect drain /s/incumbent.bin.auto.tmp']),
            'expect l3 image a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin',
            f'expect l3 image b 7 {sizes} saves/backups/sibling - * - save_matrix - core-changed.bin',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            'expect initial-log [smc] write b gen 8 frame 6',
            'expect initial-log [smc] park b gen 8 landed',
            'expect undo=0 rec=0 notices=1 errs=1',
            *(['expect l3 initial-log Item left out; it is not saved.',
               'expect l3 initial-log The core\'s save "a_x" could not be set up and is not being saved. Details are in the log.',
               'expect initial-log [smc] register conflict a -> ok',
               'expect initial-log [smc] issue item 2 field 22 verdict 1',
               'expect initial-log [smc] slot 0 frame 9 binding incumbent.bin',
               'expect initial-log [smc] slot 1 frame 9 binding sibling.bin',
               'expect initial-log [smc] slot 2 frame 9 binding none',
               'expect initial-log [smc] inspect a frame 9 writer held'] if conflict else [
               'expect initial-log [smc] register grow b -> ok',
               'expect initial-log [smc] slot 0 frame 9 binding incumbent.bin',
               'expect initial-log [smc] slot 1 frame 9 binding sibling.bin',
               'expect initial-log [smc] inspect a frame 9 writer held',
               'expect initial-log [smc] write a gen 3 frame 9',
               'expect l3 initial-log Registration refused.',
               'expect l3 initial-log The core\'s save setup was refused; its saves may not be written. Details are in the log.',
               'expect initial-log [smc] SET captured a gen 3 frame 9',
               'expect initial-log [smc] SET captured b gen 9 frame 9',
               'expect initial-log [smc] register refused a -> refused',
               'expect initial-log [smc] issue item 4294967295 field 3 verdict 0',
               'expect initial-log [smc] slot 0 frame 9 binding none',
               'expect initial-log [smc] slot 1 frame 9 binding none',
            ]),
        ])


def ownership_save_rows():
    # Both parks consume a host frame before the core resumes frame 9.
    yield '''row l-conflict-live-save L l3 smoke threads autosave
 smc 1
 seed 97
 frames 1200
 autosave 1
 item a root=save_dir path=incumbent.bin storage=blob size=48 legacy_memory=rtc
 item b root=save_dir path=sibling.bin size=64 segs=2 legacy_memory=save_ram
 legacy a l-conflict-live-save.rtc
 legacy b l-conflict-live-save.srm
 pre file /s/incumbent.bin a 1 48
 pre file /s/sibling.bin b 7 32,32
 at 2 host hold rename /s/incumbent.bin.auto.tmp
 at 3 write a
 at 4 host flush
 at 5 host wait held
 at 5 park a held
 at 6 write b
 at 8 host flush
 at 8 park b 8
 at 9 host wait before_save_image /s/sibling.bin
 at 9 register conflict a
 at 9 inspect slot 0
 at 9 inspect slot 1
 at 9 inspect slot 2
 at 9 write a
 at 9 inspect a held
 at 12 host save_files ok
 at 12 host kill
 expect image before-save /s/incumbent.bin a 1 48
 expect image before-save /s/incumbent.bin.auto.tmp a 2 48
 expect image before-save /s/sibling.bin b 8 32,32
 expect l3 image before-save a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin
 expect l3 image before-save b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
 expect image kill /s/incumbent.bin a 3 48
 expect image kill /s/incumbent.bin.auto.tmp a 2 48
 expect image kill /s/sibling.bin b 8 32,32
 expect l3 image a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin
 expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
 expect load a 3 /s/incumbent.bin
 expect load b 8 /s/sibling.bin
 expect l3 stop receipt
 expect l3 hold saves/incumbent.bin.auto.tmp
 expect l3 save-files ok [smc] inspect a frame 9 writer held
 expect undo=0 rec=0 notices=1 errs=1
 expect initial-log [smc] write a gen 2 frame 3
 expect initial-log [smc] park a held seen
 expect initial-log [smc] write b gen 8 frame 6
 expect initial-log [smc] park b gen 8 landed
 expect l3 initial-log Item left out; it is not saved.
 expect l3 initial-log The core's save "a_x" could not be set up and is not being saved. Details are in the log.
 expect initial-log [smc] register conflict a -> ok
 expect initial-log [smc] issue item 2 field 22 verdict 1
 expect initial-log [smc] slot 0 frame 9 binding incumbent.bin
 expect initial-log [smc] slot 1 frame 9 binding sibling.bin
 expect initial-log [smc] slot 2 frame 9 binding none
 expect initial-log [smc] write a gen 3 frame 9
 expect initial-log [smc] inspect a frame 9 writer held'''

    # Grow and refuse in one core frame, before the held writer can resize
    # its final slot or the sibling can take an ordinary autosave snapshot.
    yield '''row l-refused-live-save L l3 smoke threads autosave
 smc 1
 seed 97
 frames 1200
 autosave 1
 item a root=save_dir path=incumbent.bin storage=blob size=48 max=96
 item b root=save_dir path=sibling.bin storage=blob size=64
 pre file /s/incumbent.bin a 1 48
 pre file /s/sibling.bin b 7 64
 at 2 host hold rename /s/incumbent.bin.auto.tmp
 at 3 write a
 at 4 host flush
 at 5 host wait held
 at 5 park a held
 at 9 register grow a
 at 9 inspect slot 0
 at 9 inspect slot 1
 at 9 inspect a held
 at 9 write b
 at 9 register refused a
 at 9 inspect slot 0
 at 9 inspect slot 1
 at 11 host wait before_save_image /s/sibling.bin
 at 11 host save_files memory
 at 11 host kill
 expect image before-save /s/incumbent.bin a 1 48
 expect image before-save /s/incumbent.bin.auto.tmp a 2 48
 expect image before-save /s/sibling.bin b 8 64
 expect l3 image before-save a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin
 expect l3 image before-save b 7 64 saves/backups/sibling - * - save_matrix - core-changed.bin
 expect image kill /s/incumbent.bin a 1 48
 expect image kill /s/incumbent.bin.auto.tmp a 2 48
 expect image kill /s/sibling.bin b 8 64
 expect l1 image orphan /s/incumbent.bin a 3 96
 expect l1 retired-write /s/sibling.bin
 expect l3 image a 1 48 saves/backups/incumbent - * - save_matrix - core-changed.bin
 expect l3 restart-image a 11 48 saves/backups/incumbent - * - save_matrix - core-changed.bin
 expect l3 image b 7 64 saves/backups/sibling - * - save_matrix - core-changed.bin
 expect load a 1 /s/incumbent.bin
 expect load b 8 /s/sibling.bin
 expect l3 stop receipt
 expect l3 hold saves/incumbent.bin.auto.tmp
 expect l3 save-wait /s/sibling.bin
 expect l3 save-files memory [smc] slot 1 frame 9 binding none
 expect undo=0 rec=0 notices=1 errs=1
 expect initial-log [smc] write a gen 2 frame 3
 expect initial-log [smc] park a held seen
 expect initial-log [smc] register grow a -> ok
 expect initial-log [smc] slot 0 frame 9 binding incumbent.bin
 expect initial-log [smc] slot 1 frame 9 binding sibling.bin
 expect initial-log [smc] inspect a frame 9 writer held
 expect initial-log [smc] write b gen 8 frame 9
 expect l3 initial-log Registration refused.
 expect l3 initial-log The core's save setup was refused; its saves may not be written. Details are in the log.
 expect initial-log [smc] SET captured a gen 3 frame 9
 expect initial-log [smc] SET captured b gen 8 frame 9
 expect initial-log [smc] register refused a -> refused
 expect initial-log [smc] issue item 4294967295 field 3 verdict 0
 expect initial-log [smc] slot 0 frame 9 binding none
 expect initial-log [smc] slot 1 frame 9 binding none'''


def recovery_stream_rows():
    primary = '/s/{row}.a'
    # Claim both legacy slots so the command receipt covers only these items.
    for streak in (False, True):
        name = 'f-streak-recovery-buffer' if streak else 'f-write_once-recovery-buffer'
        fault = 'recovery-streak' if streak else 'recovery-once'
        yield '\n'.join([
            f'row {name} F', 'smc 1', 'seed 71', 'frames 8',
            'item a storage=buffer segs=24,40 legacy_memory=save_ram',
            'item clock storage=buffer size=32 legacy_memory=rtc',
            'pre put a a 1 24,40',
            'pre put clock clock 1 32',
            'at 3 write a',
            f'at 4 host fault {fault} {primary}',
            f'at 4 host recovery_save {"lost" if streak else "fallback"}',
            *(['at 5 host recovery_save lost'] if streak else ['at 5 host fault clear']),
            *(['at 6 host fault clear'] if streak else []),
            'at 7 host recovery_save retry',
            f'expect image retry {primary} a 1 24,40',
            f'expect image settled {primary} a 2 24,40',
            'expect image retry /s/{row}.clock clock 1 32',
            'expect image settled /s/{row}.clock clock 1 32',
            *([] if streak else [
                'expect image retry rec:/cfg/recovery/{row} a 2 24,40',
                'expect image settled rec:/cfg/recovery/{row} a 2 24,40',
            ]),
            f'expect recovery-attempts={2 if streak else 1}',
            f'expect undo=0 rec={0 if streak else 1} notices=2 errs={2 if streak else 1}',
        ])


def undo_stream_rows():
    primary = '/s/typed.bin'
    for streak in (False, True):
        fault = 'streak' if streak else 'write_once'
        yield '\n'.join([
            f'row f-{fault}-undo-blob F', 'smc 1', 'seed 67', 'frames 12',
            'initial item a root=save_dir path=typed.bin storage=blob size=48',
            'restart item a root=save_dir path=typed.bin storage=buffer size=48',
            'at 2 write a',
            f'at 3 host undo_begin {primary}',
            'at 4 write a',
            'at 5 register type a',
            'at 7 host undo_filled',
            'at 7 write a',
            f'at 8 host undo_save {"lost" if streak else "fallback"}',
            *(['at 9 host undo_save lost'] if streak else []),
            'at 10 host undo_release',
            'at 11 host undo_save retry',
            f'expect image established {primary} a 1 48',
            f'expect image filled {primary} a 2 48',
            f'expect image retry {primary} a 1 48',
            f'expect image settled {primary} a 3 48',
            f'expect image settled undo:core-changed:/s/backups/typed a {2 if streak else 1} 48',
            *([] if streak else [
                f'expect image retry rec-of:{primary} a 2 48',
                f'expect image settled rec-of:{primary} a 2 48',
            ]),
            f'expect load a 3 {primary}',
            'expect register 0 - accepted',
            'expect register 5 run accepted',
            'expect initial-log [smc] write a gen 1 frame 2',
            'expect initial-log [smc] write a gen 2 frame 4',
            'expect initial-log [smc] SET captured a gen 2 frame 5',
            'expect initial-log [smc] register type a -> ok',
            'expect initial-log [smc] loaded a gen 2',
            'expect initial-log [smc] write a gen 3 frame 7',
            'expect restart-log [smc] loaded a gen 3',
            'expect restart-log [smc] blob_load callbacks: 0',
            f'expect undo-attempts={2 if streak else 1} undo=1 rec={0 if streak else 1}',
        ])


def fc_completion_rows():
    yield """row f-write_once-worker-buffer F threads
smc 1
seed 129
frames 5
fps 1
autosave 1
item a storage=buffer size=64 segs=2
pre put a a 1 32,32
at 2 write a
at 3 host fault write-worker /s/{row}.a.auto.tmp
at 3 host hold retry /s/{row}.a.auto.tmp
at 3 host wait worker
at 3 host release
at 3 host hold renamed /s/{row}.a.auto.tmp
at 3 host wait worker
at 3 host check worker_recovered
expect undo=0 rec=0 notices=1 errs=0 faults=1
expect image retry /s/{row}.a a 1 32,32
expect image settled /s/{row}.a a 2 32,32
expect load a 2 /s/{row}.a
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] write a gen 2 frame 2
expect restart-log [smc] loaded a gen 2"""
    yield """row f-streak-worker-buffer F threads
smc 1
seed 130
frames 7
fps 1
autosave 1
item a storage=buffer size=64 segs=2
pre put a a 1 32,32
at 2 write a
at 3 host fault write-worker:2 /s/{row}.a.auto.tmp
at 3 host hold retry /s/{row}.a.auto.tmp
at 3 host wait worker
at 3 write a
at 4 host release
at 4 host hold retry /s/{row}.a.auto.tmp
at 4 host wait worker
at 4 write a
at 5 host release
at 5 host hold renamed /s/{row}.a.auto.tmp
at 5 host wait worker
at 5 host check worker_recovered
expect undo=0 rec=0 notices=1 errs=0 faults=2
expect image retry /s/{row}.a a 1 32,32
expect image settled /s/{row}.a a 4 32,32
expect load a 4 /s/{row}.a
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] write a gen 2 frame 2
expect initial-log [smc] write a gen 3 frame 3
expect initial-log [smc] write a gen 4 frame 4
expect restart-log [smc] loaded a gen 4"""
    yield """row f-write_once-undo-buffer F
smc 1
seed 69
frames 12
initial item a root=save_dir path=typed.bin storage=buffer size=48 segs=24,24
restart item a root=save_dir path=typed.bin storage=blob size=48
at 2 write a
at 3 host undo_begin /s/typed.bin
at 4 write a
at 5 register type a
at 7 host undo_filled
at 7 write a
at 8 host undo_save fallback
at 10 host undo_release
at 11 host undo_save retry
expect image established /s/typed.bin a 1 24,24
expect image filled /s/typed.bin a 2 24,24
expect image retry /s/typed.bin a 1 24,24
expect image settled /s/typed.bin a 3 48
expect image settled undo:core-changed:/s/backups/typed a 1 24,24
expect image retry rec-of:/s/typed.bin a 2 24,24
expect image settled rec-of:/s/typed.bin a 2 24,24
expect load a 3 /s/typed.bin
expect register 0 - accepted
expect register 5 run accepted
expect initial-log [smc] write a gen 1 frame 2
expect initial-log [smc] write a gen 2 frame 4
expect initial-log [smc] register type a -> ok
expect initial-log [smc] callback blob_load item 0 len 48
expect initial-log [smc] loaded a gen 2
expect initial-log [smc] write a gen 3 frame 7
expect restart-log [smc] loaded a gen 3
expect restart-log [smc] blob_load callbacks: 1
expect undo-attempts=1 undo=1 rec=1 notices=2 errs=0"""
    yield """row c-get_generation-fail-blob C threads
smc 1
seed 131
frames 10
fps 1
gen constant
autosave 1
item a storage=blob size=48
pre put a a 1 48
at 2 write a
at 3 host check generation_skipped
at 4 host check generation_stuck
at 4 write a
at 5 host hold renamed /s/{row}.a.auto.tmp
at 5 host wait worker
at 5 host check generation_published
expect undo=0 rec=0 notices=0 errs=0
expect image established /s/{row}.a a 1 48
expect image retry /s/{row}.a a 2 48
expect image settled /s/{row}.a a 3 48
expect load a 3 /s/{row}.a
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] write a gen 2 frame 2
expect initial-log [smc] write a gen 3 frame 4
expect restart-log [smc] loaded a gen 3
expect restart-log [smc] blob_load callbacks: 1"""
    yield """row c-can_snapshot-fail-blob C threads
smc 1
seed 132
frames 6
fps 30
snap never
gen null
autosave 1
item a storage=blob size=48
pre put a a 1 48
at 2 write a
at 3 host check snapshot_cap
expect undo=1 rec=0 notices=0 errs=0
expect image established /s/{row}.a a 1 48
expect image settled /s/{row}.a a 2 48
expect image settled undo:mid-save:/s/backups/{row} a 1 48
expect load a 2 /s/{row}.a
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] write a gen 2 frame 2
expect restart-log [smc] loaded a gen 2
expect restart-log [smc] blob_load callbacks: 1"""


def r_completion_rows():
    for mode, name, seed in (
        ('wrap', 'r-gen-wrap-buffer', 138),
        ('backwards', 'r-gen-backwards-buffer', 139),
    ):
        yield f"""row {name} R threads
smc 1
seed {seed}
frames 6
fps 1
gen {mode}
autosave 1
item a storage=buffer segs=24,24
pre put a a 1 24,24
at 2 host check generation_init
at 2 write a
at 3 host hold renamed /s/{{row}}.a.auto.tmp
at 3 host wait worker
at 3 host check generation_step 2
at 3 write a
at 4 host hold renamed /s/{{row}}.a.auto.tmp
at 4 host wait worker
at 4 host check generation_step 3
at 4 write a
at 5 host hold renamed /s/{{row}}.a.auto.tmp
at 5 host wait worker
at 5 host check generation_final 4
expect undo=0 rec=0 notices=0 errs=0
expect image settled /s/{{row}}.a a 4 24,24
expect load a 4 /s/{{row}}.a
expect initial-log [smc] loaded a gen 1
expect initial-log [smc] write a gen 2 frame 2
expect initial-log [smc] write a gen 3 frame 3
expect initial-log [smc] write a gen 4 frame 4
expect restart-log [smc] loaded a gen 4"""
    yield """row r-blob-tiny-autosave R l3 smoke threads autosave benign
smc 1
seed 133
frames 8
autosave 1
item a storage=blob size=1
at 3 write a
at 3 park a 1
at 4 host hold renamed /s/{row}.a.auto.tmp
at 4 host wait worker
at 4 host release
at 5 kill
expect undo=0 rec=0 notices=0 errs=0
expect image kill /s/{row}.a a 1 1
expect load a 1 /s/{row}.a
expect l3 stop kill 5
expect l3 restart-mode load-nosave
expect initial-log [smc] write a gen 1 frame 3
expect initial-log [smc] park a gen 1 landed
expect initial-log [smc] kill frame 5
expect restart-log [smc] loaded a none
expect restart-log [smc] loaded bytes a 1 3d0cb547
expect restart-log [smc] blob_load callbacks: 1"""
    yield """row r-buffer-zero-leading-seg R l3 smoke benign
smc 1
seed 134
frames 8
item a storage=buffer segs=0,1
item b storage=buffer size=48
at 3 write a
at 4 write b
expect register 0 - accepted
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.a a 1 0,1
expect image close /s/{row}.b b 1 48
expect load a 1 /s/{row}.a
expect load b 1 /s/{row}.b
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] write a gen 1 frame 3
expect initial-log [smc] write b gen 1 frame 4
expect restart-log [smc] loaded a none
expect restart-log [smc] loaded bytes a 1 8e0ba1ca
expect restart-log [smc] loaded b gen 1
expect restart-log [smc] loaded bytes b 48 e35b0bea"""
    yield """row r-legacy-refused-buffer R l3 smoke
smc 1
seed 135
frames 8
item a storage=buffer segs=32,32
legacy a old
refuse a 1
pre put old a 4 32,32
at 3 host save_files
at 4 write a
expect register 0 - accepted
expect undo=0 rec=0 notices=1 errs=0
expect absent 4 /s/{row}.a
expect image close /s/{row}.old a 4 32,32
expect image close /s/{row}.a a 1 32,32
expect load a 1 /s/{row}.a
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] callback legacy_load item 0 index 0
expect initial-log [smc] legacy a index 0 refused
expect l3 initial-log [WARN] [SRAM] The core could not convert "{root}/saves/r-legacy-refused-buffer.old"; it is kept as it was.
expect initial-log [smc] write a gen 1 frame 4
expect initial-log [smc] load callbacks: legacy_load 1 loaded 1
expect restart-log [smc] loaded a gen 1
expect restart-log [smc] load callbacks: legacy_load 0 loaded 1"""
    yield """row r-blob-load-refused R l3 smoke
smc 1
seed 136
frames 8
initial item a root=save_dir path=refused.bin storage=blob size=64 blob_load=refuse@1
restart item a root=save_dir path=refused.bin storage=blob size=64
pre file /s/refused.bin a 4 64
at 3 write a
expect register 0 - accepted
expect undo=1 rec=0 notices=1 errs=0
expect unreadable-notice refused.bin
expect image close /s/refused.bin a 1 64
expect l1 image close undo:unreadable:/s/backups/refused a 4 64
expect l3 image a 4 64 saves/backups/refused - * - save_matrix - unreadable.bin
expect load a 1 /s/refused.bin
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] callback blob_load item 0 len 64
expect initial-log [smc] blob_load a returned false on call 1
expect initial-log [smc] write a gen 1 frame 3
expect initial-log [smc] blob_load callbacks: 1
expect restart-log [smc] callback blob_load item 0 len 64
expect restart-log [smc] loaded a gen 1
expect restart-log [smc] blob_load callbacks: 1"""
    yield """row r-blob-save-refused-close R l3 smoke
smc 1
seed 137
frames 8
initial item refused root=absolute storage=blob size=48 blob_save=streak@1
restart item refused root=absolute storage=blob size=48
pre file /c/absolute/abs-refused.bin refused 1 48
at 4 write refused
expect register 0 - accepted
expect undo=0 rec=0 notices=0 errs=2
expect image close /c/absolute/abs-refused.bin refused 1 48
expect load refused 1 /c/absolute/abs-refused.bin
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] loaded refused gen 1
expect initial-log [smc] write refused gen 2 frame 4
expect initial-log [smc] blob_save refused returned false on call 1 for gen 2 frame 8
expect l3 initial-log [WARN] [SRAM] save_matrix: save item 0 "refused" ("refused"): blob_save = false for 48 bytes. See libretro.h, retro_save_blob_save_t. "{root}/content/absolute/abs-refused.bin" is not saved.
expect initial-log [smc] blob_save refused returned false on call 2 for gen 2 frame 8
expect restart-log [smc] loaded refused gen 1
expect restart-log [smc] blob_load callbacks: 1"""


def l_completion_rows():
    # Group 1: BUFFER -> BLOB storage change cuts (idle and held/retired).
    for boundary, frame in (('before-fill', 5), ('after-fill', 6)):
        filled = boundary == 'after-fill'
        yield '\n'.join([
            f'row l-type-idle-{boundary} L l3 smoke benign',
            'smc 1', 'seed 141', 'frames 8',
            'initial item a root=save_dir path=typed.bin size=64 segs=2',
            'restart item a root=save_dir path=typed.bin size=64 segs=2',
            'item b root=save_dir path=control.bin size=64 segs=2',
            'pre file /s/typed.bin a 1 32,32',
            'pre file /s/control.bin b 7 32,32',
            'at 3 write a',
            'at 5 register type a',
            'at 5 inspect a',
            *(['at 6 inspect a'] if filled else []),
            f'at {frame} kill',
            *([] if filled else ['expect l1 image pending /s/typed.bin a 2 32,32']),
            'expect image kill /s/typed.bin a 1 32,32',
            'expect image kill /s/control.bin b 7 32,32',
            'expect load a 1 /s/typed.bin',
            'expect load b 7 /s/control.bin',
            f'expect l3 stop kill {frame}',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] register type a -> ok',
            'expect initial-log [smc] inspect a frame 5 64 dce3e0cb blob loads 0',
            *(['expect initial-log [smc] callback blob_load item 0 len 64',
               'expect initial-log [smc] loaded a gen 2',
               'expect initial-log [smc] loaded bytes a 64 e05ed4d8',
               'expect initial-log [smc] inspect a frame 6 64 e05ed4d8 blob loads 1']
              if filled else []),
        ])

    for boundary, frame in (('before-fill', 9), ('after-fill', 10)):
        filled = boundary == 'after-fill'
        yield '\n'.join([
            f'row l-type-retired-{boundary} L l3 smoke threads autosave benign',
            'smc 1', 'seed 142', f'frames {frame + 2}', 'autosave 1',
            'initial item a root=save_dir path=typed.bin size=64 segs=2',
            'restart item a root=save_dir path=typed.bin size=64 segs=2',
            'item b root=save_dir path=sibling.bin size=64 segs=2',
            'pre file /s/typed.bin a 1 32,32',
            'pre file /s/sibling.bin b 7 32,32',
            'at 2 host hold rename /s/typed.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            'at 6 write b',
            'at 8 host flush',
            'at 8 park b 8',
            'at 9 host wait image /s/sibling.bin',
            'at 9 write a',
            'at 9 register type a',
            'at 9 inspect a',
            'at 9 inspect a held',
            *(['at 10 inspect a', 'at 10 inspect a held'] if filled else []),
            f'at {frame} kill',
            'expect l1 image pending /s/typed.bin a 3 32,32',
            'expect image kill /s/typed.bin a 1 32,32',
            'expect image kill /s/typed.bin.auto.tmp a 2 32,32',
            'expect image kill /s/sibling.bin b 8 32,32',
            'expect l3 hold saves/typed.bin.auto.tmp',
            'expect l3 image a 1 32,32 saves/backups/typed - * - save_matrix - core-changed.bin',
            'expect l3 restart-image a 11 32,32 saves/backups/typed - * - save_matrix - core-changed.bin',
            'expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin',
            'expect load a 1 /s/typed.bin',
            'expect load b 8 /s/sibling.bin',
            f'expect l3 stop kill {frame}',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            'expect initial-log [smc] write b gen 8 frame 6',
            'expect initial-log [smc] park b gen 8 landed',
            'expect initial-log [smc] write a gen 3 frame 9',
            'expect initial-log [smc] register type a -> ok',
            'expect initial-log [smc] inspect a frame 9 64 de07a81e blob loads 0',
            'expect initial-log [smc] inspect a frame 9 writer held',
            *(['expect initial-log [smc] callback blob_load item 0 len 64',
               'expect initial-log [smc] loaded a gen 3',
               'expect initial-log [smc] loaded bytes a 64 985f2e90',
               'expect initial-log [smc] inspect a frame 10 64 985f2e90 blob loads 1',
               'expect initial-log [smc] inspect a frame 10 writer held']
              if filled else []),
        ])

    # Group 2: Held BUFFER grow/cut pre-commit cuts.
    for action, seed, old_size, old_segs, new_size, digest in (
            ('grow', 143, 64, '32,32', 128, '7b8cd40c'),
            ('cut', 144, 128, '64,64', 64, '7d313ca4')):
        yield '\n'.join([
            f'row l-{action}-retired-kill L l3 smoke threads autosave benign',
            'smc 1', f'seed {seed}', 'frames 11', 'autosave 1',
            f'initial item a root=save_dir path=resize.bin size={old_size} segs=2',
            f'restart item a root=save_dir path=resize.bin size={old_size} segs=2',
            'item b root=save_dir path=sibling.bin size=64 segs=2',
            f'pre file /s/resize.bin a 1 {old_segs}',
            'pre file /s/sibling.bin b 7 32,32',
            'at 2 host hold rename /s/resize.bin.auto.tmp',
            'at 3 write a',
            'at 4 host flush',
            'at 5 host wait held',
            'at 5 park a held',
            'at 6 write b',
            'at 8 host flush',
            'at 8 park b 8',
            'at 9 host wait image /s/sibling.bin',
            f'at 9 register {action} a',
            'at 9 inspect slot 0',
            'at 9 inspect slot 1',
            'at 9 inspect a',
            'at 9 inspect a held',
            'at 9 kill',
            f'expect image kill /s/resize.bin a 1 {old_segs}',
            f'expect image kill /s/resize.bin.auto.tmp a 2 {old_segs}',
            'expect image kill /s/sibling.bin b 8 32,32',
            'expect l3 hold saves/resize.bin.auto.tmp',
            f'expect l3 image a 1 {old_segs} saves/backups/resize - * - save_matrix - core-changed.bin',
            f'expect l3 restart-image a 11 {old_segs} saves/backups/resize - * - save_matrix - core-changed.bin',
            'expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin',
            'expect load a 1 /s/resize.bin',
            'expect load b 8 /s/sibling.bin',
            'expect l3 stop kill 9',
            'expect initial-log [smc] write a gen 2 frame 3',
            'expect initial-log [smc] park a held seen',
            'expect initial-log [smc] write b gen 8 frame 6',
            'expect initial-log [smc] park b gen 8 landed',
            f'expect initial-log [smc] register {action} a -> ok',
            'expect initial-log [smc] slot 0 frame 9 binding resize.bin',
            'expect initial-log [smc] slot 1 frame 9 binding sibling.bin',
            f'expect initial-log [smc] inspect a frame 9 {new_size} {digest} blob loads 0',
            'expect initial-log [smc] inspect a frame 9 writer held',
        ])

    # Group 3: BUFFER segment repartition 32,32 -> 64 (idle and held).
    yield """row l-segs-idle-save L l3 smoke benign
smc 1
seed 145
frames 1200
initial item a root=save_dir path=segs.bin size=64 segs=2 legacy_memory=save_ram
restart item a root=save_dir path=segs.bin size=64 segs=1 legacy_memory=save_ram
item b root=save_dir path=sibling.bin size=64 segs=2 legacy_memory=rtc
legacy a l-segs-idle-save.srm
legacy b l-segs-idle-save.rtc
pre file /s/segs.bin a 1 32,32
pre file /s/sibling.bin b 7 32,32
at 5 register segs a
at 5 write b
at 5 inspect a
at 6 host save_files ok
at 6 host kill
expect image kill /s/segs.bin a 2 64
expect image kill /s/sibling.bin b 8 32,32
expect l3 image a 1 32,32 saves/backups/segs - * - save_matrix - core-changed.bin
expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
expect load a 2 /s/segs.bin
expect load b 8 /s/sibling.bin
expect l3 stop receipt
expect l3 save-files ok [smc] inspect a frame 5 64 a92371d6 blob loads 0
expect initial-log [smc] register segs a -> ok
expect initial-log [smc] write b gen 8 frame 5
expect initial-log [smc] inspect a frame 5 64 a92371d6 blob loads 0"""

    yield """row l-segs-idle-close L l3 smoke benign
smc 1
seed 145
frames 8
initial item a root=save_dir path=segs.bin size=64 segs=2
restart item a root=save_dir path=segs.bin size=64 segs=1
item b root=save_dir path=sibling.bin size=64 segs=2
pre file /s/segs.bin a 1 32,32
pre file /s/sibling.bin b 7 32,32
at 5 register segs a
at 5 inspect a
expect image close /s/segs.bin a 2 64
expect image close /s/sibling.bin b 7 32,32
expect l3 image a 1 32,32 saves/backups/segs - * - save_matrix - core-changed.bin
expect load a 2 /s/segs.bin
expect load b 7 /s/sibling.bin
expect l3 stop close 8
expect initial-log [smc] register segs a -> ok
expect initial-log [smc] inspect a frame 5 64 a92371d6 blob loads 0"""

    yield """row l-segs-retired-save L l3 smoke threads autosave benign
smc 1
seed 146
frames 1200
autosave 1
initial item a root=save_dir path=segs.bin size=64 segs=2 legacy_memory=save_ram
restart item a root=save_dir path=segs.bin size=64 segs=1 legacy_memory=save_ram
item b root=save_dir path=sibling.bin size=64 segs=2 legacy_memory=rtc
legacy a l-segs-retired-save.srm
legacy b l-segs-retired-save.rtc
pre file /s/segs.bin a 1 32,32
pre file /s/sibling.bin b 7 32,32
at 2 host hold rename /s/segs.bin.auto.tmp
at 3 write a
at 4 host flush
at 5 host wait held
at 5 park a held
at 6 write b
at 8 host flush
at 8 park b 8
at 9 host wait before_save_image /s/sibling.bin
at 9 register segs a
at 9 inspect slot 0
at 9 inspect slot 1
at 9 inspect a
at 9 inspect a held
at 12 host save_files ok
at 12 host kill
expect image before-save /s/segs.bin a 1 32,32
expect image before-save /s/segs.bin.auto.tmp a 2 32,32
expect image before-save /s/sibling.bin b 8 32,32
expect l3 image before-save a 1 32,32 saves/backups/segs - * - save_matrix - core-changed.bin
expect l3 image before-save b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
expect image kill /s/segs.bin a 3 64
expect image kill /s/segs.bin.auto.tmp a 2 32,32
expect image kill /s/sibling.bin b 8 32,32
expect l3 image a 1 32,32 saves/backups/segs - * - save_matrix - core-changed.bin
expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
expect load a 3 /s/segs.bin
expect load b 8 /s/sibling.bin
expect l3 stop receipt
expect l3 hold saves/segs.bin.auto.tmp
expect l3 save-files ok [smc] inspect a frame 9 writer held
expect initial-log [smc] write a gen 2 frame 3
expect initial-log [smc] park a held seen
expect initial-log [smc] write b gen 8 frame 6
expect initial-log [smc] park b gen 8 landed
expect initial-log [smc] register segs a -> ok
expect initial-log [smc] slot 0 frame 9 binding segs.bin
expect initial-log [smc] slot 1 frame 9 binding sibling.bin
expect initial-log [smc] inspect a frame 9 64 0f599dd0 blob loads 0
expect initial-log [smc] inspect a frame 9 writer held"""

    yield """row l-segs-retired-close L l3 smoke threads autosave benign
smc 1
seed 146
frames 10
autosave 1
initial item a root=save_dir path=segs.bin size=64 segs=2
restart item a root=save_dir path=segs.bin size=64 segs=1
item b root=save_dir path=sibling.bin size=64 segs=2
pre file /s/segs.bin a 1 32,32
pre file /s/sibling.bin b 7 32,32
at 2 host hold rename /s/segs.bin.auto.tmp
at 3 write a
at 4 host flush
at 5 host wait held
at 5 park a held
at 6 write b
at 8 host flush
at 8 park b 8
at 9 host wait held_image /s/sibling.bin
at 9 register segs a
at 9 inspect slot 0
at 9 inspect slot 1
at 9 inspect a
at 9 write a
at 9 inspect a held
expect image held /s/segs.bin a 1 32,32
expect image held /s/segs.bin.auto.tmp a 2 32,32
expect image held /s/sibling.bin b 8 32,32
expect l3 image held a 1 32,32 saves/backups/segs - * - save_matrix - core-changed.bin
expect l3 image held b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
expect image close /s/segs.bin a 4 64
expect image close /s/sibling.bin b 8 32,32
expect l3 image a 1 32,32 saves/backups/segs - * - save_matrix - core-changed.bin
expect l3 image b 7 32,32 saves/backups/sibling - * - save_matrix - core-changed.bin
expect load a 4 /s/segs.bin
expect load b 8 /s/sibling.bin
expect l3 stop close 10
expect l3 hold saves/segs.bin.auto.tmp
expect l3 release [smc] shutdown frame 10
expect initial-log [smc] write a gen 2 frame 3
expect initial-log [smc] park a held seen
expect initial-log [smc] write b gen 8 frame 6
expect initial-log [smc] park b gen 8 landed
expect initial-log [smc] register segs a -> ok
expect initial-log [smc] slot 0 frame 9 binding segs.bin
expect initial-log [smc] slot 1 frame 9 binding sibling.bin
expect initial-log [smc] inspect a frame 9 64 0f599dd0 blob loads 0
expect initial-log [smc] write a gen 4 frame 9
expect initial-log [smc] inspect a frame 9 writer held"""


def v_completion_rows():
    yield """row v-buffer-size0 V l3 smoke benign
smc 1
seed 147
frames 8
item a storage=buffer segs=0,0
item b storage=buffer segs=32,32
at 3 write a
at 4 write b
at 5 inspect a
expect register 0 - accepted
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.b b 1 32,32
expect load b 1 /s/{row}.b
expect l3 load a none /s/{row}.a
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] write a gen 1 frame 3
expect initial-log [smc] write b gen 1 frame 4
expect initial-log [smc] inspect a frame 5 0 811c9dc5 blob loads 0
expect restart-log [smc] loaded a none
expect restart-log [smc] loaded bytes a 0 811c9dc5
expect restart-log [smc] loaded b gen 1"""
    yield """row v-buffer-size0-preseeded V l3 smoke benign
smc 1
seed 148
frames 8
item a storage=buffer segs=0,0
item b storage=buffer segs=32,32
pre put a a 4 48
at 3 write a
at 4 write b
at 5 inspect a
expect register 0 - accepted
expect undo=0 rec=0 notices=0 errs=0
expect image close /s/{row}.a a 4 48
expect image close /s/{row}.b b 1 32,32
expect load b 1 /s/{row}.b
expect l3 load a none /s/{row}.a
expect l3 stop close 8
expect l3 restart-mode load-nosave
expect initial-log [smc] register same - -> ok
expect initial-log [smc] write a gen 1 frame 3
expect initial-log [smc] write b gen 1 frame 4
expect initial-log [smc] inspect a frame 5 0 811c9dc5 blob loads 0
expect restart-log [smc] loaded a none
expect restart-log [smc] loaded bytes a 0 811c9dc5
expect restart-log [smc] loaded b gen 1"""


def s_completion_rows():
    """Area S completion: sustained repeated port moves and burst cadence."""
    yield """row s-portmove S soak benign
smc 1
seed 149
frames 122
autosave 1
item a size=64 segs=2 port=1
item b size=48 segs=1
at 1 host check portmove_init
every 4 write a
every 3 write b
every 10 register move a
every 13 register port a
at 62 host check portmove_save
at 93 host check portmove_worker
at 122 host check portmove_final
expect image established /s/{row}.a a 15 32,32
expect image established /s/{row}.b b 20 48
expect image close /s/{row}.a a 30 32,32
expect image close /s/{row}.b b 40 48
expect load a 30 /s/{row}.a
expect load b 40 /s/{row}.b"""
    for seed, fps in ((150, 1), (151, 60), (152, 240)):
        yield f"""row s-burst-{fps} S soak threads benign
smc 1
seed {seed}
fps {fps}
frames 2
gen monotonic
snap burst:4
autosave 1
item a size=64 segs=2
item b storage=blob size=64
pre put a a 1 32,32
pre put b b 1 64
at 1 host check burst_cadence
expect image settled /s/{{row}}.a a 6 32,32
expect image settled /s/{{row}}.b b 6 64
expect load a 6 /s/{{row}}.a
expect load b 6 /s/{{row}}.b"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    sections = chain(
        ['# Generated by gen.py. row NAME AREA [TAGS ...]'],
        in_memory_rows(),
        ownership_rows(),
        callback_bound_rows(),
        [callback_buffer_row()],
        live_add_rows(),
        live_resize_rows('grow', 48, 96, 'babf6a65'),
        live_resize_rows('cut', 96, 48, 'd57afeab'),
        live_type_rows(),
        live_move_rows(),
        departure_rows(),
        ownership_transition_rows(),
        ownership_close_rows(),
        ownership_save_rows(),
        [save_receipt_row()],
        map('\n'.join, chain(lifecycle_rows(), interruption_chain_rows(), unload_cut_rows(),
                             callback_cut_rows(),
                             [live_undo_cut_row(), native_sharing_row()],
                             map(registration_row, registration_shapes()))),
        recovery_stream_rows(),
        undo_stream_rows(),
        fc_completion_rows(),
        r_completion_rows(),
        l_completion_rows(),
        v_completion_rows(),
        s_completion_rows(),
    )
    generated = '\n\n'.join(sections) + '\n'
    names = set()
    for line in generated.splitlines():
        if not line.startswith('row '):
            continue
        _, name, area, *tags = line.split()
        if name in names:
            sys.exit(f'duplicate scenario: {name}')
        if area not in 'RLFCVSK' or len(area) != 1:
            sys.exit(f'{name}: unknown area {area}')
        tags = set(tags)
        if (('l3-only' in tags and 'l3' not in tags)
                or ('smoke' in tags and ('l3' not in tags or 'soak' in tags))
                or ('native-windows' in tags and (
                    not {'threads', 'autosave', 'l3-only'} <= tags
                    or {'linux', 'shim', 'smoke'} & tags))):
            sys.exit(f'{name}: contradictory applicability tags')
        names.add(name)
    if not names:
        sys.exit('no scenarios generated')
    if not args.check:
        sys.stdout.write(generated)
    elif Path(__file__).with_name('scenarios.smt').read_text() != generated:
        sys.exit('scenarios.smt is stale; regenerate with gen.py')


if __name__ == '__main__':
    main()
