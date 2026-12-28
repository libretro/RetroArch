#!/usr/bin/env python3
"""Validate emitted modules with only their required Vulkan feature settings."""
import argparse
from pathlib import Path
import struct
import subprocess
import tempfile


def flags(path):
    if path.name == 'unsized_uniform.spv':
        # VK_EXT_shader_uniform_buffer_unsized_array permits the runtime
        # array in Uniform/Block; std430 also requires standard UBO layout.
        # SPIRV-Tools before v2025.5 does not know that extension: see
        # as_storage_buffer().
        return ['--target-env', 'vulkan1.1', '--uniform-buffer-standard-layout']
    return ['--target-env', 'vulkan1.1' if path.name == 'subgroup.spv' else 'vulkan1.0']


def read_words(path):
    return list(struct.unpack('<' + 'I' * (path.stat().st_size // 4), path.read_bytes()))


def write_words(path, words):
    path.write_bytes(struct.pack('<' + 'I' * len(words), *words))


def as_storage_buffer(words):
    """The module with each uniform block that ends in a runtime array
    declared a BufferBlock, which any validator lets have one; all else in
    it, the layout included, is still there to be checked."""
    words, instructions, at = list(words), [], 5
    while at < len(words):
        count = words[at] >> 16
        assert count and at + count <= len(words), 'Malformed fixture instruction'
        instructions.append((at, words[at] & 0xffff, words[at + 1:at + count]))
        at += count
    arrays = {w[0] for _, op, w in instructions if op == 29}         # OpTypeRuntimeArray
    blocks = {w[0] for _, op, w in instructions if op == 30 and arrays & set(w[1:])}
    changed = 0
    for at, op, w in instructions:
        if op == 71 and w[0] in blocks and w[1:] == [2]:             # OpDecorate Block
            words[at + 2] = 3                                        # BufferBlock
            changed += 1
    assert changed, 'No uniform block with a runtime array in the emitted fixture'
    return words


def validate_unsized(validator, path, directory):
    """Checks the module as emitted, or as a storage buffer where the
    validator is too old for it; returns the file that it took."""
    result = subprocess.run([validator] + flags(path) + [str(path)],
                            capture_output=True, text=True, timeout=30)
    if result.returncode == 0:
        print(f'[pass] Vulkan SPIR-V: {path.name}', flush=True)
        return path
    assert 'OpTypeRuntimeArray-04680' in result.stderr, result.stderr
    stand_in = Path(directory) / path.name
    write_words(stand_in, as_storage_buffer(read_words(path)))
    subprocess.run([validator] + flags(stand_in) + [str(stand_in)], check=True, timeout=30)
    print(f'[pass] Vulkan SPIR-V: {path.name} (as a storage buffer: this spirv-val '
          'predates VK_EXT_shader_uniform_buffer_unsized_array)', flush=True)
    return stand_in


def reject_bad_offset(validator, path):
    words = read_words(path)
    at, changed = 5, False
    while at < len(words):
        count, opcode = words[at] >> 16, words[at] & 0xffff
        assert count and at + count <= len(words), 'Malformed fixture instruction'
        # The struct's final float[3] is at std430 offset 76. A deliberately
        # unaligned offset must still fail despite the enabled feature rules.
        if opcode == 72 and count == 5 and words[at + 2:at + 5] == [4, 35, 76]:
            words[at + 4] = 75
            changed = True
            break
        at += count
    assert changed, 'No intended std430 member found in the emitted fixture'
    with tempfile.TemporaryDirectory(prefix='rslc-invalid-offset-') as directory:
        bad = Path(directory) / 'unaligned.spv'
        write_words(bad, words)
        result = subprocess.run([validator] + flags(path) + [str(bad)],
                                capture_output=True, text=True, timeout=30)
    assert result.returncode != 0 and '75' in result.stderr and 'align' in result.stderr, (
        'Validator did not reject the deliberately unaligned member', result.stderr)
    print('[pass] Vulkan validator rejects unaligned extended UBO member', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--validator', default='spirv-val')
    args = parser.parse_args()
    paths = sorted(args.directory.glob('*.spv'))
    assert paths and (args.directory / 'unsized_uniform.spv') in paths, 'Missing emitted fixtures'
    with tempfile.TemporaryDirectory(prefix='rslc-unsized-uniform-') as directory:
        for path in paths:
            if path.name == 'unsized_uniform.spv':
                unsized = validate_unsized(args.validator, path, directory)
                continue
            subprocess.run([args.validator] + flags(path) + [str(path)], check=True, timeout=30)
            print(f'[pass] Vulkan SPIR-V: {path.name}', flush=True)
        reject_bad_offset(args.validator, unsized)


if __name__ == '__main__':
    main()
