#!/usr/bin/env python3
"""The kernels RetroArch gives Metal as its own binary, run without a Mac.

The bytes that ship are taken from where they are embedded, LLVM makes this
machine's code of them, and the recorder's own code dispatches it: PyroWave's
encoder and decoder against the CPU's codec, and the capture kernel against
the pixels it is to make. Needs LLVM (llvm-dis, opt and llc), GNU C and
x86-64; 77 without."""
from pathlib import Path
import os
import platform
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
COMMON = ROOT / 'libretro-common'


def tool(name):
    for each in [name] + ['%s-%d' % (name, v) for v in range(23, 14, -1)]:
        if shutil.which(each):
            return each
    print('SKIP: needs LLVM\'s %s' % name)
    sys.exit(77)


def binaries(header, name, unit):
    """Each array called @name in @header, macOS's and then iOS's"""
    found = re.findall(r'static const [\w ]+ %s\[\] = \{(.*?)\};' % name, header.read_text(encoding='ascii'), re.S)
    assert len(found) == 2, name
    return [b''.join(int(v.rstrip('U'), 16).to_bytes(unit, 'little') for v in re.findall(r'0x[0-9a-fA-F]+U?', each))
            for each in found]


def main():
    if platform.machine() != 'x86_64' or sys.platform != 'linux':
        print('SKIP: for Linux on x86-64')
        return 77
    dis, opt, llc = tool('llvm-dis'), tool('opt'), tool('llc')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    flags = ['-O2', '-Wall', '-Wextra', '-Werror', '-DHAVE_THREADS', '-I' + str(COMMON / 'include')]
    shaders = COMMON / 'formats/pyrowave/shaders/rpyrowave_shaders.h'
    kernels = {'capture': binaries(ROOT / 'record/shaders/capture_metal_air.h', 'record_capture_metal_air', 1)}
    for stage in ('color', 'dwt', 'packet'):
        kernels[stage] = binaries(shaders, 'rpyrowave_shader_%s_air' % stage, 4)
    with tempfile.TemporaryDirectory(prefix='metal-air-kernels-') as temporary:
        tmp = Path(temporary)
        code = {}
        for system in (1, 0):
            objects = {}
            for name, both in kernels.items():
                data = both[system]
                assert data[:4] == b'MTLB' and struct.unpack_from('<Q', data, 16)[0] == len(data), name
                at = struct.unpack_from('<Q', data, 72)[0]
                text = subprocess.run([dis, '-', '-o', '-'], input=data[at:], capture_output=True, check=True).stdout.decode()
                wanted = 'air64-apple-' + ('ios' if system else 'macosx')
                assert wanted in text, name
                text = re.sub(r'^target (datalayout|triple) = .*\n', '', text, flags=re.M)
                # the same function for both, as far as this machine goes: run once
                code.setdefault(name, []).append(re.findall(r'^(?:define|declare|@|  ).*', text, re.M))
                assert code[name][0] == code[name][-1], name
                if system:
                    continue
                text = text.replace('@main0', '@kernel_' + name)
                (tmp / 'kernel.ll').write_text(text)
                subprocess.run([opt, '-mtriple=x86_64-linux-gnu', '-passes=verify,default<O2>', str(tmp / 'kernel.ll'),
                                '-o', str(tmp / 'kernel.bc')], check=True)
                objects[name] = str(tmp / (name + '.o'))
                subprocess.run([llc, '-relocation-model=pic', '-filetype=obj', str(tmp / 'kernel.bc'),
                                '-o', objects[name]], check=True)
            for test, names, sources in () if system else (
                    ('capture', ['capture'], []),
                    ('pyrowave', ['color', 'dwt', 'packet'], [
                        ROOT / 'record/record_pyrowave_metal.c', ROOT / 'record/record_pyrowave_metal_runtime.c',
                        ROOT / 'record/record_gpu_queue.c', COMMON / 'queues/retro_spsc.c',
                        *(COMMON / 'formats/pyrowave' / f for f in ('rpyrowave.c', 'rpyrowave_gpu.c', 'rpyrowave_image.c'))])):
                exe = str(tmp / test)
                subprocess.run(cc + flags + ['-std=gnu89', str(HERE / (test + '_air_test.c')), str(HERE / 'air_cpu.c')]
                               + [str(s) for s in sources] + [objects[n] for n in names] + ['-lm', '-o', exe], check=True)
                print('--', test, flush=True)
                subprocess.run([exe], check=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
