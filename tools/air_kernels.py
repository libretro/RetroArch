#!/usr/bin/env python3
"""The compute kernels RetroArch ships as Metal's own binary, made of their
GLSL by the compiler in libretro-common (tools/glsl_air.c). Needs a C
compiler and no Mac.

  air_kernels.py           makes PyroWave's again, of its committed GLSL
  air_kernels.py --check   says whether what is committed is what it makes

The capture kernel's are made by record/shaders/generate_metal.py."""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
COMMON = ROOT / 'libretro-common'
PYROWAVE = COMMON / 'formats/pyrowave/shaders/precompiled'
TARGETS = ('macos', 'ios')


def compiler(directory, cc=None):
    """glsl_air, built in @directory: a function of (target, path) to bytes"""
    tool = Path(directory) / 'glsl_air'
    shaders = COMMON / 'gfx/shaders'
    subprocess.run(shlex.split(cc or os.environ.get('CC', 'cc')) + [
        '-O1', '-DRSLC_AIR', '-DRSLC_EXTENDED', '-DRSLC_NO_DXBC',
        '-I' + str(COMMON / 'include'), '-I' + str(shaders), '-o', str(tool), str(ROOT / 'tools/glsl_air.c'),
        *(str(shaders / name) for name in ('rslc_front.c', 'rslc_ir.c', 'rslc_emit.c', 'rslc_air.c')),
        str(COMMON / 'hash/lrc_hash.c'), '-lm'], check=True)

    def compile_one(target, path):
        out = Path(directory) / 'out.metallib'
        subprocess.run([str(tool), target, str(path), str(out)], check=True)
        return out.read_bytes()
    return compile_one


def without_sampler(text):
    """A texture no sampler of the HLSL reads is a combined one in GLSL, with
    a sampler nobody would give to Metal: it is a read-only image instead."""
    for name in re.findall(r'uniform sampler2D (\w*SPIRV_Cross_DummySampler);', text):
        text = re.sub(r'layout\(binding = (\d+)\) uniform sampler2D %s;' % name,
                      r'layout(binding = \1, rgba32f) uniform readonly image2D %s;' % name, text)
        text, n = re.subn(r'texelFetch\(%s, (ivec3\(.*\)\.xy), 0\)' % name, r'imageLoad(%s, \1)' % name, text)
        if not n or text.count(name) != n + 1:
            raise ValueError('A use of %s this does not know' % name)
    return text


def pyrowave(directory, cc=None):
    """What there is of PyroWave's .comp in @directory: (name, manifest entry, bytes)"""
    result = []
    with tempfile.TemporaryDirectory(prefix='air-kernels-') as temporary:
        compile_one = compiler(temporary, cc)
        for stage in ('color', 'dwt', 'packet'):
            path = Path(temporary) / (stage + '.comp')
            path.write_text(without_sampler((Path(directory) / path.name).read_text(encoding='ascii')))
            for target in TARGETS:
                data = compile_one(target, path)
                result.append(('%s.%s.metallib' % (stage, target), {
                    'bytes': len(data), 'language': 'AIR_' + target.upper(),
                    'sha256': hashlib.sha256(data).hexdigest(),
                    'symbol': 'rpyrowave_shader_%s_air' % stage, 'text': False}, data))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    manifest = json.loads((PYROWAVE / 'manifest.json').read_text(encoding='utf-8'))
    for name, info, data in pyrowave(PYROWAVE):
        if args.check:
            if not (PYROWAVE / name).is_file() or (PYROWAVE / name).read_bytes() != data:
                raise SystemExit('%s is not what the compiler makes: run tools/air_kernels.py' % name)
        else:
            (PYROWAVE / name).write_bytes(data)
            manifest['artifacts'][name] = info
    if not args.check:
        (PYROWAVE / 'manifest.json').write_bytes((json.dumps(manifest, indent=2, sort_keys=True) + '\n').encode())
    print('PyroWave Metal binaries ' + ('match their GLSL' if args.check else 'written: now tools/pyrowave_embed_shaders.py'))


if __name__ == '__main__':
    main()
