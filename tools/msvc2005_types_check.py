#!/usr/bin/env python3
"""Check conversions VC8 rejects even when GCC and Clang accept them."""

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
        '-Isamples/audio/jack_runtime', '-DHAVE_DYLIB', '-DHAVE_JACK',
        '-DHAVE_PIX16', '-DHAVE_GLSL', '-DHAVE_MENU', '-DHAVE_CONFIGFILE', '-DHAVE_THREADS',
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
    for source, name in (
            ('gfx/video_shader_parse.c', 'video_shader_watch_preset_files'),
            ('audio/drivers/jack.c', 'ja_init'),
            ('audio/drivers/jack.c', 'ja_device_list_new'),
            ('gfx/gfx_thumbnail.c', 'gfx_spread_close'),
            ('menu/drivers/pix16.c', 'pix16_icon_index'),
            ('menu/drivers/pix16.c', 'pix16_icon_free'),
            ('menu/drivers/pix16.c', 'pix16_wiz_walk_publish'),
            ('gfx/gfx_thumbnail.c', 'gfx_spread_list')):
        for node in nodes(function_body(source, name)):
            if (node.get('kind') == 'ImplicitCastExpr' and node.get('castKind') == 'BitCast'
                    and node['type']['qualType'] == 'void *'):
                src = node['inner'][0]['type']['qualType']
                if 'const ' in src and src.endswith('**'):
                    errors.append('C4090: ' + name + ' passes ' + src + ' as void *')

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
    print('ok    VC8 JACK ports, thumbnail and Pix16 indexes, file watch context and menu button bounds')


if __name__ == '__main__':
    check()
