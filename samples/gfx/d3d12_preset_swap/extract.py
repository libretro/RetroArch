#!/usr/bin/env python3
"""Extract how the shipping driver lets its main preset go."""
import pathlib
import re
here = pathlib.Path(__file__).resolve().parent
source = (here.parents[2] / 'gfx/drivers/d3d12.c').read_text()
masked = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"',
                lambda m: ' ' * len(m[0]), source, flags=re.S)
parts = []
for name in ('d3d12_descriptor_heap_range_alloc',
             'd3d12_descriptor_heap_range_free',
             'd3d12_chain_samplers_unref', 'd3d12_sampler_table_gpu',
             'd3d12_sampler_table', 'd3d12_chain_samplers',
             'd3d12_retired_release', 'd3d12_retired_read',
             'd3d12_retired_tick',
             'd3d12_retired_flush', 'd3d12_retired_push',
             'd3d12_main_samplers',
             'd3d12_views_free_chains', 'd3d12_media_chain_let_go',
             'd3d12_shader_preset_let_go', 'd3d12_shader_preset_drop'):
    match = re.search(r'^static (?:bool|void|unsigned|UINT64|D3D12_CPU_DESCRIPTOR_HANDLE) '
                      + name + r'\([^;{]*\)\n\{',
                      source, re.M)
    end = match.end()
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    parts.append(source[match.start():end])
(here / 'driver_code.inc').write_text('\n\n'.join(parts) + '\n')
