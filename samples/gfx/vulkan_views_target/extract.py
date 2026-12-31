#!/usr/bin/env python3
"""Exercise Vulkan's shipping target allocation, shared retry policy
and the XR draw: what it draws straight into the runtime's images, the
slots it cannot draw, and the format and pass it draws them in."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[3]
driver = (root / 'gfx/drivers/vulkan.c').read_text()
shared = (root / 'gfx/video_views_draw.h').read_text()


def function(source, name):
    masked = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"',
                    lambda m: ' ' * len(m[0]), source, flags=re.S)
    match = re.search(r'(?:static )?(?:VIDEO_NOINLINE )?'
                      r'(?:const math_matrix_4x4 \*|bool|void|int|unsigned|uint32_t|float|VkFormat|VkRenderPass|VkPipeline|vulkan_filter_chain_t \*) *'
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


parts = [function(driver, name) for name in
         ('vulkan_render_pass_retire', 'vulkan_views_retire', 'vulkan_views_free_retired',
          'vulkan_views_retire_chain', 'vulkan_window_image_target',
          'vulkan_views_make',
          'vulkan_views_hdr_direct_of', 'vulkan_views_hdr_direct',
          'vulkan_views_preset_hdr', 'vulkan_views_chain_target_of',
          'vulkan_views_fp16_update', 'vulkan_views_chain_target',
          'vulkan_views_allowed', 'vulkan_views_publish',
          'vulkan_views_compose_fail', 'vulkan_views_compose_reset',
          'vulkan_views_hdr_semantics', 'vulkan_hdr_pipelines_make',
          'vulkan_target_render_pass', 'vulkan_views_target_make',
          'vulkan_views_target_pass', 'vulkan_views_target_premult',
          'vulkan_views_target_stock', 'vulkan_views_target_hdr',
          'vulkan_views_target_stock_hdr',
          'vulkan_views_targets_free', 'vulkan_views_own_moved',
          'vulkan_window_encodes',
          'vulkan_window_needs_image', 'vulkan_window_ui_direct_ok',
          'vulkan_window_stock',
          'vulkan_window_output_stale', 'vulkan_window_buffers',
          'vulkan_window_kept_wanted', 'vulkan_window_pass_for',
          'vulkan_window_output', 'vulkan_window_acquire',
          'vulkan_window_present')]
for name in ('VV_FN', 'VV_DRV', 'VV_CHAIN', 'VV_PER_SCREEN',
             'VV_CREATE_STOCK', 'VV_RETIRE_CHAIN', 'VV_SYNC_PARAMS',
             'VV_TARGET', 'VV_TARGET_MAKE', 'VV_TARGET_RETIRE',
             'VV_OWN_RETIRE', 'VV_OWN_FREE'):
    match = re.search(r'^#define ' + name + r'(?:\(|[ \t]|$).*$', driver,
                      re.M)
    if not match:
        raise RuntimeError('binding missing: ' + name)
    parts.append(match[0])
parts.append(function(shared, 'VV_FN(target_ensure)'))
parts.append(function(shared, 'VV_FN(target_drop)'))
parts.append(function(driver, 'vulkan_views_stack_canvas'))
parts.append(function(driver, 'vulkan_views_placement_chain'))
parts.append(function(driver, 'vulkan_srgb_to_unorm'))
parts.append(function(driver, 'vulkan_views_prepare_members_for'))
frontend = (root / 'gfx/video_driver.c').read_text()
for name in ('video_driver_views_layout_params', 'video_driver_views_layout',
             'video_driver_views_without_blends'):
    parts.append(function(frontend, name))
parts.append(function(driver, 'vulkan_window_can_compose'))
parts.append(function(driver, 'vulkan_window_image_ensure'))
parts.append(function(driver, 'vulkan_views_vp'))
parts.append(function(driver, 'vulkan_views_sci'))
parts.append(function(driver, 'vulkan_xr_inset'))
parts.append(function(driver, 'vulkan_views_target_use'))
parts.append(function(driver, 'vulkan_views_image_passes'))
parts.append(function(driver, 'vulkan_set_projection'))
parts.append(function(driver, 'vulkan_set_rotation'))
parts.append(function(driver, 'vulkan_views_turn_mvp'))
parts.append(function(driver, 'vulkan_views_member_mvp'))
parts.append(function(driver, 'vulkan_views_offscreen'))
parts.append(function(driver, 'vulkan_views_draw_final'))
parts.append(function(driver, 'vulkan_views_draw_pass'))
parts.append(function(driver, 'vulkan_views_shade_members_for'))
parts.append(function(driver, 'vulkan_xr_stack_chain'))
parts.append(function(driver, 'vulkan_xr_stage_member'))
parts.append(function(driver, 'vulkan_xr_draw_member'))
parts.append(function(driver, 'vulkan_xr_draw_stack'))
parts.append(function(driver, 'vulkan_xr_draw_screen'))
parts.append(function(driver, 'vulkan_xr_slot_ensure'))
parts.append(function(driver, 'vulkan_xr_copy_ui'))
parts.append(function(driver, 'vulkan_xr_eye_views'))
parts.append(function(driver, 'vulkan_xr_draw_projection'))
parts.append(function(driver, 'vulkan_xr_preset_gen'))
parts.append(function(driver, 'vulkan_xr_same'))
parts.append(function(driver, 'vulkan_xr_keep'))
parts.append(function(driver, 'vulkan_xr_stock'))
parts.append(function(driver, 'vulkan_xr_stock_screens'))
parts.append(function(driver, 'vulkan_xr_chains_frame'))
parts.append(function(driver, 'vulkan_xr_draw'))
parts.append(function(driver, 'vulkan_xr_pick_format'))
parts.append(function(driver, 'vulkan_views_translucent'))
parts.append(function(driver, 'vulkan_views_has_stack'))
parts.append(function(driver, 'vulkan_window_retire'))
parts.append(function(driver, 'vulkan_window_attach'))
parts.append(function(driver, 'vulkan_window_request'))
parts.append(function(driver, 'vulkan_window_make'))
parts.append(function(driver, 'vulkan_window_sdr'))
parts.append(function(driver, 'vulkan_window_stock_sdr'))
parts.append(function(driver, 'vulkan_window_stock_encodes'))
parts.append(function(driver, 'vulkan_window_chains_direct'))
parts.append(function(driver, 'vulkan_window_shown'))
parts.append(function(driver, 'vulkan_window_asked'))
parts.append(function(driver, 'vulkan_window_wanted'))
parts.append(function(driver, 'vulkan_windows_hdr_seen'))
parts.append(function(driver, 'vulkan_window_repeat'))
parts.append(function(driver, 'vulkan_windows_drop_view'))
parts.append(function(driver, 'vulkan_windows_view_peak'))
parts.append(function(driver, 'vulkan_views_stock'))
parts.append(function(driver, 'vulkan_views_direct_ok'))
parts.append(function(driver, 'vulkan_views_hdr_drawable'))
parts.append(function(driver, 'vulkan_views_whole'))
parts.append(function(shared, 'VV_FN(pick_chains)'))
parts.append(function(driver, 'vulkan_views_own_drawable'))
parts.append(function(driver, 'vulkan_views_prepare'))
parts.append(function(shared, 'VV_FN(imaged)'))
parts.append(function(shared, 'VV_FN(windows_images_wanted)'))
parts.append('#define HAVE_VIDEO_WINDOWS\n'
             + function(driver, 'vulkan_views_windows_images_wanted')
             + '\n#undef HAVE_VIDEO_WINDOWS')
parts.append(function(driver, 'vulkan_window_imaged'))
parts.append(function(driver, 'vulkan_window_fp16_ensure'))
parts.append(function(driver, 'vulkan_windows_prepare'))
parts.append(function(driver, 'vulkan_views_own_retire'))
for name in ('own_of', 'own_built', 'image_own_of', 'image_built',
             'own_pending_find', 'own_retire', 'image_retire', 'own_adopt',
             'image_adopt', 'own_take', 'own_want', 'own_hold',
             'xr_own_ready', 'xr_image_ready', 'xr_chained', 'xr_own_take',
             'xr_own_settle'):
    parts.append(function(shared, 'VV_FN(' + name + ')'))
for name in ('vulkan_views_own_writes_hdr',
             'vulkan_views_own_fail', 'vulkan_views_warm_compose',
             'vulkan_views_own_retarget', 'vulkan_xr_retarget',
             'vulkan_xr_own_take', 'vulkan_xr_own_settle'):
    parts.append(function(driver, name))
# The test supplies a stand-in for the shared file-scope shader.
if driver.count('#include "vulkan_shaders/stock_rect_hdr.frag.inc"') != 1:
    raise RuntimeError('expected one copy of stock_rect_hdr.frag')
Path(sys.argv[1]).write_text('\n\n'.join(parts) + '\n')
