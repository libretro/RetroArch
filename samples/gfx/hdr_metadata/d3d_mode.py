#!/usr/bin/env python3
"""Verify D3D11 and D3D12 HDR content-encoding selection across every path.

Extracts the shipping HDR UBO mode selection, back-buffer format, and views
content classification from gfx/drivers/d3d11.c and gfx/drivers/d3d12.c and
runs them against d3d_mode_test.c across SDR, HDR10 PQ, and FP16 scRGB cores,
with no preset, disabled preset, pass-through preset, explicit format/hdr_mode
presets, movie playback, HDR10 and scRGB output, and UI compositing.

CFLAGS adds compiler flags; CC=x86_64-w64-mingw32-gcc with RUNNER=wine runs
the compiled test as a Windows executable.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
d3d11 = (root / "gfx/drivers/d3d11.c").read_text(encoding="utf-8")
d3d12 = (root / "gfx/drivers/d3d12.c").read_text(encoding="utf-8")


def source_block(source, marker, required=True):
    pos = source.find(marker)
    if pos < 0:
        if required:
            raise KeyError(marker)
        return ""
    while source.index(";", pos) < source.index("{", pos):
        pos = source.index(marker, pos + 1)
    brace = source.index("{", pos)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[pos:end] + "\n"


def between_in_fn(source, fn_marker, start_marker, end_marker, occurrence=1):
    fn_text = source_block(source, fn_marker)
    pos = 0
    for _ in range(occurrence):
        pos = fn_text.index(start_marker, pos) + len(start_marker)
    end = fn_text.index(end_marker, pos)
    return fn_text[pos:end]


def if_block_in_fn(source, fn_marker, if_marker, occurrence=1):
    fn_text = source_block(source, fn_marker)
    if occurrence < 0:
        matches = []
        pos = 0
        while True:
            idx = fn_text.find(if_marker, pos)
            if idx < 0:
                break
            matches.append(idx)
            pos = idx + len(if_marker)
        idx = matches[occurrence]
    else:
        pos = 0
        for _ in range(occurrence):
            idx = fn_text.index(if_marker, pos)
            pos = idx + len(if_marker)
    after = idx + len(if_marker)
    while after < len(fn_text) and fn_text[after] in " \t\r\n":
        after += 1
    if fn_text[after] == "{":
        depth = 1
        end = after + 1
        while depth:
            depth += (fn_text[end] == "{") - (fn_text[end] == "}")
            end += 1
    else:
        end = fn_text.index(";", after) + 1
    return fn_text[idx:end] + "\n"


def check_init_order(source, fn_marker, flag_name, before_marker):
    fn_text = source_block(source, fn_marker)
    flag_pos = fn_text.index(flag_name)
    before_pos = fn_text.index(before_marker)
    return 1 if flag_pos < before_pos else 0


d11_views_fn = source_block(d3d11, "static unsigned d3d11_views_content(")
d12_views_fn = source_block(d3d12, "static unsigned d3d12_views_content(")

d11_views_uses_active = "bool shader_active" in d11_views_fn[:d11_views_fn.index("{")]
d12_views_uses_active = "bool shader_active" in d12_views_fn[:d12_views_fn.index("{")]

def borrow_route(source, driver):
    marker = "static bool " + driver + "_hdr_borrow_final("
    helper = source_block(source, marker, required=False)
    body = if_block_in_fn(
        source, "static bool " + driver + "_gfx_frame_body(",
        "if (use_back_buffer && " + driver + "_hdr_borrow_final("
        + driver + ", texture, video_info))") if helper else ""
    return (helper + "static bool run_" + driver + "_borrow("
            + driver + "_video_t *" + driver + ", " + driver
            + "_texture_t *texture, const video_frame_info_t *video_info,"
            " bool use_back_buffer)\n{\n   bool hdr_borrowed = false;\n"
            "   (void)" + driver + "; (void)texture; (void)video_info;\n"
            + body + "\n   return hdr_borrowed && !use_back_buffer;\n}\n")


d11_inc = "\n".join([
    borrow_route(d3d11, "d3d11"),
    "#define D3D11_INIT_HDR10_BEFORE_SWAPCHAIN %d" % check_init_order(
        d3d11, "static void *d3d11_gfx_init(",
        "D3D11_ST_FLAG_SOURCE_HDR10", "d3d11_init_swapchain("),
    "#define D3D11_INIT_FP16_BEFORE_SWAPCHAIN %d" % check_init_order(
        d3d11, "static void *d3d11_gfx_init(",
        "D3D11_ST_FLAG_SOURCE_FP16", "d3d11_init_swapchain("),
    "#define D3D11_VIEWS_CONTENT_USES_ACTIVE %d" % (1 if d11_views_uses_active else 0),
    source_block(d3d11, "static DXGI_FORMAT d3d11_back_buffer_format("),
    source_block(d3d11, "static unsigned d3d11_hdr_output_mode("),
    source_block(d3d11, "static enum glslang_format d3d11_hdr_content_format(", required=False),
    source_block(d3d11, "static void d3d11_hdr_content_ubo(", required=False),
    source_block(d3d11, "static void d3d11_hdr_apply_preset(", required=False),
    d11_views_fn,
    "static void run_d3d11_init_ubo(d3d11_video_t *d3d11)\n{\n"
    + between_in_fn(
        d3d11, "static void *d3d11_gfx_init(",
        "settings->uints.video_hdr_expand_gamut;",
        "desc.ByteWidth")
    + "\n}\n",
    "static void run_d3d11_clear_shader(d3d11_video_t *d3d11)\n{\n"
    + if_block_in_fn(
        d3d11, "static bool d3d11_gfx_set_shader(",
        "if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)", occurrence=1)
    + "\n}\n",
    "static void run_d3d11_sync_shader(d3d11_video_t *d3d11)\n{\n"
    + if_block_in_fn(
        d3d11, "static bool d3d11_gfx_set_shader(",
        "if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)", occurrence=-1)
    + "\n}\n",
    "static void run_d3d11_deferred_shader(d3d11_video_t *d3d11)\n{\n"
    + if_block_in_fn(
        d3d11, "static bool d3d11_shader_load_step(",
        "if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)", occurrence=-1)
    + "\n}\n",
    "static void run_d3d11_frame_direct(d3d11_video_t *d3d11,"
    " const video_frame_info_t *video_info, int shader_hdr_mode,"
    " DXGI_FORMAT back_buffer_format)\n{\n"
    "   (void)video_info; (void)shader_hdr_mode; (void)back_buffer_format;\n"
    + between_in_fn(
        d3d11, "static bool d3d11_gfx_frame_body(",
        "d3d11->hdr.ubo_values.output_size.height  = d3d11->chain.output_size.y;",
        "D3D11_MAPPED_SUBRESOURCE mapped_ubo;", occurrence=1).rstrip("{\t \r\n")
    + "\n}\n",
    "static void run_d3d11_frame_bb(d3d11_video_t *d3d11,"
    " const video_frame_info_t *video_info, int shader_hdr_mode,"
    " DXGI_FORMAT back_buffer_format)\n{\n"
    "   (void)video_info; (void)shader_hdr_mode; (void)back_buffer_format;\n"
    + between_in_fn(
        d3d11, "static bool d3d11_gfx_frame_body(",
        "d3d11->hdr.ubo_values.scanlines           = 0.0f;",
        "D3D11_MAPPED_SUBRESOURCE mapped_ubo;", occurrence=1).rstrip("{\t \r\n")
    + "\n}\n",
    "static void run_d3d11_frame_ui(d3d11_video_t *d3d11,"
    " const video_frame_info_t *video_info)\n{\n"
    "   (void)video_info;\n"
    + between_in_fn(
        d3d11, "static bool d3d11_gfx_frame_body(",
        "d3d11->hdr.ubo_values.paper_white_nits    = d3d11->hdr.menu_nits;",
        "D3D11_MAPPED_SUBRESOURCE mapped_ubo;", occurrence=1).rstrip("{\t \r\n")
    + "\n}\n",
])

target_helper = source_block(d3d12, "static void d3d12_hdr_content_target(", required=False)
frame_body = source_block(d3d12, "static bool d3d12_gfx_frame_body(")
if target_helper:
    target_body = if_block_in_fn(d3d12, "static bool d3d12_gfx_frame_body(",
        "if ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) && use_back_buffer)")
    target_after_borrow = (frame_body.index("d3d12_hdr_content_target(d3d12, video_width")
        > frame_body.index("d3d12_hdr_borrow_final(d3d12, texture, video_info)"))
    target_before_draw = (frame_body.index("d3d12_hdr_content_target(d3d12, video_width")
        < frame_body.index("if (texture && !views)"))
else:
    target_body = between_in_fn(d3d12, "static bool d3d12_gfx_frame_body(",
        "recording_resize_deferred:;\n#ifdef HAVE_DXGI_HDR",
        "   if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)\n"
        "         && (   !d3d12->chain.ui_buffer.handle")
    target_after_borrow = False
    target_before_draw = False
swapchain_init = source_block(d3d12, "static bool d3d12_init_swapchain(")

d12_inc = "\n".join([
    "#define D3D12_CONTENT_TARGET_INIT_EAGER %d" % (
        "d3d12_init_texture(d3d12->device, &d3d12->chain.back_buffer)" in swapchain_init),
    "#define D3D12_CONTENT_TARGET_AFTER_BORROW %d" % target_after_borrow,
    "#define D3D12_CONTENT_TARGET_BEFORE_DRAW %d" % target_before_draw,
    target_helper,
    "static void run_d3d12_target(d3d12_video_t *d3d12, bool use_back_buffer,"
    " unsigned video_width, unsigned video_height, DXGI_FORMAT back_buffer_format)\n{\n"
    + target_body + "\n}\n",
    borrow_route(d3d12, "d3d12"),
    "#define D3D12_INIT_HDR10_BEFORE_UBO %d" % check_init_order(
        d3d12, "static void *d3d12_gfx_init(",
        "D3D12_ST_FLAG_SOURCE_HDR10", "d3d12_cb_write_all(d3d12->hdr.ubo,"),
    "#define D3D12_INIT_FP16_BEFORE_UBO %d" % check_init_order(
        d3d12, "static void *d3d12_gfx_init(",
        "D3D12_ST_FLAG_SOURCE_FP16", "d3d12_cb_write_all(d3d12->hdr.ubo,"),
    "#define D3D12_VIEWS_CONTENT_USES_ACTIVE %d" % (1 if d12_views_uses_active else 0),
    source_block(d3d12, "static DXGI_FORMAT d3d12_back_buffer_format(", required=False),
    source_block(d3d12, "static unsigned d3d12_hdr_output_mode("),
    source_block(d3d12, "static enum glslang_format d3d12_hdr_content_format(", required=False),
    source_block(d3d12, "static void d3d12_hdr_content_ubo(", required=False),
    source_block(d3d12, "static void d3d12_hdr_apply_preset(", required=False),
    d12_views_fn,
    "static bool run_d3d12_back_buffer(d3d12_video_t *d3d12,"
    " const video_frame_info_t *video_info)\n{\n"
    + between_in_fn(
        d3d12, "static bool d3d12_gfx_frame_body(",
        "#ifdef HAVE_DXGI_HDR", "d3d12->views.hdr_target_format = back_buffer_format;")
    + "\n   (void)video_hdr_enable;\n"
    + ("   (void)hdr_borrowed;\n" if "bool hdr_borrowed" in d3d12 else "")
    + "   return use_back_buffer;\n}\n",
    "static void run_d3d12_init_ubo(d3d12_video_t *d3d12)\n{\n"
    + between_in_fn(
        d3d12, "static void *d3d12_gfx_init(",
        "settings->uints.video_hdr_expand_gamut;",
        "d3d12_cb_write_all(d3d12->hdr.ubo,")
    + "\n}\n",
    "static void run_d3d12_clear_shader(d3d12_video_t *d3d12)\n{\n"
    + if_block_in_fn(
        d3d12, "static bool d3d12_gfx_set_shader(",
        "if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)", occurrence=1)
    + "\n}\n",
    "static void run_d3d12_sync_shader(d3d12_video_t *d3d12)\n{\n"
    + if_block_in_fn(
        d3d12, "static bool d3d12_gfx_set_shader(",
        "if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)", occurrence=-1)
    + "\n}\n",
    "static void run_d3d12_deferred_shader(d3d12_video_t *d3d12)\n{\n"
    + if_block_in_fn(
        d3d12, "static bool d3d12_shader_load_step(",
        "if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)", occurrence=-1)
    + "\n}\n",
    "static void run_d3d12_frame_direct(d3d12_video_t *d3d12,"
    " const video_frame_info_t *video_info, int shader_hdr_mode,"
    " DXGI_FORMAT back_buffer_format)\n{\n"
    "   (void)video_info; (void)shader_hdr_mode; (void)back_buffer_format;\n"
    + between_in_fn(
        d3d12, "static bool d3d12_gfx_frame_body(",
        "d3d12->hdr.ubo_values.output_size.height  = d3d12->filter.output_size.y;",
        "d3d12_cb_write_slot(d3d12->hdr.ubo,", occurrence=1)
    + "\n}\n",
    "static void run_d3d12_frame_bb(d3d12_video_t *d3d12,"
    " const video_frame_info_t *video_info, int shader_hdr_mode,"
    " DXGI_FORMAT back_buffer_format)\n{\n"
    "   (void)video_info; (void)shader_hdr_mode; (void)back_buffer_format;\n"
    + between_in_fn(
        d3d12, "static bool d3d12_gfx_frame_body(",
        "d3d12->hdr.ubo_values.scanlines           = 0.0f;",
        "d3d12_cb_write_slot(d3d12->hdr.ubo,", occurrence=1)
    + "\n}\n",
    "static void run_d3d12_frame_ui(d3d12_video_t *d3d12,"
    " const video_frame_info_t *video_info)\n{\n"
    "   (void)video_info;\n"
    + between_in_fn(
        d3d12, "static bool d3d12_gfx_frame_body(",
        "d3d12->hdr.ubo_values.paper_white_nits    = d3d12->hdr.menu_nits;",
        "d3d12_cb_write_slot(d3d12->hdr.ubo_post,", occurrence=1)
    + "\n}\n",
])

with tempfile.TemporaryDirectory(prefix="retroarch-d3d-hdr-mode-") as directory:
    directory = Path(directory)
    (directory / "d3d11_mode.inc").write_text(d11_inc, encoding="utf-8")
    (directory / "d3d12_mode.inc").write_text(d12_inc, encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = directory / (
        "d3d_mode.exe"
        if os.name == "nt" or "mingw" in os.environ.get("CC", "")
        else "d3d_mode"
    )
    subprocess.run(
        cc
        + [
            "-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Werror",
            "-Werror=declaration-after-statement",
            "-Werror=implicit-function-declaration",
            "-DHAVE_DXGI_HDR",
            "-DD3D11_FRAME_IMPORT",
            "-DD3D12_FRAME_IMPORT",
            "-I" + str(root),
            "-I" + str(root / "libretro-common/include"),
            "-I" + str(directory),
        ]
        + shlex.split(os.environ.get("CFLAGS", ""))
        + [str(Path(__file__).with_name("d3d_mode_test.c")), "-o", str(exe)],
        check=True,
    )
    sys.exit(
        subprocess.run(
            shlex.split(os.environ.get("RUNNER", "")) + [str(exe)]
        ).returncode
    )
