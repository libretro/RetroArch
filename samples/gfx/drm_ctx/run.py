#!/usr/bin/env python3
"""Cut the KMS GL context's HDR probe and its buffer swap from
gfx/drivers_context/drm_ctx.c, and run them against a scripted libdrm,
GBM and EGL (drm_ctx_test.c)."""
import os
import re
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', '..'))


def function(src, name):
    m = re.search(r'^static \w+ \**' + name + r'\([^;{]*\)\n\{\n.*?^\}\n',
                  src, re.M | re.S)
    if not m:
        sys.exit('drm_ctx.c has no ' + name)
    return m.group(0)


with open(os.path.join(ROOT, 'gfx', 'drivers_context', 'drm_ctx.c'),
          newline='') as f:
    text = f.read().replace('\r\n', '\n')
m = re.search(r'^typedef struct gfx_ctx_drm_data\n\{.*?^\} gfx_ctx_drm_data_t;\n',
              text, re.M | re.S)
if not m:
    sys.exit('drm_ctx.c has no gfx_ctx_drm_data_t')
struct = m.group(0)

# One property at a time, where the probe still has it so
helper = ''
if 'gfx_ctx_drm_connector_prop(' in text:
    helper = function(text, 'gfx_ctx_drm_connector_prop')

with tempfile.TemporaryDirectory() as work:
    with open(os.path.join(work, 'shipping_struct.inc'), 'w') as f:
        f.write(struct)
    with open(os.path.join(work, 'shipping.inc'), 'w') as f:
        f.write(helper + function(text, 'gfx_ctx_drm_hdr_probe')
                + function(text, 'gfx_ctx_drm_swap_buffers'))
    exe = os.path.join(work, 'drm_ctx_test')
    flags = subprocess.check_output(
        ['pkg-config', '--cflags', 'libdrm', 'gbm', 'egl'], text=True)
    subprocess.check_call(
        [os.environ.get('CC', 'cc'), '-Wall', '-Werror', '-std=gnu99', '-g',
         '-DHAVE_EGL', '-I' + work, '-I' + ROOT,
         '-I' + os.path.join(ROOT, 'libretro-common', 'include')]
        + shlex.split(flags) + shlex.split(os.environ.get('CFLAGS', ''))
        + ['-o', exe, os.path.join(HERE, 'drm_ctx_test.c'),
           os.path.join(ROOT, 'gfx', 'common', 'drm_hdr.c'), '-lm'])
    sys.exit(subprocess.call([exe]))
