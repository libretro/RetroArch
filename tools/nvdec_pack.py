#!/usr/bin/env python3
"""Explicit generation/check of the committed CUDA packing program; never a build step."""
from pathlib import Path
import argparse
import json
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--check', action='store_true')
a = p.parse_args()
root = Path(__file__).resolve().parents[1]
source = root / 'gfx/common/nvdec_video_pack.ptx'
target = source.with_suffix('.h')
expected = ('/* Generated from nvdec_video_pack.ptx; CUDA driver JIT, no build-time compiler. */\n'
            'static const char nvdec_pack_ptx[] =\n' +
            ''.join('   ' + json.dumps(line + '\n') + '\n'
                    for line in source.read_text(encoding='utf-8').splitlines()) + '   ;\n')
if a.check:
    if target.read_text(encoding='utf-8') != expected:
        raise SystemExit('NVDEC packing header is stale; run tools/nvdec_pack.py')
    print('NVDEC packing header matches PTX')
else:
    target.write_text(expected, encoding='utf-8', newline='\n')
