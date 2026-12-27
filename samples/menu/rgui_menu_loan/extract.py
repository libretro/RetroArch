#!/usr/bin/env python3
"""Write the shipping RGUI compose, loan and publish code to one file.

Usage: extract.py <menu/drivers/rgui.c> <types output> <functions output>
"""
import sys

source = open(sys.argv[1], encoding="utf-8").read()


def function(signature):
    """The definition, not a prototype ahead of it"""
    start = source.index(signature)
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]


def span(first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]


def line(prefix):
    start = source.index(prefix)
    return source[start:source.index("\n", start) + 1]


# The render must take the loan ahead of the background, which covers
# every pixel, and publish it at its one exit
render = function("static void rgui_render(void *data, unsigned dims,")
loan = render.index("rgui_frame_loan(rgui,")
background = render.index("rgui_render_background(rgui,")
end = render.index("\nend:\n")
assert loan < background < end, "loan taken after the background"
assert render.count("rgui_frame_loan(rgui,") == 1
assert "rgui_frame_loan_publish(rgui, p_disp, own_frame);" in render[end:]
assert "return;" not in render[background:], "a return skips the publish"

types = [
    line("#define RGUI_MAX_FB_WIDTH"),
    line("#define RGUI_NUM_FONT_GLYPHS_REGULAR"),
    span("typedef struct\n{\n   uint16_t *data;\n   /* The largest", "} frame_buf_t;"),
    span("enum rgui_flags\n{", "};"),
]
functions = [
    span("#if defined(__OPTIMIZE_SIZE__)\n#define RGUI_NOINLINE", "#endif"),
    function("static void rgui_fill_rect("),
    function("static void rgui_color_rect("),
    function("static void rgui_render_border("),
    function("RGUI_NOINLINE static void rgui_render_background("),
    function("RGUI_NOINLINE static void rgui_render_fs_thumbnail("),
    span("static const uint8_t rgui_glyph_run_count[32]", "};"),
    span("static const uint8_t rgui_glyph_run_cols[32][5]", "};"),
    function("static INLINE void rgui_blit_glyph("),
    function("static INLINE void rgui_blit_glyph_shadow("),
    function("static void rgui_blit_line_regular("),
    function("static void rgui_blit_line_regular_shadow("),
    """static void rgui_set_texture_frame(rgui_t *rgui,
      video_driver_state_t *video_st,
      const void *frame, bool rgb32,
      unsigned dims, float alpha);
""",
    function("static bool rgui_frame_loan("),
    function("static void rgui_frame_loan_publish("),
    function("static void rgui_set_texture_frame("),
    function("static void rgui_framebuffer_reset("),
    function("static void rgui_thumbnail_reset("),
    function("static void rgui_buffers_release("),
    function("static void rgui_buffers_replace("),
    function("RGUI_NOINLINE static void rgui_upscale_map("),
    function("static void rgui_set_texture(void *data)"),
]
with open(sys.argv[2], "w", encoding="utf-8") as out:
    out.write("\n".join(types) + "\n")
with open(sys.argv[3], "w", encoding="utf-8") as out:
    out.write("\n".join(functions) + "\n")
