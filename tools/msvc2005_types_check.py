#!/usr/bin/env python3
"""Check two conversions VC8 rejects even when GCC and Clang accept them."""

import json
from pathlib import Path
import subprocess
import sys


def nodes(node):
    yield node
    for child in node.get('inner', []):
        yield from nodes(child)


def function_body(source, name):
    text = subprocess.check_output([
        'clang', '-std=gnu99', '-fsyntax-only', '-I.', '-Ilibretro-common/include',
        '-Ideps', '-Ideps/rcheevos/include', '-Iinput/include', '-DRARCH_INTERNAL',
        '-DHAVE_GLSL', '-DHAVE_MENU', '-DHAVE_CONFIGFILE', '-DHAVE_THREADS',
        '-Xclang', '-ast-dump=json', '-Xclang', '-ast-dump-filter=' + name, source
    ], cwd=Path(__file__).resolve().parents[1], text=True)
    # Clang writes separate JSON values for prototypes and definitions.
    decoder = json.JSONDecoder()
    text = text.strip()
    while text:
        decl, end = decoder.raw_decode(text)
        text = text[end:].lstrip()
        if decl.get('name') == name:
            for child in decl.get('inner', []):
                if child.get('kind') == 'CompoundStmt':
                    return child
    sys.exit('Missing function body for ' + name)


def check():
    errors = []
    for node in nodes(function_body('gfx/video_shader_parse.c', 'video_shader_watch_preset_files')):
        if node.get('castKind') == 'BitCast' and node['type']['qualType'] == 'void *':
            src = node['inner'][0]['type']['qualType']
            if 'const ' in src and src.endswith('**'):
                errors.append('C4090: shader watcher passes ' + src + ' as void *')

    for node in nodes(function_body('menu/menu_driver.c', 'menu_button_textures_init')):
        if node.get('opcode') in ('<', '<=', '>', '>='):
            for operand in node['inner']:
                if operand.get('castKind') != 'IntegralCast':
                    continue
                src = operand['inner'][0]
                # VC8 accepts the menu symbol enum constants in the outer loop.
                if src.get('referencedDecl', {}).get('kind') == 'EnumConstantDecl':
                    continue
                if (operand['type']['qualType'] == 'unsigned int'
                        and src['type']['qualType'] == 'int'):
                    errors.append('C4018: signed operand in unsigned menu button comparison')
    if errors:
        sys.exit('\n'.join(errors))
    print('ok    VC8 file watch context and menu button bounds')


if __name__ == '__main__':
    check()
