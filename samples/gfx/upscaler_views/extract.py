#!/usr/bin/env python3
"""Extract the Vulkan and D3D12 temporal-upscaler and video-views
functions from gfx/drivers/vulkan.c and gfx/drivers/d3d12.c so the test
drives the shipping code directly against gfx/video_views.c."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[3]
vk_src = (root / 'gfx/drivers/vulkan.c').read_text(encoding='utf-8')
d3d_src = (root / 'gfx/drivers/d3d12.c').read_text(encoding='utf-8')
dxgi_src = (root / 'gfx/common/dxgi_common.c').read_text(encoding='utf-8')


def mask(source):
    return re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"',
                  lambda m: ' ' * len(m[0]), source, flags=re.S)


def function(source, masked, name):
    match = re.search(
        r'(?:static )?(?:bool|void|int|unsigned|VkFormat) '
        + re.escape(name)
        + r'\([^;]*?\)\s*\{', masked)
    if not match:
        raise RuntimeError('function missing: ' + name)
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    return source[match.start():end]


def brace_block(source, masked, start):
    opening = masked.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    return source[start:end]


vk_masked = mask(vk_src)
d3d_masked = mask(d3d_src)

# Check ordering inside vulkan_frame(): vulkan_upscale_input() must run
# before OpenXR, view preparation, fit checks and view image sizing.
vk_frame = function(vk_src, vk_masked, 'vulkan_frame')
vk_frame_m = mask(vk_frame)
up_pos = vk_frame_m.find('vulkan_upscale_input(')
prep_pos = vk_frame_m.find('vulkan_views_prepare(')
xr_pos = vk_frame_m.find('vulkan_xr_plan(')
dims_pos = vk_frame_m.find('vulkan_views_src_dims(')
imgs_pos = vk_frame_m.find('vulkan_views_images(')
vk_order_ok = (up_pos >= 0 and prep_pos >= 0 and xr_pos >= 0
               and dims_pos >= 0 and imgs_pos >= 0
               and up_pos < prep_pos and up_pos < xr_pos
               and up_pos < dims_pos and up_pos < imgs_pos)

# Extract the view-map scaling block right after vulkan_upscale_input()
# in vulkan_frame() when present, so the test runs the shipping logic.
vk_map_match = re.search(
    r'if \(\s*vk->views\.upscaled && video_info->views\.num_views[^;{]*\{',
    vk_frame_m)
if vk_map_match:
    vk_scale_body = brace_block(vk_frame, vk_frame_m, vk_map_match.start())
else:
    vk_scale_body = '(void)vk; (void)video_info;'

# Check ordering and repeat guard inside d3d12_gfx_frame_body():
# d3d12_upscale_input() must be gated on frame and run before
# d3d12_views_setup().
d3d_frame = function(d3d_src, d3d_masked, 'd3d12_gfx_frame_body')
d3d_frame_m = mask(d3d_frame)
d3d_up_pos = d3d_frame_m.find('d3d12_upscale_input(')
d3d_setup_pos = d3d_frame_m.find('d3d12_views_setup(')
d3d_guard_match = re.search(
    r'if\s*\(\s*d3d12->ngx\s*&&\s*frame\s*\)\s*\{', d3d_frame_m)
d3d_guard_ok = (
    d3d_guard_match is not None
    and 'd3d12_upscale_input(' in brace_block(
        d3d_frame, d3d_frame_m, d3d_guard_match.start())
)
d3d_order_ok = (d3d_up_pos >= 0 and d3d_setup_pos >= 0
                and d3d_up_pos < d3d_setup_pos and d3d_guard_ok)

# Check that vulkan_frame() guards vulkan_hw_level_view() with
# !vk->views.upscaled and reads views_map in its in-place loop.
vk_hw_lvl = re.search(
    r'if\s*\([^;]*?!vk->views\.upscaled[^;]*?\)\s*views_in_place\s*=\s*vulkan_hw_level_view\(',
    vk_frame_m, flags=re.S)
vk_inplace_match = re.search(
    r'if\s*\(\s*views_in_place\s*\)\s*\{', vk_frame_m)
vk_inplace_ok = (
    vk_hw_lvl is not None
    and vk_inplace_match is not None
    and 'views_map->views[i]' in brace_block(
        vk_frame, vk_frame_m, vk_inplace_match.start())
)

parts = [
    '#define VULKAN_UPSCALES_BEFORE_VIEWS %d' % (1 if vk_order_ok else 0),
    '#define VULKAN_INPLACE_SCALED %d' % (1 if vk_inplace_ok else 0),
    '#define D3D12_UPSCALES_BEFORE_VIEWS %d' % (1 if d3d_order_ok else 0),
]

for name in ('vulkan_upscale_input',
             'vulkan_views_borrow_mask',
             'vulkan_xr_view_inputs',
             'vulkan_views_src_dims',
             'vulkan_views_src_format',
             'vulkan_srgb_to_unorm',
             'vulkan_views_images',
             'vulkan_views_copy',
             'vulkan_views_vp',
             'vulkan_views_draw_stock',
             'vulkan_views_sci',
             'vulkan_views_draw_direct'):
    parts.append(function(vk_src, vk_masked, name))

parts.append(
    'static void vulkan_frame_scale_views(vk_t *vk,\n'
    '      const video_frame_info_t *video_info)\n'
    '{\n'
    '   vk->views.map = NULL;\n'
    '   ' + vk_scale_body + '\n'
    '}')

parts.append(function(dxgi_src, mask(dxgi_src), 'dxgi_latency_wait'))
for name in ('d3d12_frame_storage', 'd3d12_output_lookup', 'd3d12_hw_direct_submitted',
             'd3d12_hw_direct_slot_retire', 'd3d12_hw_direct_lookup', 'd3d12_latency_wait',
             'd3d12_upscale_input',
             'd3d12_views_draw_direct',
             'd3d12_view_reads_in_place',
             'd3d12_views_setup',
             'd3d12_views_render'):
    parts.append(function(d3d_src, d3d_masked, name))

Path(sys.argv[1]).write_text('\n\n'.join(parts) + '\n', encoding='utf-8')
