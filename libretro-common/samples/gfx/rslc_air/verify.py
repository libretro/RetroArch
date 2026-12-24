#!/usr/bin/env python3
"""The bitcode of each .metallib through LLVM's reader and verifier.

  verify.py <opt> <a.metallib> ..."""
import struct
import subprocess
import sys

bad = 0
for path in sys.argv[2:]:
    with open(path, 'rb') as f:
        data = f.read()
    at = struct.unpack_from('<Q', data, 72)[0]
    # LLVM has no code for air64, and asks for none with another triple
    done = subprocess.run([sys.argv[1], '-mtriple=x86_64-linux-gnu', '-passes=verify',
                           '-disable-output', '-'], input=data[at:], capture_output=True)
    if done.returncode:
        print('FAIL %s: %s' % (path, done.stderr.decode(errors='replace').strip()))
        bad += 1
print('%d modules, %d refused' % (len(sys.argv) - 2, bad))
sys.exit(bad != 0)
