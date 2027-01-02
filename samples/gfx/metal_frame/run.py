#!/usr/bin/env python3
"""Exercise geometry and the shipping Metal lease with mock or Apple objects."""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

from shader_source import movie_pipeline

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(args):
    print("+", shlex.join(map(str, args)), flush=True)
    subprocess.run(list(map(str, args)), check=True)


def inline_includes(path):
    """The source with its quoted includes in place, as the Metal library
    is built from a copy that is not next to the headers it names."""
    out = []
    for line in path.read_text(encoding="utf-8").splitlines(keepends=True):
        name = line.strip()
        if name.startswith('#include "') and name.endswith('"'):
            target = (path.parent / name[len('#include "'):-1]).resolve()
            if target.is_file():
                out.append(inline_includes(target))
                continue
        out.append(line)
    return "".join(out)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mock", action="store_true")
    parser.add_argument("--native", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="metal-frame-") as name:
        tmp = Path(name)
        binary = tmp / ("geometry.exe" if os.name == "nt" else "geometry")
        run(shlex.split(os.environ.get("CC", "cc")) + ["-std=c89", "-pedantic", "-Wall", "-Wextra", "-Werror", "-Wframe-larger-than=4096", "-I" + str(ROOT / "libretro-common/include"), str(HERE / "geometry_test.c"), "-o", str(binary)])
        run(shlex.split(os.environ.get("RUNNER", "")) + [str(binary)])
        if not args.mock and not args.native:
            return
        source = (ROOT / "gfx/drivers/metal.m").read_text(encoding="utf-8")
        frame_methods = ""
        for part in ("HISTORY", "FRONT", "CORE", "TEXTURE"):
            frame_methods += source.split("/* METAL_FRAME_" + part + "_BEGIN */", 1)[1].split("/* METAL_FRAME_" + part + "_END */", 1)[0]
        frame_methods = frame_methods.replace('update_history(metal_main_view_t *view)\n{', 'update_history(metal_main_view_t *view)\n{\n   view->history_updates++;')
        frame_methods += source.split("/* METAL_MOVIE_CLEAR_BEGIN */", 1)[1].split("/* METAL_MOVIE_CLEAR_END */", 1)[0]
        frame_methods += source.split("/* METAL_MOVIE_FRAME_BEGIN */", 1)[1].split("/* METAL_MOVIE_FRAME_END */", 1)[0]
        frame_view = (HERE / "frame_view_fixture.m").read_text(encoding="utf-8").replace("/* SHIPPING_FRAME_METHODS */", frame_methods)
        section = source.split("/* METAL_FRAME_LEASE_BEGIN */", 1)[1].split("/* METAL_FRAME_LEASE_END */", 1)[0]
        section = section.replace('#include "../common/metal_frame.h"', '#include "' + (ROOT / "gfx/common/metal_frame.h").as_posix() + '"')
        driver_header = (ROOT / "gfx/video_driver.h").read_text(encoding="utf-8")
        carrier = driver_header.split("typedef struct video_frame_import\n", 1)[1].split("} video_frame_import_t;", 1)[0]
        preamble = '#include <formats/image.h>\n#include <formats/video_hw_frame.h>\n#include <formats/image_yuv_blit.h>\n#include <defines/cocoa_defines.h>\n#include <string.h>\n#include <assert.h>\n'
        preamble += 'enum video_texture_update' + driver_header.split('enum video_texture_update', 1)[1].split('};', 1)[0] + '};\n'
        preamble += 'typedef struct video_frame_import\n' + carrier + '} video_frame_import_t;\n'
        preamble += '#define VIDEO_FRAME_IMPORT_IS_CPU' + driver_header.split('#define VIDEO_FRAME_IMPORT_IS_CPU', 1)[1].split('\n', 1)[0] + '\n'
        fixture = HERE / ("mock.m" if args.mock else "native.m")
        text = fixture.read_text(encoding="utf-8").replace("/* SHIPPING_LEASE */", preamble + section)
        if args.native:
            native_import = (HERE / "native_import.m").read_text(encoding="utf-8")
            allocation = "static Texture *metal_context_new_imported_texture(" + source.rsplit("static Texture *metal_context_new_imported_texture(", 1)[1].split("\n}", 1)[0] + "\n}"
            native_import = native_import.replace("/* SHIPPING_IMPORT_ALLOCATION */", allocation)
        cv = source.split("/* METAL_FRAME_CV_BEGIN */", 1)[1].split("/* METAL_FRAME_CV_END */", 1)[0]
        cv += source.split("/* METAL_FRAME_CV_POOL_BEGIN */", 1)[1].split("/* METAL_FRAME_CV_POOL_END */", 1)[0]
        setup = source.split("/* METAL_FRAME_CV_POOL_SETUP_BEGIN */", 1)[1].split("/* METAL_FRAME_CV_POOL_SETUP_END */", 1)[0]
        if args.mock:
            cv += (HERE / "pool_setup_mock.m").read_text(encoding="utf-8")
            setup = setup.replace('#include <dispatch/dispatch.h>', '')
        cv += setup
        cv += (HERE / "pool_test.m").read_text(encoding="utf-8")
        cv_fixture = (HERE / ("cv_mock.m" if args.mock else "cv_native.m")).read_text(encoding="utf-8")
        text = text.replace("/* COREVIDEO */", cv_fixture.replace("/* SHIPPING_CV */", cv))
        convert = source.split("/* METAL_FRAME_SDR_CONVERT_BEGIN */", 1)[1].split("/* METAL_FRAME_SDR_CONVERT_END */", 1)[0]
        convert = convert.replace('#include "../common/metal_frame_convert.h"', '#include "' + (ROOT / "gfx/common/metal_frame_convert.h").as_posix() + '"')
        pipeline = source.split("/* METAL_FRAME_SDR_PIPELINE_BEGIN */", 1)[1].split("/* METAL_FRAME_SDR_PIPELINE_END */", 1)[0] + movie_pipeline(ROOT) if args.native else ""
        sdr_fixture = (HERE / ("sdr_mock.m" if args.mock else "sdr_native.m")).read_text(encoding="utf-8")
        if args.native:
            run([sys.executable, str(HERE / "hdr_pixels.py"), "--verify"])
            hdr_fixture = (HERE / "hdr_native.m").read_text(encoding="utf-8")
            hdr_fixture = hdr_fixture.replace('#include "hdr_pixels.h"', '#include "' + (HERE / "hdr_pixels.h").as_posix() + '"')
            sdr_fixture = sdr_fixture.replace("/* HDR_NATIVE */", hdr_fixture)
        sdr_fixture = sdr_fixture.replace("/* NATIVE_FRAME_VIEW */", frame_view)
        text = text.replace("/* SDR_CONVERT */", sdr_fixture.replace("/* SHIPPING_SDR */", pipeline + convert))
        if args.native:
            text = text.replace("/* NATIVE_IMPORT */", native_import)
        importer = source.split("/* METAL_FRAME_IMPORT_BEGIN */", 1)[1].split("/* METAL_FRAME_IMPORT_END */", 1)[0]
        text = text.replace("/* SHIPPING_IMPORT */", importer)
        if args.mock:
            text = text.replace("/* SDR_IMPORT_TEST */", (HERE / "sdr_import_mock.m").read_text(encoding="utf-8"))
            text = text.replace("/* MOVIE_IMPORT_TEST */", (HERE / "movie_mock.m").read_text(encoding="utf-8").replace("/* SHIPPING_FRAME_VIEW */", frame_view))
        text = text.replace('#include "sdr_pixels.h"', '#include "' + (HERE / "sdr_pixels.h").as_posix() + '"')
        unit = tmp / "lease.m"
        unit.write_text(text, encoding="utf-8")
        flags = shlex.split(os.environ.get("OBJCFLAGS", "")) + ["-fblocks", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I" + str(ROOT / "libretro-common/include")]
        if args.mock:
            blocks = tmp / "objc"
            blocks.mkdir()
            (tmp / "AvailabilityMacros.h").write_text("/* Supplied by GNUstep Foundation. */\n", encoding="utf-8")
            (blocks / "blocks_runtime.h").write_text("#include <Block.h>\n", encoding="utf-8")
            flags += shlex.split(subprocess.check_output(["gnustep-config", "--objc-flags"], text=True))
            flags += ["-I" + str(tmp), "-I" + subprocess.check_output(["gcc", "-print-file-name=include"], text=True).strip()]
            libs = shlex.split(subprocess.check_output(["gnustep-config", "--base-libs"], text=True))
            objc_library = Path(subprocess.check_output(["gcc", "-print-file-name=libobjc.so"], text=True).strip())
            if not objc_library.is_file():
                raise RuntimeError("GCC Objective-C runtime library is unavailable: " + str(objc_library))
            # Link BlocksRuntime first: GNUstep also exports older block helpers.
            libs = ["-lBlocksRuntime", "-L" + str(objc_library.parent)] + libs
        else:
            flags += ["-fobjc-arc", "-mmacosx-version-min=10.14"]
            libs = ["-framework", "Foundation", "-framework", "Metal", "-framework", "CoreFoundation", "-framework", "CoreVideo"]
        if args.mock:
            sampler = (HERE / "sampler_mock.m").read_text(encoding="utf-8")
            start = source.index("static id<MTLSamplerState> metal_main_view_sampler(")
            end = source.index("static void metal_main_view_set_size(", start)
            shared = source.index("static id<MTLSamplerState> metal_context_sampler(")
            sampler = sampler.replace("/* SAMPLERS */", source[shared:source.index("\n}", shared) + 2] + "\n" + source[start:end])
            sampler_unit, sampler_exe = tmp / "sampler.m", tmp / "sampler"
            sampler_unit.write_text(sampler, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", str(sampler_unit), "-o", str(sampler_exe)] + libs)
            run([str(sampler_exe)])

            chain = (HERE / "chain_mock.m").read_text(encoding="utf-8")
            start = source.index("typedef struct buffer_node")
            chain = chain.replace("/* TYPES */", source[start:source.index("/* Staging slots", start)])
            start = source.rindex("static void buffer_chain_init(")
            chain = chain.replace("/* CHAIN */", source[start:source.index("/*", source.index("return buffer_chain_sub_alloc(", start))])
            for marker, start in (("NEXT", "static void metal_context_next_chain("),
                                  ("DRAWABLE", "static id<CAMetalDrawable> metal_context_next_drawable("),
                                  ("SWAP", "static void metal_context_swap_buffers("),
                                  ("ALLOC", "static bool metal_context_alloc_range(")):
                pos = source.rindex(start)
                chain = chain.replace("/* " + marker + " */", source[pos:source.index("\n}", pos) + 2])
            chain_unit, chain_exe = tmp / "chain.m", tmp / "chain"
            chain_unit.write_text(chain, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", str(chain_unit), "-o", str(chain_exe)] + libs)
            run([str(chain_exe)])

            font = (HERE / "font_mock.m").read_text(encoding="utf-8")
            for marker, start, end in (
                ("BLOOM_TYPE", "enum metal_bloom_shader\n{", "};"),
                ("BLOOM_PREPARE", "static bool metal_bloom_prepare(", "\n}"),
                ("BLOOM_ADD", "static bool metal_context_bloom_add_state(", "\n}"),
                ("SHADERS", "enum metal_font_shader\n{", "};"),
                ("RESULT", "@interface RArchMetalRenderPipeline", "#endif\n@end"),
                ("DESCRIPTOR", "static MTLRenderPipelineDescriptor *metal_sprite_descriptor(", "\n}"),
                ("LAYER", "static bool metal_apply_hdr_layer_config(", "\n}"),
                ("HDR", "static bool metal_context_init_hdr_pipelines(", "\n}"),
                ("EFFECT_TYPE", "typedef struct metal_effect\n{", "free(fx);\n}"),
                ("EFFECT_INSTALL", "static void *metal_context_install_effect(", "\n}"),
                ("EFFECT_STATE", "static id<MTLRenderPipelineState> metal_context_effect_state(", "\n}"),
                ("MENU", "static bool metal_context_init_menu_states(metal_context_t *context)\n{", "\n}"),
                ("COMPILE", "static void metal_compile_render_pipeline(", "\n}"),
                ("VIEW_DESC", "static MTLRenderPipelineDescriptor *metal_views_descriptor(", "\n}"),
                ("MEDIA_PIPE", "static id<MTLRenderPipelineState> metal_media_pipeline(", "\n}"),
                ("PLASTIC", "static id<MTLRenderPipelineState> metal_plastic_pipeline(", "\n}"),
                ("STOCK", "static id<MTLRenderPipelineState> metal_context_stock_shader(", "\n}"),
                ("PIPELINE", "static id<MTLRenderPipelineState> metal_font_pipeline(", "\n}"),
                ("VIEW", "static id<MTLTexture> metal_font_coverage_view(", "\n}"),
                ("FLUSH", "static void metal_font_flush(", "\n}"),
            ):
                pos = source.index(start)
                font = font.replace("/* " + marker + " */",
                                    source[pos:source.index(end, pos) + len(end)])
            font_unit, font_exe = tmp / "font.m", tmp / "font"
            font_unit.write_text(font, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", str(font_unit), "-o", str(font_exe)] + libs)
            run([str(font_exe)])

            capture = (HERE / "readback_mock.m").read_text(encoding="utf-8")
            capture = capture.replace("/* SHIPPING_READBACK */", source.split("/* METAL_READBACK_BEGIN */", 1)[1].split("/* METAL_READBACK_END */", 1)[0])
            capture = capture.replace('/* DISPLAY_HEADER */', '#include "' + (ROOT / "gfx/gfx_display.h").as_posix() + '"')
            unit_capture, exe_capture = tmp / "readback.m", tmp / "readback"
            unit_capture.write_text(capture, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", "-I" + str(ROOT), "-I" + str(ROOT / "gfx/common"), str(unit_capture), str(ROOT / "gfx/common/hdr_readback.c"), "-o", str(exe_capture)] + libs)
            run([str(exe_capture)])

            mesh = (HERE / "mesh_stream_mock.m").read_text(encoding="utf-8")
            for marker, start, end in (
                ("PIPELINE_RESULT", "@interface RArchMetalRenderPipeline", "#endif\n@end"),
                ("MESH_PREPARE", "static enum video_texture_update metal_mesh_prepare(", "\n}"),
            ):
                pos = source.index(start)
                mesh = mesh.replace("/* " + marker + " */",
                                    source[pos:source.index(end, pos) + len(end)])
            start = source.index('static bool metal_display_draw_mesh(')
            method = source[start:source.index('static void metal_display_draw(', start)]
            mesh = mesh.replace('/* SHIPPING_MESH_DRAW */', method)
            upload_start = source.index('static enum video_texture_update metal_display_update_music(')
            upload_method = source[upload_start:source.index('static int metal_display_mesh_slot(', upload_start)]
            mesh = mesh.replace('/* SHIPPING_MUSIC_UPLOAD */', upload_method)
            mesh = mesh.replace('/* DISPLAY_HEADER */', '#include "' + (ROOT / 'gfx/gfx_display.h').as_posix() + '"')
            mesh_unit, mesh_exe = tmp / 'mesh.m', tmp / 'mesh'
            mesh_unit.write_text(mesh, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", str(mesh_unit), "-o", str(mesh_exe)] + libs)
            run([str(mesh_exe)])
        hw_core = (HERE / "hw_core_mock.m").read_text(encoding="utf-8")
        hw_core = hw_core.replace("/* SHIPPING_HW_CORE */", source.split("/* METAL_HW_CORE_BEGIN */", 1)[1].split("/* METAL_HW_CORE_END */", 1)[0])
        hw_core_unit, hw_core_exe = tmp / "hw_core.m", tmp / "hw_core"
        hw_core_unit.write_text(hw_core, encoding="utf-8")
        run([os.environ.get("OBJC", "clang")] + flags + [str(hw_core_unit), "-o", str(hw_core_exe)] + libs)
        run([str(hw_core_exe)])
        if args.mock:
            fx = (HERE / "upscaler_mock.m").read_text(encoding="utf-8")
            fx = fx.replace("/* SHIPPING_FX */", source.split("/* METAL_FX_BEGIN */", 1)[1].split("/* METAL_FX_END */", 1)[0])
            fx_unit, fx_exe = tmp / "upscaler.m", tmp / "upscaler"
            fx_unit.write_text(fx, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", "-DHAVE_TEMPORAL_UPSCALER", "-Wno-unused-parameter", "-I" + str(ROOT), str(fx_unit), "-o", str(fx_exe)] + libs + ["-lm", "-ldl"])
            run([str(fx_exe)])
        if args.mock:
            write = (HERE / "frame_write_mock.m").read_text(encoding="utf-8")
            write = write.replace("/* DISPLAY_HEADER */", '#include "' + (ROOT / "gfx/gfx_display.h").as_posix() + '"')
            write = write.replace("/* CONVERSION_RESULT */", source.split("/* METAL_CONVERSION_RESULT_BEGIN */", 1)[1].split("/* METAL_CONVERSION_RESULT_END */", 1)[0])
            write = write.replace("/* SHIPPING_WRITE */", source.split("/* METAL_FRAME_WRITE_BEGIN */", 1)[1].split("/* METAL_FRAME_WRITE_END */", 1)[0])
            write_unit, write_exe = tmp / "frame_write.m", tmp / "frame_write"
            write_unit.write_text(write, encoding="utf-8")
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", str(write_unit), "-o", str(write_exe)] + libs)
            run([str(write_exe)])
        if args.mock:
            (tmp / "Metal").mkdir()
            (tmp / "Metal/Metal.h").write_text('#include "' + (HERE / "session_metal_stub.h").as_posix() + '"\n', encoding="utf-8")
            session_exe = tmp / "session"
            run([os.environ.get("OBJC", "clang")] + flags + ["-std=gnu99", "-Wno-unused-parameter", "-Wno-sign-compare",
                 "-I" + str(ROOT), "-I" + str(ROOT / "deps"), str(HERE / "session_mock.m"), "-o", str(session_exe)] + libs)
            run([str(session_exe)])
        # Compile the shipping selector and Texture teardown as Objective-C,
        # checking actual retained references in MRC (--mock) and ARC (--native).
        pool = (HERE / "history_pool.m").read_text(encoding="utf-8")
        fields = source.split("   __unsafe_unretained id<MTLTexture> *_mediaTextures;", 1)[1]
        fields = "   __unsafe_unretained id<MTLTexture> *_mediaTextures;" + fields.split("   unsigned _stagingNext;", 1)[0]
        dealloc = source.split("@implementation Texture\n", 1)[1].split("\n@end", 1)[0]
        selector = source.split("static id<MTLTexture> metal_media_writable(", 1)[1].split("\n}\n", 1)[0]
        pool = pool.replace("/* POOL_FIELDS */", fields).replace("/* POOL_DEALLOC */", dealloc)
        pool = pool.replace("/* POOL_SELECTOR */", "static id<MTLTexture> metal_media_writable(" + selector + "\n}\n")
        pool_unit = tmp / "history_pool.m"
        pool_unit.write_text(pool, encoding="utf-8")
        pool_exe = tmp / "history_pool"
        run([os.environ.get("OBJC", "clang")] + flags + [str(pool_unit), "-o", str(pool_exe)] + libs)
        run([str(pool_exe)])
        exe = tmp / "lease"
        run([os.environ.get("OBJC", "clang")] + flags + [str(unit), "-o", str(exe)] + libs)
        result = subprocess.run([str(exe)], check=False)
        if args.native and result.returncode == 77:
            sys.exit(77)
        result.check_returncode()
        if args.native:
            # Compile the actual stock MSL and render through its movie entry.
            header = (ROOT / "gfx/drivers/metal.h").read_text(encoding="utf-8")
            stock = inline_includes(ROOT / "gfx/drivers/metal_shaders/Shaders.metal")
            stock = stock.replace('#import "../metal.h"', header)
            stock_file = tmp / "stock.metal"
            stock_file.write_text(stock, encoding="utf-8")
            present = (HERE / "hdr_present_native.m").read_text(encoding="utf-8")
            present = present.replace("/* HDR_METAL_HEADER */", '#include "' + (ROOT / "gfx/drivers/metal.h").as_posix() + '"')
            present = present.replace("/* HDR_SOURCE_PATH */", json.dumps(stock_file.as_posix()))
            present_file = tmp / "present.m"
            present_file.write_text(present, encoding="utf-8")
            present_exe = tmp / "present"
            run([os.environ.get("OBJC", "clang")] + flags + [str(present_file), "-o", str(present_exe)]
                + libs + ["-framework", "MetalKit"])
            result = subprocess.run([str(present_exe)], check=False)
            if result.returncode == 77:
                sys.exit(77)
            result.check_returncode()



if __name__ == "__main__":
    main()
