#!/usr/bin/env python3
"""Build the harness from the drivers' actual allocation and swap loops."""
import pathlib
import re

here = pathlib.Path(__file__).resolve().parent
root = here.parents[2]


def block(source, start):
    # Mask comments and literals without changing brace positions.
    masked = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"',
                    lambda m: ' ' * len(m[0]), source, flags=re.S)
    opening = masked.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    return source[start:end]


parts = []
chains = {'d3d11': 'd3d11_chain_t', 'd3d12': 'd3d12_filter_chain_t'}
# A screen preset's flags are read from the chain's lent state
reads = {'d3d11': r'if \(d3d11_chain_feedback\(c, i\)\)',
         'd3d12': r'if \(d3d12_chain_feedback\(c, i\)\)'}
for driver in ('d3d11', 'd3d12'):
    source = (root / 'gfx' / 'drivers' / (driver + '.c')).read_text()
    parts.append(block(source,
                       source.index('static bool ' + driver + '_chain_feedback(')))
    # The render-target sharing the allocation loop plans and borrows
    # through, as shipped
    for name in ('static void ' + driver + '_pass_release_rt(',
                 'static bool ' + driver + '_semantics_read(',
                 'static void ' + driver + '_chain_plan_reads(',
                 'static bool ' + driver + '_chain_borrow_target('):
        parts.append(block(source, source.index(name)))
        if name.endswith('_semantics_read('):
            start = source.index('typedef struct', source.index(name))
            end = source.index('} ' + driver + '_share_plan_t;', start)
            parts.append(source[start:end] + '} ' + driver
                         + '_share_plan_t;')
    start = source.index('static void ' + driver + '_chain_init_render_targets(')
    parts.append(block(source, start))
    match = re.search(
        r'for \(i = 0; i < c->shader_preset->passes; i\+\+\)\s*\{\s*'
        + driver + r'_pass_t \*pass\s*= &c->pass\[i\];\s*'
        r'(' + reads[driver] + ')', source)
    if not match:
        raise RuntimeError('feedback swap loop missing: ' + driver)
    parts.append('static void swap_' + driver + '(' + chains[driver] + ' *c)\n'
                 '{ unsigned i; for (i = 0; i < c->shader_preset->passes; i++)\n'
                 '{ ' + driver + '_pass_t *pass = &c->pass[i];\n'
                 + block(source, match.start(1)) + '\n} }')

# D3D10 shares no targets: its allocation loop alone
source = (root / 'gfx' / 'drivers' / 'd3d10.c').read_text()
for name in ('static bool d3d10_chain_feedback(',
             'static void d3d10_chain_init_render_targets(d3d10_video_t* d3d10,\n'
             '      d3d10_chain_t *c, unsigned width'):
    parts.append(block(source, source.index(name)))

# Metal: when its main chain's targets are sized again
source = (root / 'gfx' / 'drivers' / 'metal.m').read_text()
for name in ('static void metal_main_view_update_render_targets('
             'metal_main_view_t *view)\n{',
             'static void metal_main_view_sync_viewport('
             'metal_main_view_t *view)\n{'):
    parts.append(block(source, source.index(name)))

(here / 'driver_code.inc').write_text('\n\n'.join(parts) + '\n')
