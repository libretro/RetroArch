#!/usr/bin/env python3
"""dxgi_latency_wait() cut from the tree and run against a stand-in latency
object, and the drivers held to one turn before each present: a present
without one gives back a turn it never took, and the latency grows."""
import os, re, subprocess, sys, tempfile

TOP = os.path.abspath(os.path.join(os.path.dirname(__file__), '../../..'))


def read(path):
    with open(os.path.join(TOP, path), encoding='utf-8') as f:
        return f.read()


def function(src, name):
    m = re.search(r'^(?:static )?\w+ %s\([^;{]*\)\n\{.*?^\}\n' % name, src, re.M | re.S)
    if not m:
        sys.exit('no %s()' % name)
    return m.group(0)


def presents():
    bad = 0
    for drv, call in (('d3d11', r'd3d11_present\('),
                      ('d3d12', r'd3d12_present\(|dx12_inject_black_frame\(')):
        src = read('gfx/drivers/%s.c' % drv)
        own = drv + '_gfx_frame_body'
        names = ['d3d11_present_last_body', own] if drv == 'd3d11' else \
                ['d3d12_present_retained_once', 'd3d12_present_last', own]
        for name in names:
            body = function(src, name)
            turn, turns = False, 0
            for m in re.finditer(r'%s_latency_wait\(|%s|\belse\b' % (drv, call), body):
                if 'latency_wait' in m.group(0):
                    turn = True
                    turns += 1
                elif m.group(0) == 'else':
                    # the frame's present is one of two
                    turn = turn or 'wait_for_vblank < 0' in body[max(0, m.start() - 700):m.start()]
                elif not turn:
                    print('FAIL: %s(): a present without a turn' % name)
                    bad = 1
                else:
                    turn = False
            if not turns:
                print('FAIL: %s() takes no turn' % name)
                bad = 1
        if re.search(r'WaitForSingleObject\w*\([^;]*frameLatency', src):
            print('FAIL: %s.c waits on the object itself' % drv)
            bad = 1
    if not bad:
        print('ok  : every present of both drivers takes a turn first')
    return bad


def main():
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(tmp, 'latency.inc'), 'w') as f:
            f.write(function(read('gfx/common/dxgi_common.c'), 'dxgi_latency_wait'))
        exe = os.path.join(tmp, 'test.exe')
        subprocess.check_call([os.environ.get('CC', 'cc'), '-std=gnu99', '-Wall', '-Werror']
                              + os.environ.get('CFLAGS', '').split()
                              + ['-I', tmp, '-o', exe,
                                 os.path.join(os.path.dirname(os.path.abspath(__file__)), 'test.c')])
        rc = subprocess.call(os.environ.get('RUNNER', '').split() + [exe])
    return presents() or rc


sys.exit(main())
