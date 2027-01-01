#!/usr/bin/env python3
"""Check conversions VC8 rejects even when GCC and Clang accept them."""

import json
import re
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


def griffin_errors():
    """Stream Clang's text AST so the whole Windows build fits in memory."""
    root = Path(__file__).resolve().parents[1]
    build = subprocess.check_output([
        'make', '-Bn', '-f', 'Makefile.griffin', 'platform=windows_msvc2005_x86',
        'griffin/griffin.o'
    ], cwd=root, stderr=subprocess.STDOUT, text=True)
    command = next((line.split() for line in build.splitlines()
                    if line.rstrip().endswith(' griffin/griffin.c')), [])
    defines = [arg for arg in command if arg.startswith('-D')]
    if '-DHAVE_GRIFFIN=1' not in defines or '-D_WIN32' not in defines:
        sys.exit('Could not extract VC8 Griffin defines from Makefile.griffin')

    # MinGW d3d8types.h supplies D3DCOLORVALUE without setting the guard
    # that dxgitype.h checks before defining the same type.
    # VC8 rpcndr.h defines small even when MinGW leaves it available.
    args = ['clang', '--target=i686-w64-windows-gnu',
            '-DD3DCOLORVALUE_DEFINED', '-Dsmall=char',
            '-I.', '-Ilibretro-common/include', '-Ideps', '-Ideps/rcheevos/include',
            '-Iinput/include', '-Igfx/include', '-fsyntax-only', '-Xclang',
            '-ast-dump', '-Werror=declaration-after-statement'] + defines + ['griffin/griffin.c']
    errors = []
    function = b''
    casts = 0
    pending = False
    with subprocess.Popen(args, cwd=root, stdout=subprocess.PIPE) as proc:
        # The child immediately following an implicit void * bitcast gives
        # its source type, including arrays after array-to-pointer decay.
        for line in proc.stdout:
            if pending and re.search(rb"'const [^']+\*\*'", line):
                errors.append('C4090: ' + function.decode(errors='replace').strip()
                              + '\n' + line.decode(errors='replace').strip())
            if b'FunctionDecl ' in line:
                function = line
            pending = b"'void *' <BitCast>" in line and b'ImplicitCastExpr ' in line
            if pending:
                casts += 1
        if proc.wait() or not casts:
            sys.exit('Windows Griffin syntax or implicit pointer cast scan failed')
    return errors


def missing_names():
    """Names MinGW's headers have and VC8's SDK does not."""
    root = Path(__file__).resolve().parents[1]
    names = re.compile(r'\bMAPVK_\w+')
    errors = []
    for folder in ('gfx', 'input', 'ui', 'frontend'):
        for path in sorted((root / folder).rglob('*.[ch]')):
            text = path.read_text(encoding='utf-8', errors='replace')
            text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
            for name in sorted(set(names.findall(text))):
                if not re.search(r'#\s*define\s+' + name + r'\b', text):
                    errors.append('C2065: %s uses %s, which VC8\'s SDK does not define'
                                  % (path.relative_to(root), name))
    return errors


def check():
    errors = missing_names()
    if "--griffin" in sys.argv:
        errors += griffin_errors()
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
        sys.exit('FAIL  VC8 types\n' + '\n'.join(errors))
    print('ok    VC8 JACK ports, thumbnail and Pix16 indexes, file watch context and menu button bounds')


if __name__ == '__main__':
    check()
