/* RetroArch - A frontend for libretro.
* Copyright (C) 2010-2014 - Hans-Kristian Arntzen
* Copyright (C) 2011-2017 - Daniel De Matteis
* Copyright (C) 2016-2019 - Brad Parker
*
* RetroArch is free software: you can redistribute it and/or modify it under the terms
* of the GNU General Public License as published by the Free Software Found-
* ation, either version 3 of the License, or (at your option) any later version.
*
* RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
* without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
* PURPOSE. See the GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License along with RetroArch.
* If not, see <http://www.gnu.org/licenses/>.
*/

/* Emit DirectX COM GUID storage inline rather than requiring
 * dxguid.lib from the legacy June 2010 DirectX SDK. The Windows 7.x
 * Platform SDK (shipped with MSVC 2010 and earlier) does not ship
 * that library. Including <initguid.h> before any DX header causes
 * DEFINE_GUID() to emit storage rather than extern references.
 *
 * Skipped on UWP/WinRT and Xbox, where dxguid.lib ships with the
 * modern Windows SDK or GUIDs come from a console SDK. */
#if defined(_WIN32) && !defined(_XBOX) \
 && (!defined(WINAPI_FAMILY) || (WINAPI_FAMILY == WINAPI_FAMILY_DESKTOP_APP))
#include <initguid.h>
#endif

#define VFS_FRONTEND
#include <retro_environment.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#define CINTERFACE

/* The ZIP archive backend and the DEFLATE trans_stream backend both fall
 * back to the built-in inflate/deflate codec, so compression support is
 * always available regardless of whether zlib or 7zip is compiled in. */
#define HAVE_COMPRESSION 1

/* The RAR reader has no dependency either, so it is built wherever the
 * archive layer is. */
#ifndef HAVE_RRAR
#define HAVE_RRAR 1
#endif

/* Nor has the bzip2 decoder. */
#ifndef HAVE_RBZIP2
#define HAVE_RBZIP2 1
#endif

#if defined(HAVE_OPENGL) && defined(HAVE_ANGLE)
#ifndef HAVE_OPENGLES
#define HAVE_OPENGLES  1
#endif
#if !defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES2)
#define HAVE_OPENGLES3 1
#endif
#ifndef HAVE_EGL
#define HAVE_EGL       1
#endif
#endif

#ifndef _XBOX
#if defined(_WIN32)
#if defined(_MSC_VER) && _MSC_VER >= 1500

#ifndef HAVE_MMAP_WIN32
#define HAVE_MMAP_WIN32
#endif

#elif !defined(_MSC_VER)

#ifndef HAVE_MMAP_WIN32
#define HAVE_MMAP_WIN32
#endif
#endif

#endif
#endif

#if _MSC_VER && !defined(__WINRT__)
#include "../libretro-common/compat/compat_snprintf.c"
#include "../libretro-common/compat/compat_strtoll.c"
#endif

#include "../verbosity.c"

#if defined(HAVE_LOGGER) && !defined(ANDROID)
#include "../network/net_logger.c"
#endif

/*============================================================
COMPATIBILITY
============================================================ */
#ifndef HAVE_GETOPT_LONG
#include "../compat/compat_getopt.c"
#endif

#include "../compat/compat_strcasestr.c"

#ifndef HAVE_STRL
#include "../compat/compat_strl.c"
#endif

#if defined(_WIN32)
#include "../compat/compat_posix_string.c"
#endif

#if defined(WANT_IFADDRS)
#include "../compat/compat_ifaddrs.c"
#endif

#include "../libretro-common/compat/compat_fnmatch.c"
#include "../libretro-common/compat/compat_strldup.c"
#include "../libretro-common/compat/fopen_utf8.c"
#include "../libretro-common/memmap/memalign.c"
#include "../libretro-common/memmap/memcpy_nt.c"
/* data_transfer's streaming window reserves address space through
 * memreserve()/memcommit(); those live here. */
#include "../libretro-common/memmap/memmap.c"

/*============================================================
ALGORITHMS
============================================================ */

/*============================================================
ARCHIVE FILE
============================================================ */
#include "../libretro-common/file/archive_file.c"

/* Always built: decodes ZIP DEFLATE via zlib when present, else via the
 * built-in inflate. */
#include "../libretro-common/file/archive_file_zlib.c"

#ifdef HAVE_7ZIP
#include "../libretro-common/file/archive_file_7z.c"
#endif

#ifdef HAVE_RZSTD
#include "../libretro-common/file/archive_file_zstd.c"
#endif

#ifdef HAVE_RBZIP2
#include "../libretro-common/file/archive_file_bz2.c"
#include "../libretro-common/encodings/encoding_rbzip2.c"
#endif

#ifdef HAVE_RRAR
#include "../libretro-common/file/archive_file_rar.c"
#include "../libretro-common/formats/rar/rrar_archive.c"
#include "../libretro-common/formats/rar/rrar_ppmd7.c"
#endif

/*============================================================
COMPRESSION
============================================================ */
#include "../libretro-common/streams/stdin_stream.c"
#include "../libretro-common/streams/trans_stream.c"
#include "../libretro-common/streams/trans_stream_pipe.c"
#include "../libretro-common/encodings/encoding_deflate.c"
#ifdef HAVE_RZSTD
#include "../libretro-common/encodings/encoding_rzstd.c"
#include "../libretro-common/streams/trans_stream_rzstd.c"
#endif
#include "../libretro-common/streams/trans_stream_deflate.c"
#include "../libretro-common/streams/rzip_stream.c"

#ifdef HAVE_ZLIB
#include "../libretro-common/streams/trans_stream_zlib.c"
#endif

/*============================================================
ENCODINGS
============================================================ */
#include "../libretro-common/encodings/encoding_utf.c"
#include "../libretro-common/encodings/encoding_crc32.c"
#include "../libretro-common/encodings/encoding_xxh64.c"
#include "../libretro-common/encodings/encoding_base64.c"

/*============================================================
PERFORMANCE
============================================================ */
#include "../libretro-common/features/features_cpu.c"
#include "../libretro-common/memory/mem_stats.c"
#include "../libretro-common/memory/memdesc.c"

/*============================================================
CONFIG FILE
============================================================ */
#if defined(_MSC_VER)
#undef __LIBRETRO_SDK_COMPAT_POSIX_STRING_H
#undef __LIBRETRO_SDK_COMPAT_MSVC_H
#undef strcasecmp
#endif

#ifdef HAVE_CONFIGFILE
#include "../libretro-common/file/config_file.c"
#include "../libretro-common/file/config_file_io.c"
#include "../libretro-common/file/config_file_userdata.c"
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO)
#include "../libretro-common/file/keychain.c"
#endif
#endif

/*============================================================
CONTENT METADATA RECORDS
============================================================ */
#include "../runtime_file.c"
#include "../disk_index_file.c"

/*============================================================
ACHIEVEMENTS
============================================================ */
#if defined(HAVE_CHEEVOS)
#if !defined(HAVE_NETWORKING)
#include "../libretro-common/net/net_http.c"
#endif

/* rcheevos doesn't actually spawn and manage threads, RC_NO_THREADS
 * simply disables the mutexes that provide thread safety. rc_compat
 * carries native recursive mutexes for the threaded consoles, so
 * threaded builds keep their locks there too. */
#if !defined(HAVE_THREADS)
#define RC_NO_THREADS 1
#endif
#define RC_CLIENT_SUPPORTS_HASH 1

#include "../libretro-common/formats/cdfs/cdfs.c"
#include "../libretro-common/streams/cdfs_file.c"

#include "../cheevos/cheevos.c"
#include "../cheevos/cheevos_client.c"
#include "../cheevos/cheevos_menu.c"
#include "../cheevos/cheevos_badge.c"
#include "../cheevos/cheevos_ciso.c"

#if defined(HAVE_CHEEVOS_RVZ) && defined(HAVE_RZSTD)
#include "../libretro-common/formats/rvz/rvz.c"
#ifndef HAVE_7ZIP
/* its LZMA and LZMA2, without the 7z backend */
#include "../libretro-common/formats/7z/r7z_lzma_stream.c"
#include "../libretro-common/formats/7z/r7z_lzma2.c"
#endif
#endif

#include "../deps/rcheevos/src/rc_client.c"
#include "../deps/rcheevos/src/rc_compat.c"
#include "../deps/rcheevos/src/rc_libretro.c"
#include "../deps/rcheevos/src/rc_util.c"
#include "../deps/rcheevos/src/rapi/rc_api_common.c"
#include "../deps/rcheevos/src/rapi/rc_api_info.c"
#include "../deps/rcheevos/src/rapi/rc_api_runtime.c"
#include "../deps/rcheevos/src/rapi/rc_api_user.c"
#include "../deps/rcheevos/src/rcheevos/alloc.c"
#include "../deps/rcheevos/src/rcheevos/condition.c"
#include "../deps/rcheevos/src/rcheevos/condset.c"
#include "../deps/rcheevos/src/rcheevos/consoleinfo.c"
#include "../deps/rcheevos/src/rcheevos/format.c"
#include "../deps/rcheevos/src/rcheevos/lboard.c"
#include "../deps/rcheevos/src/rcheevos/memref.c"
#include "../deps/rcheevos/src/rcheevos/operand.c"
#include "../deps/rcheevos/src/rcheevos/richpresence.c"
#include "../deps/rcheevos/src/rcheevos/runtime.c"
#include "../deps/rcheevos/src/rcheevos/runtime_progress.c"
#include "../deps/rcheevos/src/rcheevos/trigger.c"
#include "../deps/rcheevos/src/rcheevos/value.c"
#ifndef HAVE_CRYPTO
#ifndef CRYPTO_AES_ONLY
#define CRYPTO_AES_ONLY
#endif
#include "../libretro-common/crypto/crypto.c"
#endif
#include "../cheevos/cheevos_aes.c"
#include "../deps/rcheevos/src/rhash/cdreader.c"
#include "../deps/rcheevos/src/rhash/hash.c"
#include "../deps/rcheevos/src/rhash/hash_rom.c"
#include "../deps/rcheevos/src/rhash/hash_disc.c"
#include "../deps/rcheevos/src/rhash/hash_zip.c"
#include "../deps/rcheevos/src/rhash/hash_encrypted.c"

#endif

/*============================================================
MD5
============================================================ */
#include "../libretro-common/utils/md5.c"

/*============================================================
CHEATS
============================================================ */
#ifdef HAVE_CHEATS
#include "../cheat_manager.c"
#endif
#include "../libretro-common/hash/lrc_hash.c"

/*============================================================
CRYPTO
============================================================ */
#ifdef HAVE_CRYPTO
#include "../libretro-common/crypto/crypto.c"
#include "../libretro-common/crypto/kdf.c"
#include "../libretro-common/crypto/pk.c"
#include "../libretro-common/crypto/x509.c"
#endif

#include "../gfx/video_driver.c"
#include "../gfx/common/video_mode_select.c"
#include "../gfx/video_views.c"
#include "../gfx/common/hdr_readback.c"
#include "../gfx/video_session_hw.c"
#include "../gfx/video_screen_prefs.c"
#if defined(HAVE_VIDEO_WINDOWS)
#include "../gfx/video_windows.c"
#endif
/*============================================================
UI COMMON CONTEXT
============================================================ */
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../gfx/common/win32_common.c"
#endif

/*============================================================
VIDEO CONTEXT
============================================================ */
#include "../gfx/drivers_context/gfx_null_ctx.c"

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_VULKAN) || defined(HAVE_OPENGLES) || defined(HAVE_OPENGL_CORE)
#include "../gfx/common/gl_common.c"
#endif

#if defined(_WIN32) && !defined(_XBOX)

#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGLES)) && !defined(HAVE_ANGLE)
#ifndef __WINRT__
#include "../gfx/common/win_wgl_dxgi.c"
#endif
#include "../gfx/drivers_context/wgl_ctx.c"
#endif
#if defined(HAVE_VULKAN)
#include "../gfx/drivers_context/w_vk_ctx.c"
#endif

#if !defined(__WINRT__)
#include "../gfx/display_servers/dispserv_win32.c"
#endif

#endif

#if defined(ANDROID)
#include "../gfx/common/android_windows.c"
#include "../gfx/drivers_context/android_ctx.c"
#if defined(HAVE_OPENXR) && defined(HAVE_OPENGLES3)
#include "../gfx/drivers_context/gl_android_openxr_ctx.c"
#endif
#if defined(HAVE_VULKAN)
#include "../gfx/drivers_context/android_vk_ctx.c"
#if defined(HAVE_VULKAN_CUSTOM_DRIVER)
#include "../gfx/common/vulkan_custom_driver.c"
#include "../gfx/common/vulkan_custom_driver_glue.c"
#include "../gfx/common/vulkan_custom_driver_android.c"
#include "../gfx/common/vulkan_custom_driver_linker.c"
#endif
#if defined(HAVE_OPENXR)
#include "../gfx/drivers_context/android_vk_openxr_ctx.c"
#endif
#endif
#include "../gfx/display_servers/dispserv_android.c"
#elif defined(__QNX__)
#include "../gfx/drivers_context/qnx_ctx.c"
#elif defined(__EMSCRIPTEN__)
#include "../gfx/drivers_context/emscriptenegl_ctx.c"
#elif defined(__PS3__)
#include "../gfx/display_servers/dispserv_ps3_modes.c"
#include "../gfx/display_servers/dispserv_ps3.c"
#include "../gfx/drivers_context/ps3_ctx.c"
#endif

#if defined(HAVE_VIVANTE_FBDEV)
#include "../gfx/drivers_context/vivante_fbdev_ctx.c"
#endif

#if defined(HAVE_OPENDINGUX_FBDEV)
#include "../gfx/drivers_context/opendingux_fbdev_ctx.c"
#endif

#ifdef HAVE_WAYLAND
#include "../gfx/drivers_context/wayland_ctx.c"
#include "../gfx/display_servers/dispserv_wl.c"
#ifdef HAVE_VULKAN
#include "../gfx/drivers_context/wayland_vk_ctx.c"
#endif
#endif

#ifdef HAVE_DRM
#include "../gfx/common/drm_common.c"
#endif

#ifdef HAVE_VULKAN
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
#include "../gfx/common/vulkan_android.c"
#include "../gfx/common/android_image_queue.c"
#include "../gfx/common/android_frame.c"
#include "../gfx/common/vulkan_android_queue.c"
#ifdef HAVE_THREADS
#include "../gfx/common/mediacodec_inventory.c"
#include "../gfx/common/android_image_ndk.c"
#include "../gfx/common/mediacodec_session.c"
#include "../gfx/common/mediacodec_color.c"
#include "../gfx/common/mediacodec_frame_export.c"
#ifdef HAVE_RMP4
#include "../gfx/common/mediacodec_hevc.c"
#endif
#ifdef HAVE_RVP9
#include "../gfx/common/mediacodec_vp9.c"
#endif
#ifdef HAVE_RAV1
#include "../gfx/common/mediacodec_av1.c"
#endif
#endif
#endif
#if defined(ANDROID) && defined(HAVE_THREADS)
#include "../record/record_android_capture_device.c"
#endif
#include "../gfx/common/vulkan_common.c"
#include "../gfx/video_session_vulkan.c"
#include "../gfx/common/vulkan_encode_device.c"
#include "../libretro-common/vulkan/vulkan_symbol_wrapper.c"
#if defined(HAVE_VULKAN_CUSTOM_DRIVER) && !defined(ANDROID)
#include "../gfx/common/vulkan_custom_driver.c"
#include "../gfx/common/vulkan_custom_driver_glue.c"
#include "../gfx/common/vulkan_custom_driver_desktop.c"
#endif
#ifdef HAVE_RMP4
#include "../gfx/common/vulkan_video_decode.c"
#endif
#ifdef HAVE_OPENXR
#include "../gfx/common/vulkan_openxr.c"
#endif
#ifdef HAVE_VULKAN_DISPLAY
#include "../gfx/drivers_context/khr_display_ctx.c"
#endif
#endif

#ifdef HAVE_OPENXR
/* The headset's units that name no graphics API. */
#include "../gfx/video_xr.c"
#include "../gfx/common/openxr.c"
#include "../input/common/input_openxr.c"
#include "../deps/openxr/src/openxr_loader.c"
#if defined(ANDROID) && defined(HAVE_OPENGLES3)
#include "../gfx/common/openxr_binding_gles.c"
#endif
#endif

#if defined(HAVE_KMS)
#include "../gfx/drivers_context/drm_ctx.c"
#include "../gfx/display_servers/dispserv_kms.c"
#include "../gfx/common/drm_hdr.c"
#include "../gfx/common/egl_gbm_frames.c"
#endif

#if defined(HAVE_VIDEOCORE)
#include "../gfx/display_servers/dispserv_videocore.c"
#endif

#if defined(HAVE_EGL)
#include "../gfx/common/egl_common.c"

#if defined(HAVE_VIDEOCORE)
#include "../gfx/drivers_context/vc_egl_ctx.c"
#endif

#if defined(_WIN32) && defined(HAVE_ANGLE)
#include "../gfx/common/angle_common.c"
#endif

#if defined(__WINRT__)
#include "../gfx/drivers_context/uwp_egl_ctx.c"
#endif

#endif

#if defined(HAVE_X11)
#include "../gfx/common/x11_common.c"
#include "../gfx/common/x11_monitors.c"
#include "../gfx/common/xinerama_common.c"
#include "../gfx/display_servers/dispserv_x11.c"


#ifndef HAVE_OPENGLES
#include "../gfx/drivers_context/x_ctx.c"
#endif

#if defined(HAVE_VULKAN) && defined(HAVE_XCB)
#include "../gfx/drivers_context/x_vk_ctx.c"
#endif

#ifdef HAVE_EGL
#include "../gfx/drivers_context/xegl_ctx.c"
#endif

#endif

/*============================================================
VIDEO SHADERS
============================================================ */
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_HLSL) || defined(HAVE_SLANG)
#include "../gfx/video_shader_parse.c"
#endif

/* The Xcode projects take rslc in here; the other griffin builds
 * compile griffin_rslc.c on its own. */
#ifdef HAVE_RSLC_GRIFFIN
#include "griffin_rslc.c"
#endif

#ifdef HAVE_SLANG
#include "../gfx/drivers_shader/glslang_util.c"
#include "../gfx/drivers_shader/slang_cache.c"
#include "../gfx/drivers_shader/slang_rect.c"
#include "../gfx/drivers_shader/slang_blob.c"
#include "../gfx/drivers_shader/slang_process.c"
#endif

/* Must mirror the guard this file carried in griffin_cpp.cpp exactly:
 * shader_vulkan.c calls vulkan_common.c and the Vulkan symbol wrapper,
 * neither of which is in the build unless HAVE_VULKAN is set.  HAVE_SLANG
 * alone is a real configuration (MSVC lanes ship D3D + slang without
 * Vulkan) and compiling this file there produces unresolved externals at
 * link time, not a compile error. */
#if defined(HAVE_VULKAN) && defined(HAVE_SLANG)
#include "../gfx/drivers_shader/shader_vulkan.c"
#endif

/* Must mirror the guard on shader_gl3.c in griffin_cpp.cpp exactly:
 * that is the only consumer of spirv_opengl_lower(). */
#if defined(HAVE_OPENGL_CORE) && defined(HAVE_SLANG)
#include "../gfx/drivers_shader/spirv_opengl.c"
#endif

/* Guard copied verbatim from the one this file carried in
 * griffin_cpp.cpp; shader_gl3.c calls the gl3 driver's helpers and
 * spirv_opengl_lower(), both of which are inside the same pair of
 * defines. */
#if defined(HAVE_OPENGL_CORE) && defined(HAVE_SLANG)
#include "../gfx/drivers_shader/shader_gl3.c"
#endif

#ifdef HAVE_CG
#ifdef HAVE_OPENGL
#include "../gfx/drivers_shader/shader_gl_cg.c"
#endif
#endif

#ifdef HAVE_GLSL
#include "../gfx/drivers_shader/shader_glsl.c"
#endif

/*============================================================
VIDEO IMAGE
============================================================ */

#include "../libretro-common/formats/image_texture.c"
#include "../libretro-common/streams/image_texture_file.c"
#include "../libretro-common/formats/image/image_yuv_blit.c"
#include "../libretro-common/formats/image_texture_scale.c"
#include "../libretro-common/formats/image_texture_set.c"

#ifdef HAVE_RTGA
#include "../libretro-common/formats/tga/rtga.c"
#endif
#ifdef HAVE_RGIF
#include "../libretro-common/formats/gif/rgif.c"
#endif

#include <formats/rpdf.h>
#if HAVE_RPDF && (defined(HAVE_MENU) || defined(HAVE_IMAGEVIEWER))
#include "../libretro-common/formats/jbig2/rjbig2.c"
#include "../libretro-common/formats/jpeg2000/rjp2.c"
#include "../libretro-common/formats/pdf/rpdf.c"
#endif
#ifdef HAVE_IMAGEVIEWER
#include "../cores/libretro-imageviewer/image_core.c"
#endif

#include "../libretro-common/formats/audio_transfer.c"

/* The arms in audio_transfer.c are enabled by their own HAVE_, not by
 * the mixer's, so the decoders behind them have to be built on the same
 * condition.  They used to sit inside HAVE_AUDIOMIXER, which left a
 * build with a codec enabled and the mixer disabled compiling calls to
 * decoders nothing had compiled. */

#ifdef HAVE_ROPUS
#include "../libretro-common/formats/opus/ropus.c"
#endif

#ifdef HAVE_RAAC
#include "../libretro-common/formats/aac/raac.c"
#endif

#ifdef HAVE_RMODTRACKER
#include "../libretro-common/formats/mod/rmodtracker.c"
#endif

#include "../libretro-common/formats/image_transfer.c"
#include "../libretro-common/formats/video_player.c"
#include "../libretro-common/formats/data_transfer.c"
#include "../libretro-common/streams/data_transfer_file.c"
#ifdef HAVE_RPNG
#include "../libretro-common/formats/png/rpng.c"
#include "../libretro-common/formats/png/rpng_apng.c"
#include "../libretro-common/formats/png/rpng_encode.c"
#include "../libretro-common/file/rpng_file.c"
#endif
#if defined(HAVE_RJPEG) \
      || (HAVE_RPDF && (defined(HAVE_MENU) || defined(HAVE_IMAGEVIEWER)))
#include "../libretro-common/formats/jpeg/rjpeg.c"
#endif
#ifdef HAVE_RBMP
#include "../libretro-common/formats/bmp/rbmp.c"
#endif
#if defined(HAVE_RPNG) || defined(HAVE_RJPEG) || defined(HAVE_RBMP) \
      || defined(HAVE_RWEBP) \
      || (HAVE_RPDF && (defined(HAVE_MENU) || defined(HAVE_IMAGEVIEWER)))
#include "../libretro-common/formats/image/image_cms.c"
#endif
#ifdef HAVE_RWEBP
#include "../libretro-common/formats/webp/rwebp.c"
#endif
#if defined(HAVE_RWEBP) || defined(HAVE_RWEBM) || defined(HAVE_RMP4)
#include "../libretro-common/formats/vp8/rvp8.c"
#endif

#ifdef HAVE_RWEBM
#include "../libretro-common/formats/webm/rwebm.c"
#include "../libretro-common/formats/webm/rwebm_video.c"
#include "../libretro-common/formats/webm/rwebm_audio.c"
#endif

#if defined(HAVE_RMP4) || defined(HAVE_RWEBM)
#include "../libretro-common/formats/h264/rh264.c"
#include "../libretro-common/formats/h265/rh265.c"
#endif
#ifdef HAVE_RFLV
#include "../libretro-common/formats/flv/rflv_mux.c"
#endif

#ifdef HAVE_RMP4
#include "../libretro-common/formats/mp4/rmp4.c"
#include "../libretro-common/formats/mp4/rmp4_video.c"
#include "../libretro-common/formats/mp4/rmp4_audio.c"
#endif

#ifdef HAVE_RVP9
#include "../libretro-common/formats/vp9/rvp9.c"
#endif

#ifdef HAVE_RAV1
#include "../libretro-common/formats/av1/rav1_hw.c"
#endif

#ifdef HAVE_RMPEG1
#include "../libretro-common/formats/mpeg1/rmpeg1_ps.c"
#include "../libretro-common/formats/mpeg1/rmpeg1_video.c"
#include "../libretro-common/formats/dvd/rdvd.c"
#include "../libretro-common/formats/dvd/rdvd_decoder.c"
#include "../libretro-common/formats/dvd/rdvd_css.c"
#include "../libretro-common/formats/dvd/rdvd_keycheck.c"
#include "../libretro-common/formats/dvd/rdvd_vm.c"
#include "../libretro-common/formats/dvd/rdvd_nav.c"
#include "../libretro-common/formats/dvd/rdvd_overlay.c"
#include "../libretro-common/streams/rdvd_css_disc.c"
#include "../libretro-common/streams/rdvd_stream.c"
#include "../libretro-common/streams/rdvd_vfs.c"
#ifndef HAVE_CHEEVOS
#include "../libretro-common/formats/cdfs/cdfs.c"
#include "../libretro-common/streams/cdfs_file.c"
#endif
#include "../libretro-common/streams/rdvd_disc.c"
#endif
#if defined(HAVE_RVP9) || defined(HAVE_RMP4) || defined(HAVE_RWEBM)
#include "../libretro-common/formats/image/image_hdr_blit.c"
#endif
#if defined(HAVE_RWEBM) || defined(HAVE_RMP4)
/* The row-band splitter the video streams' blits run through. */
#include "../libretro-common/formats/image/image_blit_bands.c"
#endif
#ifdef HAVE_RDDS
#include "../libretro-common/formats/dds/rdds.c"
#endif

#include "../libretro-common/formats/bmp/rbmp_encode.c"
#include "../libretro-common/file/rbmp_file.c"

#ifdef HAVE_RAC3
#include "../libretro-common/formats/ac3/rac3_frame.c"
#include "../libretro-common/formats/ac3/rac3_decode.c"
#include "../libretro-common/formats/ac3/rac3_encode.c"
#include "../libretro-common/formats/iec61937/iec61937.c"
#elif defined(__MACH__) && defined(HAVE_COREAUDIO) && !TARGET_OS_IPHONE
#include <AvailabilityMacros.h>
#if MAC_OS_X_VERSION_MIN_REQUIRED >= 1050
/* The Xcode unity builds do not consume the Makefile's RAC3 objects. */
#define HAVE_COREAUDIO_AC3 1
#include "../libretro-common/formats/ac3/rac3_frame.c"
#include "../libretro-common/formats/ac3/rac3_encode.c"
#define put16 coreaudio_iec61937_put16
#include "../libretro-common/formats/iec61937/iec61937.c"
#undef put16
#endif
#endif

#ifdef HAVE_RLPCM
#include "../libretro-common/formats/lpcm/rlpcm.c"
#endif

#ifdef HAVE_RDTS
#include "../libretro-common/formats/dts/rdts.c"
#endif
#ifdef HAVE_RDTS_DECODER
#include "../libretro-common/formats/dts/rdts_decode.c"
#endif

#ifdef HAVE_RWAV
#include "../libretro-common/formats/wav/rwav.c"
#endif

/*============================================================
VIDEO DRIVER
============================================================ */
#if defined(_WIN32) && (defined(HAVE_D3D) || defined(HAVE_VULKAN))
#include "../gfx/common/d3d_driver_pacing.c"
#include "../libretro-common/gfx/nvidia/nvapi_loader.c"
#endif
#ifdef HAVE_TEMPORAL_UPSCALER
#include "../gfx/video_upscaler.c"
#include "../gfx/common/ffx_common.c"
#include "../gfx/common/xess_common.c"
#include "../libretro-common/gfx/nvidia/ngx_loader.c"
#include "../libretro-common/gfx/amd/ffx_loader.c"
#include "../libretro-common/gfx/intel/xess_loader.c"
#ifdef HAVE_VULKAN
#include "../gfx/common/vulkan_upscaler.c"
#include "../gfx/common/vulkan_ngx.c"
#include "../gfx/common/vulkan_ffx.c"
#include "../gfx/common/vulkan_xess.c"
#endif
#ifdef HAVE_D3D12
#include "../gfx/common/d3d12_upscaler.c"
#include "../gfx/common/d3d12_ngx.c"
#include "../gfx/common/d3d12_ffx.c"
#include "../gfx/common/d3d12_xess.c"
#endif
#endif
#if defined(HAVE_D3D)
#include "../gfx/common/d3d_common.c"

#if defined(HAVE_D3D8)
#include "../gfx/drivers/d3d8.c"
#endif

#if defined(HAVE_D3D9)
#include "../gfx/common/d3d9_common.c"

#ifdef HAVE_HLSL
#include "../gfx/drivers/d3d9hlsl.c"
#endif

#ifdef HAVE_CG
#include "../gfx/drivers/d3d9cg.c"
#endif

#endif

#endif

#if defined(HAVE_D3D11)
#include "../gfx/drivers/d3d11.c"
#include "../gfx/common/d3d11_deferred_proxy.c"
#endif

#if (defined(HAVE_D3D11) || defined(HAVE_D3D12)) \
 && (defined(HAVE_RMP4) || defined(HAVE_RWEBM)) \
 && !defined(__WINRT__)
#include "../gfx/common/d3d11_video_decode.c"
#endif

#if defined(HAVE_D3D12)
#include "../gfx/common/nvenc_d3d12.c"
#ifndef HAVE_PYROWAVE
#include "../record/record_gpu_queue.c"
#endif
/* The output, session and dispatch pieces need the AC3 encoder. */
#ifndef HAVE_RAC3
#define RECORD_GPU_D3D12_ONLY
#define RECORD_GPU_D3D12_WITH_CAPTURE
#define RECORD_GPU_D3D12_WITH_WORKER
#endif
#include "../record/record_gpu_d3d12.c"
#ifndef HAVE_RAC3
#include "../libretro-common/formats/ac3/rac3_frame.c"
#endif
#include "../record/record_mux_mp4.c"
#include "../record/record_file_win32.c"
#include "../gfx/drivers/d3d12.c"
#endif

#ifdef HAVE_MF_AUDIO
#include "../record/record_mf_audio.c"
#if (defined(HAVE_D3D12) || defined(HAVE_RECORD_VULKAN)) && defined(HAVE_RTMP) && defined(HAVE_RFLV)
#include "../record/record_aac_audio.c"
#include "../record/record_stream_gpu.c"
#ifdef HAVE_D3D12
#include "../record/record_stream_d3d12.c"
#endif
#ifdef HAVE_RECORD_VULKAN
#include "../record/record_stream_vulkan.c"
#endif
#endif
#endif

#if defined(HAVE_D3D10)
#include "../gfx/drivers/d3d10.c"
#endif

#if defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12) \
 || (defined(HAVE_D3D9) && defined(HAVE_HLSL))
#include "../gfx/common/d3d_builtin.c"
#endif
#if defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12) \
 || (defined(HAVE_D3D9) && defined(HAVE_HLSL))
#include "../gfx/common/d3dcompiler_common.c"
#include "../gfx/common/d3d_pass_code.c"
#endif

#if defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12)
#include "../gfx/common/dxgi_common.c"
#endif

#if defined(GEKKO) && defined(HAVE_LIBOGC)
#ifdef HW_RVL
#include "../gfx/drivers/gx_gfx_vi_encoder_libogc.c"
#include "../libretro-common/memory/mem2_manager_libogc.c"
#endif
#endif

#if defined(__wiiu__)
#include "../gfx/drivers/gx2_gfx.c"
#endif

#ifdef HAVE_SDL2
#include "../gfx/drivers/sdl2_gfx.c"
#include "../gfx/common/sdl2_common.c"
#include "../gfx/display_servers/dispserv_sdl2.c"
#endif

#if defined(DINGUX) && defined(HAVE_SDL_DINGUX)
#if defined(RS90) || defined(MIYOO)
#include "../gfx/drivers/sdl_rs90_gfx.c"
#else
#include "../gfx/drivers/sdl_dingux_gfx.c"
#endif
#endif

#ifdef HAVE_VG
#include "../gfx/drivers/vg.c"
#endif

#ifdef HAVE_OMAP
#include "../gfx/drivers/omap_gfx.c"
#endif

#if defined(HAVE_VULKAN) || (defined(HAVE_OPENGL_CORE) && defined(HAVE_SLANG))
#include "../gfx/common/spirv_shaders.c"
#endif

#if defined(HAVE_VULKAN) && !defined(HAVE_VULKAN_GRIFFIN_SEPARATE)
#include "../gfx/drivers/vulkan.c"
#endif

#if defined(HAVE_PLAIN_DRM)
#include "../gfx/drivers/drm_gfx.c"
#endif

#ifdef HAVE_OPENGL1
#include "../gfx/drivers/gl1.c"
#endif

#ifdef HAVE_OPENGL_CORE
#include "../gfx/drivers/gl3.c"
#endif

#ifdef HAVE_OPENGL
#include "../gfx/drivers/gl2.c"
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE)
#include "../libretro-common/gfx/gl_capabilities.c"

#ifndef HAVE_PSGL
#include "../libretro-common/glsym/rglgen.c"
#if defined(HAVE_OPENGLES2)
#include "../libretro-common/glsym/glsym_es2.c"
#elif defined(HAVE_OPENGLES3)
#include "../libretro-common/glsym/glsym_es3.c"
#else
#include "../libretro-common/glsym/glsym_gl.c"
#endif
#endif

#endif

#ifdef HAVE_XVIDEO
#include "../gfx/drivers/xvideo.c"
#endif

#if defined(HAVE_GCM)
#include "../gfx/drivers/rsx_gfx.c"
#elif defined(GEKKO)
#include "../gfx/display_servers/dispserv_gx_modes.c"
#ifdef HAVE_LIBOGC
#include "../gfx/display_servers/dispserv_gx_libogc.c"
#include "../gfx/drivers/gx_gfx_libogc.c"
#else
#include "../gfx/display_servers/dispserv_gekko.c"
#include "../gfx/drivers/gekko_gfx.c"
#endif
#elif defined(PSP)
#include "../gfx/drivers/psp1_gfx.c"
#elif defined(PS2)
#include "../gfx/drivers/ps2_gfx.c"
#elif defined(HAVE_GXM)
#include "../gfx/drivers/gxm_gfx.c"
#elif defined(_3DS)
#include "../gfx/drivers/ctr_gfx.c"
#elif defined(XENON)
#include "../gfx/drivers/xenon360_gfx.c"
#elif defined(DJGPP)
#include "../gfx/drivers/vga_gfx.c"
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#ifdef HAVE_GDI
#include "../gfx/drivers/gdi_gfx.c"
#endif
#endif

/*============================================================
FONTS
============================================================ */

#include "../gfx/bitmapfont.c"

#include "../gfx/font_driver.c"

#include "../libretro-common/gfx/font/rtt.c"
#include "../gfx/drivers_font_renderer/stb.c"

#if defined(HAVE_FREETYPE)
#include "../gfx/drivers_font_renderer/freetype.c"
#endif

#if defined(__APPLE__) && defined(HAVE_CORETEXT)
#include "../gfx/drivers_font_renderer/coretext.c"
#endif

/*============================================================
INPUT
============================================================ */

#include "../input/input_driver.c"
#include "../input/input_driver_choice.c"
#include "../input/input_overlay_textures.c"
#include "../input/input_overlay_alpha.c"
#ifdef HAVE_BSV_MOVIE
#include "../input/bsv/bsvmovie.c"
#include "../input/bsv/uint32s_index.c"
#ifdef HAVE_STATESTREAM
#include "../libretro-common/encodings/encoding_xxh3.c"
#endif
#endif
#include "../input/input_keymaps.c"
#include "../tasks/task_autodetect.c"
#include "../input/input_autodetect_builtin.c"

#ifdef HAVE_BLISSBOX
#include "../tasks/task_autodetect_blissbox.c"
#endif

#ifdef HAVE_AUDIOMIXER
#include "../tasks/task_audio_mixer.c"
#endif

#ifdef HAVE_OVERLAY
#include "../led/drivers/led_overlay.c"
#include "../input/overlay_v2_builtin.c"
#include "../input/overlay_v2_art.c"
#ifdef HAVE_MENU
#include "../input/overlay_editor.c"
#endif
#include "../tasks/task_overlay.c"
#endif

#ifdef HAVE_X11
#include "../input/common/input_x11_common.c"
#endif

#if defined(_WIN32) && !defined(_XBOX) && _WIN32_WINNT >= 0x0501 && !defined(__WINRT__)
#ifdef HAVE_WINRAWINPUT
/* winraw only available since XP */
#include "../input/drivers/winraw_input.c"
#include "../input/drivers_joypad/winraw_joypad.c"
#endif
#endif

#if defined(SN_TARGET_PSP2) || defined(PSP) || defined(VITA)
#include "../input/drivers/psp_input.c"
#include "../input/drivers_joypad/psp_joypad.c"
#elif defined(PS2)
#include "../input/drivers/ps2_input.c"
#include "../input/drivers_joypad/ps2_joypad.c"
#elif defined(__PS3__)
#include "../input/drivers/ps3_input.c"
#include "../input/drivers_joypad/ps3_joypad.c"
#elif defined(ORBIS)
#include "../input/drivers/ps4_input.c"
#include "../input/drivers_joypad/ps4_joypad.c"
#elif defined(_3DS)
#include "../input/drivers/ctr_input.c"
#include "../input/drivers_joypad/ctr_joypad.c"
#elif defined(GEKKO)
#include "../input/drivers/gx_input.c"
#ifdef HAVE_LIBOGC
#include "../input/drivers_joypad/gx_joypad_libogc.c"
#else
#include "../input/drivers_joypad/gekko_joypad.c"
#endif
#elif defined(__wiiu__)
#include "../input/common/hid/hid_device_driver.c"
#include "../input/common/hid/device_wiiu_gca.c"
#include "../input/common/hid/device_ds3.c"
#include "../input/common/hid/device_ds4.c"
#include "../input/common/hid/device_null.c"
#include "../input/drivers/wiiu_input.c"
#include "../input/drivers_joypad/wiiu_joypad.c"
#include "../input/drivers_joypad/wiiu/hidpad_driver.c"
#include "../input/drivers_joypad/wiiu/kpad_driver.c"
#include "../input/drivers_joypad/wiiu/wpad_driver.c"
#elif defined(_XBOX)
#include "../input/drivers/xdk_xinput_input.c"
#ifdef _XBOX1
#include "../input/drivers_joypad/xdk_joypad.c"
#endif
#elif defined(XENON)
#include "../input/drivers/xenon360_input.c"
#elif defined(ANDROID)
#include "../input/drivers/android_input.c"
#include "../input/drivers_joypad/android_joypad.c"
#elif defined(__QNX__)
#include "../input/drivers/qnx_input.c"
#include "../input/drivers_joypad/qnx_joypad.c"
#elif defined(__EMSCRIPTEN__)
#include "../input/drivers/rwebinput_input.c"
#include "../input/drivers_joypad/rwebpad_joypad.c"
#elif defined(DJGPP)
#include "../input/drivers/dos_input.c"
#include "../input/drivers_joypad/dos_joypad.c"
#elif defined(__WINRT__)
#include "../input/drivers/xdk_xinput_input.c"
#elif defined(DINGUX) && defined(HAVE_SDL_DINGUX)
#include "../input/drivers/sdl_dingux_input.c"
#include "../input/drivers_joypad/sdl_dingux_joypad.c"
#endif

#ifdef HAVE_WAYLAND
#include "../input/common/wayland_common.c"
#include "../input/drivers/wayland_input.c"
#endif

#ifdef HAVE_DINPUT
#include "../input/drivers/dinput.c"
#include "../input/drivers_joypad/dinput_joypad.c"
#endif

#ifdef HAVE_WIN32INPUT
#include "../input/drivers/win32_input.c"
#endif

#ifdef HAVE_WINMM_JOYPAD
#include "../input/drivers_joypad/winmm_joypad.c"
#endif

#ifdef HAVE_XINPUT
#ifdef HAVE_DINPUT
#include "../input/drivers_joypad/xinput_hybrid_joypad.c"
#else
#include "../input/drivers_joypad/xinput_joypad.c"
#endif
#endif

/* the thread the joypad drivers write to their controllers from */
#if defined(HAVE_XINPUT) || defined(HAVE_WINRAWINPUT) || defined(HAVE_UDEV) || defined(ANDROID) \
   || (defined(DINGUX) && defined(HAVE_SDL_DINGUX))
#include "../input/common/output_writer.c"
#endif

#if defined(__linux__) && !defined(ANDROID)
#include "../input/common/linux_common.c"
#include "../input/drivers/linuxraw_input.c"
#include "../input/drivers_joypad/linuxraw_joypad.c"
#endif

#ifdef HAVE_X11
#include "../input/drivers/x11_input.c"
#endif

#ifdef HAVE_UDEV
#include "../input/drivers/udev_input.c"
#include "../input/drivers_joypad/udev_joypad.c"
#endif

#ifdef HAVE_TEST_DRIVERS
#include "../input/drivers_joypad/test_joypad.c"
#include "../input/drivers/test_input.c"
#endif

/*============================================================
INPUT (HID)
============================================================ */
#ifdef HAVE_HID
#include "../input/common/input_hid_common.c"
#include "../input/drivers_joypad/hid_joypad.c"

#if defined(HAVE_LIBUSB) && defined(HAVE_THREADS)
#include "../input/drivers_hid/libusb_hid.c"
#endif

#ifdef HAVE_HIDRAW
#include "../input/drivers_hid/hidraw_hid.c"
#endif

#if defined(HAVE_WINUSB) && defined(HAVE_THREADS)
#include "../input/drivers_hid/winusb_hid.c"
#include "../input/drivers_hid/winusb_bind.c"
#ifdef HAVE_WGI
#include "../input/drivers_hid/winusb_wgi.c"
#endif
#endif

#ifdef HAVE_BTSTACK
#include "../input/drivers_hid/btstack_hid.c"
#endif

#if defined(__APPLE__) && defined(HAVE_IOHIDMANAGER)
#include "../input/drivers_hid/iohidmanager_hid.c"
#endif

#ifdef HAVE_WIIUSB_HID
#include "../input/drivers_hid/wiiusb_hid_libogc.c"
#endif

#ifdef HAVE_GEKKO_HID
#include "../input/drivers_hid/gekko_hid.c"
#endif

#include "../input/connect/joypad_connection.c"
#include "../input/connect/connect_ps3.c"
#include "../input/connect/connect_ps4.c"
#include "../input/connect/connect_ps5.c"
#include "../input/connect/connect_switch_pro.c"
#include "../input/connect/connect_switch2_pro.c"
#include "../input/connect/connect_wii.c"
#include "../input/connect/connect_wiiupro.c"
#include "../input/connect/connect_snesusb.c"
#include "../input/connect/connect_nesusb.c"
#include "../input/connect/connect_wiiugca.c"
#include "../input/connect/connect_xid.c"
#include "../input/connect/connect_ps2adapter.c"
#include "../input/connect/connect_psxadapter.c"
#include "../input/connect/connect_retrode.c"
#include "../input/connect/connect_ps4_hori_mini.c"
#include "../input/connect/connect_kade.c"
#include "../input/connect/connect_zerodelay_dragonrise.c"
#include "../input/connect/connect_8bitdo.c"
#include "../input/connect/connect_gamecube_pc.c"
#endif

/*============================================================
 KEYBOARD EVENT
 ============================================================ */
#ifdef HAVE_XKBCOMMON
#include "../input/drivers_keyboard/keyboard_event_xkb.c"
#endif

/*============================================================
FIFO BUFFER
============================================================ */
#include "../libretro-common/queues/fifo_queue.c"
#include "../libretro-common/queues/retro_spsc.c"
/* Native audio workers and V4L2 capture may need synchronization
 * even when frontend threading is disabled. */
#if defined(HAVE_THREADS) || (defined(HAVE_VIDEOPROCESSOR) && defined(HAVE_ALSA)) \
      || (defined(_WIN32) && !defined(_XBOX) \
      && (defined(HAVE_DSOUND) || defined(HAVE_XAUDIO) || defined(HAVE_WAVEOUT) \
      || defined(HAVE_ASIO)))
#define GRIFFIN_NEEDS_RTHREADS
#include "../libretro-common/rthreads/retro_eventcount.c"
#endif
#if defined(HAVE_THREADS)
#include "../libretro-common/queues/retro_waitable_spsc.c"
#include "../libretro-common/rthreads/retro_procbarrier.c"
#include "../libretro-common/rthreads/retro_asym_eventcount.c"
#endif

/*============================================================
AUDIO RESAMPLER
============================================================ */
#include "../libretro-common/audio/resampler/audio_resampler.c"
#include "../libretro-common/audio/resampler/audio_resampler_int16.c"
#include "../libretro-common/audio/resampler/drivers/sinc_resampler.c"
#include "../libretro-common/audio/resampler/drivers/sinc_resampler_int16.c"
#ifdef HAVE_NEAREST_RESAMPLER
#include "../libretro-common/audio/resampler/drivers/nearest_resampler.c"
#include "../libretro-common/audio/resampler/drivers/nearest_resampler_int16.c"
#endif
#ifdef HAVE_CC_RESAMPLER
#include "../audio/drivers_resampler/cc_resampler.c"
#include "../audio/drivers_resampler/cc_resampler_int16.c"
#endif

/*============================================================
CAMERA
============================================================ */
#include "../camera/camera_driver.c"
#if defined(ANDROID)
#include "../camera/drivers/android.c"
#elif defined(__EMSCRIPTEN__)
#include "../camera/drivers/rwebcam.c"
#endif

#ifdef HAVE_V4L2
#include "../camera/drivers/video4linux2.c"
#endif
#if defined(HAVE_PIPEWIRE) && defined(HAVE_PIPEWIRE_STABLE)
#include "../camera/drivers/pipewire.c"
#endif

#ifdef HAVE_FFMPEG
#include "../camera/drivers/ffmpeg.c"
#endif

#ifdef HAVE_VIDEOPROCESSOR
#include "../cores/libretro-video-processor/video_processor_v4l2.c"
#endif

/*============================================================
LEDS
============================================================ */

#include "../led/led_driver.c"

#if defined(HAVE_RPILED)
#include "../led/drivers/led_rpi.c"
#include "../led/drivers/led_sys_linux.c"
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../led/drivers/led_win32_keyboard.c"
#elif defined(HAVE_X11)
#include "../led/drivers/led_x11_keyboard.c"
#endif

/*============================================================
LOCATION
============================================================ */
#if defined(ANDROID)
#include "../location/drivers/android.c"
#endif

/*============================================================
RSOUND
============================================================ */
#ifdef HAVE_RSOUND
#include "../audio/librsound.c"
#include "../audio/drivers/rsound.c"
#endif

/*============================================================
AUDIO
============================================================ */
#include "../audio/audio_driver.c"
#include "../audio/audio_upmix.c"
#include "../audio/audio_stretch.c"
#include "../audio/audio_speed_lpf.c"
#if defined(__PS3__) || defined (__PSL1GHT__)
#include "../audio/drivers/ps3_audio.c"
#elif defined(XENON)
#include "../audio/drivers/xenon360_audio.c"
#elif defined(GEKKO) && defined(HAVE_LIBOGC)
#include "../audio/drivers/gx_audio_libogc.c"
#elif defined(GEKKO)
#include "../audio/drivers/gekko_audio.c"
#elif defined(__wiiu__)
#include "../audio/drivers/wiiu_audio.c"
#elif defined(HAVE_RWEBAUDIO)
#include "../audio/drivers/rwebaudio.c"
#elif defined(PSP)
#include "../audio/drivers/psp_audio.c"
#elif defined(VITA)
#include "../audio/drivers/psp2_audio.c"
#elif defined(ORBIS)
#include "../audio/drivers/ps4_audio.c"
#elif defined(PS2)
#include "../audio/drivers/ps2_audio.c"
#elif defined(_3DS)
#include "../audio/drivers/ctr_csnd_audio.c"
#include "../audio/drivers/ctr_dsp_audio.c"
#endif

#ifdef HAVE_XAUDIO
#include "../audio/drivers/xaudio.c"
#endif

#ifdef HAVE_WDMKS
#include "../audio/drivers/wdmks.c"
#endif

#if defined(HAVE_SDL3)
#include "../input/drivers_joypad/sdl3_joypad.c"
#include "../input/drivers/sdl3_input.c"
#include "../gfx/drivers/sdl3_gfx.c"
#include "../gfx/common/sdl3_common.c"
#include "../gfx/display_servers/dispserv_sdl3.c"
#include "../audio/drivers/sdl3_audio.c"
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGLES)
#include "../gfx/drivers_context/sdl3_gl_ctx.c"
#endif
#if defined(HAVE_VULKAN)
#include "../gfx/drivers_context/sdl3_vk_ctx.c"
#endif
#elif defined(HAVE_SDL2)
#include "../audio/drivers/sdl2_audio.c"
#include "../input/drivers/sdl2_input.c"
#include "../input/drivers_joypad/sdl2_joypad.c"
#include "../gfx/drivers_context/sdl2_gl_ctx.c"
#elif defined(HAVE_SDL)
#include "../audio/drivers/sdl1_audio.c"
#include "../input/drivers/sdl1_input.c"
#include "../input/drivers_joypad/sdl1_joypad.c"
#include "../gfx/drivers_context/sdl1_gl_ctx.c"
#endif

#ifdef HAVE_DSOUND
#include "../audio/drivers/dsound.c"
#endif

#ifdef HAVE_WAVEOUT
#include "../audio/drivers/waveout.c"
#endif

#ifdef HAVE_WASAPI
#include "../audio/drivers/wasapi.c"
#endif

#ifdef HAVE_SL
#include "../audio/drivers/opensl.c"
#endif

#ifdef HAVE_AAUDIO
#include "../audio/drivers/aaudio.c"
#endif

#ifdef HAVE_PIPEWIRE
#include "../audio/drivers/pipewire.c"
#include "../audio/common/pipewire.c"
#endif

#ifdef HAVE_ALSA
#ifdef __QNX__
#include "../audio/drivers/alsa_qsa.c"
#else
#include "../audio/drivers/alsa.c"
#include "../audio/common/alsa.c"
#endif
#endif

#if defined(HAVE_TINYALSA) && !defined(HAVE_ALSA)
/* Both drivers are in this file; with HAVE_ALSA it came in above. */
#include "../audio/drivers/alsa.c"
#endif

#ifdef HAVE_PULSE
#include "../audio/drivers/pulse.c"
#endif

#ifdef HAVE_AL
#include "../audio/drivers/openal.c"
#endif

#ifdef HAVE_COREAUDIO
#include "../audio/drivers/coreaudio.c"
#endif

#if defined(HAVE_WASAPI) || ((_WIN32_WINNT >= 0x0600) && !defined(__WINRT__))
#include "../audio/common/mmdevice_common.c"
#endif

/*============================================================
MIDI
============================================================ */
#ifdef HAVE_WINMM
#include "../midi/drivers/winmm_midi.c"
#endif

#ifdef HAVE_COREMIDI
#include "../midi/drivers/coremidi.c"
#endif

#include "../midi/drivers/fmsynth_midi.c"

#if defined(HAVE_PIPEWIRE) && !defined(HAVE_HAKCHI) && !defined(HAVE_SEGAM) && !defined(DINGUX)
#include "../midi/drivers/pipewire_midi.c"
#endif

/*============================================================
DRIVERS
============================================================ */
#ifdef HAVE_MODELINE
#include "../gfx/modeline/modeline.c"
#include "../gfx/video_crt_switch.c"
#ifdef _WIN32
#include "../gfx/display_servers/win32_modeline_resync.c"
#include "../gfx/display_servers/win32_modeline_adl.c"
#include "../gfx/display_servers/win32_modeline_ati.c"
#include "../gfx/display_servers/win32_modeline_pstrip.c"
#endif
#endif
#include "../gfx/gfx_animation.c"
#include "../gfx/gfx_display.c"
#include "../gfx/gfx_instrument.c"
#include "../gfx/gfx_surface.c"
#include "../gfx/video_screen_images.c"
#include "../gfx/video_screen_shaders.c"
#include "../gfx/gfx_thumbnail.c"
#include "../gfx/gfx_thumbnail_match.c"
#include "../gfx/gfx_thumbnail_results.c"
#include "../gfx/gfx_media.c"
#include "../gfx/gfx_anim_preview.c"

/* rflac is used by the audio mixer (HAVE_RFLAC) and by the CHD FLAC
 * decoder in libchdr (HAVE_CHD). Include its implementation once, ahead
 * of both consumers, whenever either of them is present. */
#if defined(HAVE_RFLAC) || defined(HAVE_CHD)
#include "../libretro-common/formats/flac/rflac.c"
#endif

#ifdef HAVE_AUDIOMIXER
#include "../libretro-common/audio/audio_mixer.c"
#endif

#if defined(HAVE_RVORBIS)
#include "../libretro-common/formats/vorbis/rvorbis.c"
#endif

#if defined(HAVE_RMP3)
#include "../libretro-common/formats/mp3/rmp3.c"
#endif

/*============================================================
SCALERS
============================================================ */
#include "../libretro-common/gfx/scaler/scaler_filter.c"
#include "../libretro-common/gfx/scaler/pixconv.c"
#include "../libretro-common/gfx/scaler/scaler.c"
#include "../libretro-common/gfx/scaler/scaler_int.c"

/*============================================================
FILTERS
============================================================ */
#ifdef HAVE_FILTERS_BUILTIN
#ifdef HAVE_VIDEO_FILTER
#include "../gfx/video_filters/dedither.c"
#include "../gfx/video_filters/pixel_art_aa.c"
#include "../gfx/video_filters/2xsai.c"
#include "../gfx/video_filters/super2xsai.c"
#include "../gfx/video_filters/supereagle.c"
#include "../gfx/video_filters/2xbr.c"
#include "../gfx/video_filters/darken.c"
#include "../gfx/video_filters/epx.c"
#include "../gfx/video_filters/scale2x.c"
#include "../gfx/video_filters/blargg_ntsc_snes.c"
#include "../gfx/video_filters/lq2x.c"
#include "../gfx/video_filters/phosphor2x.c"
#include "../gfx/video_filters/normal2x.c"
#include "../gfx/video_filters/normal2x_width.c"
#include "../gfx/video_filters/normal2x_height.c"
#include "../gfx/video_filters/normal4x.c"
#include "../gfx/video_filters/scanline2x.c"
#include "../gfx/video_filters/grid2x.c"
#include "../gfx/video_filters/grid3x.c"
#include "../gfx/video_filters/gameboy3x.c"
#include "../gfx/video_filters/gameboy4x.c"
#include "../gfx/video_filters/dot_matrix_3x.c"
#include "../gfx/video_filters/dot_matrix_4x.c"
#include "../gfx/video_filters/upscale_1_5x.c"
#include "../gfx/video_filters/upscale_1_66x_fast.c"
#include "../gfx/video_filters/upscale_256x_320x240.c"
#include "../gfx/video_filters/picoscale_256x_320x240.c"
#include "../gfx/video_filters/upscale_240x160_320x240.c"
#include "../gfx/video_filters/upscale_mix_240x160_320x240.c"
#include "../gfx/video_filters/ntsc_crt.c"
#endif

#ifdef HAVE_DSP_FILTER
#include "../libretro-common/audio/dsp_filters/bitcrusher.c"
#include "../libretro-common/audio/dsp_filters/chorus.c"
#include "../libretro-common/audio/dsp_filters/crystalizer.c"
#include "../libretro-common/audio/dsp_filters/echo.c"
#include "../libretro-common/audio/dsp_filters/eq.c"
#include "../libretro-common/audio/dsp_filters/iir.c"
#include "../libretro-common/audio/dsp_filters/overdrive.c"
#include "../libretro-common/audio/dsp_filters/panning.c"
#include "../libretro-common/audio/dsp_filters/phaser.c"
#include "../libretro-common/audio/dsp_filters/reverb.c"
#include "../libretro-common/audio/dsp_filters/reverb_early.c"
#include "../libretro-common/audio/dsp_filters/tremolo.c"
#include "../libretro-common/audio/dsp_filters/vibrato.c"
#include "../libretro-common/audio/dsp_filters/wahwah.c"
#include "../libretro-common/audio/dsp_filters/wsolapitchtempo.c"
#endif
#endif

/*============================================================
DYNAMIC
============================================================ */
#include "../libretro-common/dynamic/dylib.c"
#ifdef HAVE_VIDEO_FILTER
#include "../gfx/video_filter.c"
#endif
#ifdef HAVE_DSP_FILTER
#include "../libretro-common/audio/dsp_filter.c"
#endif

/*============================================================
CORES
============================================================ */
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
#if !defined(HAVE_FILTERS_BUILTIN) || !defined(HAVE_DSP_FILTER)
/* The built-in equalizer already includes the FFT implementation. */
#include "../libretro-common/audio/dsp_filters/fft/fft.c"
#endif
#include "../gfx/gfx_music_visualizer.c"
#include "../gfx/gfx_music_player.c"
#include "../gfx/gfx_music_gpu.c"
#endif
#ifdef HAVE_FFMPEG_CORE
#include "../cores/libretro-ffmpeg/ffmpeg_core.c"
#endif

#ifdef HAVE_RDVDPLAYER
#include "../libretro-common/media/dvd_media.c"
#endif
#ifdef HAVE_MENU_DVD
#include "../gfx/gfx_dvd_player.c"
#endif
#ifdef HAVE_WEBMPLAYER
#include "../cores/libretro-media/media_core.c"
#endif

#if defined(HAVE_MPV)
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
#include "../cores/libretro-mpv/mpv-libretro.c"
#endif
#endif

#include "../cores/dynamic_dummy.c"

/*============================================================
FILE
============================================================ */
#include "../libretro-common/file/file_path.c"
#include "../libretro-common/file/file_path_io.c"
#include "../file_path_special.c"
#include "../libretro-common/lists/dir_list.c"
#include "../libretro-common/lists/retro_msort.c"
#include "../libretro-common/lists/string_list.c"
#include "../libretro-common/memory/mempool.c"
#include "../menu/menu_rows.c"
#include "../libretro-common/file/retro_dirent.c"
#include "../libretro-common/file/file_watch.c"
#include "../libretro-common/streams/file_stream.c"
#include "../libretro-common/streams/file_stream_transforms.c"
#include "../libretro-common/streams/interface_stream.c"
#include "../libretro-common/streams/memory_stream.c"
#include "../libretro-common/streams/network_stream.c"
#ifndef __WINRT__
#include "../libretro-common/vfs/vfs_implementation.c"
#endif
#include "../libretro-common/vfs/vfs_hybrid.c"

#ifdef HAVE_CDROM
#include "../libretro-common/cdrom/cdrom.c"
#include "../libretro-common/vfs/vfs_implementation_cdrom.c"
#include "../libretro-common/media/media_detect_cd.c"
#endif

#ifdef ANDROID
#include "../libretro-common/vfs/vfs_implementation_saf.c"
#endif

#include "../libretro-common/string/rstrtod.c"
#include "../libretro-common/string/stdstring.c"

/*============================================================
MESSAGE
============================================================ */
#include "../libretro-common/queues/message_queue.c"

/*============================================================
CONFIGURATION
============================================================ */
#ifndef GRIFFIN_SPLIT_FRONTEND
#include "../configuration.c"
#endif

/*============================================================
STATE MANAGER
============================================================ */
#ifdef HAVE_REWIND
#include "../state_manager.c"
#endif

/*============================================================
FRONTEND
============================================================ */

#include "../frontend/frontend_driver.c"
#include "../frontend/clipboard.c"
#include "../frontend/drivers/clipboard_desktop.c"

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../frontend/drivers/platform_win32.c"
#ifdef HAVE_NVDA
#include "../frontend/drivers/nvda_controller_win32.c"
#endif
#endif

#ifdef _XBOX
#include "../frontend/drivers/platform_xdk.c"
#endif

#if defined(GEKKO) && defined(HAVE_LIBOGC)
#include "../frontend/drivers/platform_gx_libogc.c"
#ifdef HW_RVL
#include "../frontend/drivers/platform_wii_libogc.c"
#endif
#elif defined(GEKKO)
#include "../frontend/drivers/platform_gekko.c"
#elif defined(__wiiu__)
#include "../frontend/drivers/platform_wiiu.c"
#elif defined(PS2)
#include "../frontend/drivers/platform_ps2.c"
#elif defined(__PS3__)
#include "../frontend/drivers/platform_ps3_paths.c"
#include "../frontend/drivers/platform_ps3.c"
#elif defined(ORBIS)
#include "../frontend/drivers/platform_orbis.c"
#elif defined(PSP) || defined(VITA)
#include "../frontend/drivers/platform_psp.c"
#elif defined(_3DS)
#include "../frontend/drivers/platform_ctr.c"
#elif defined(SWITCH)
#include "../frontend/drivers/platform_switch.c"
#elif defined(XENON)
#include "../frontend/drivers/platform_xenon.c"
#elif defined(__QNX__)
#include "../frontend/drivers/platform_qnx.c"
#elif defined(__linux__) || (defined(BSD) && !defined(__MACH__))
#include "../frontend/drivers/platform_unix.c"
#include "../frontend/drivers/gamemode_linux.c"
#if defined(ANDROID)
#include "../libretro-common/jni/rjni.c"
#endif
#elif defined(DJGPP)
#include "../frontend/drivers/platform_dos.c"
#endif

#if defined(DINGUX)
#include "../os/dingux/dingux_utils.c"
#endif

#include "../core_info.c"
#include "../core_backup.c"
#ifdef HAVE_CORE_SIGNATURES
/* Signatures verify with crypto/pk.c */
#ifndef HAVE_CRYPTO
#error "HAVE_CORE_SIGNATURES needs HAVE_CRYPTO"
#endif
#include "../core_signature.c"
#include "../core_signature_io.c"
#include "../core_trust_runtime.c"
#include "../core_install_check.c"
#ifdef HAVE_CORE_LOAD_CHECK
#include "../core_load_file.c"
#include "../core_load_check.c"
#endif
#endif
#include "../core_option_manager.c"

#if defined(HAVE_NETWORKING)
#include "../core_updater_list.c"
#endif

/*============================================================
UI
============================================================ */
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../ui/drivers/ui_win32.c"
#include "../ui/drivers/ui_win32_companion.c"
#endif

/*============================================================
GIT
============================================================ */

#ifdef HAVE_GIT_VERSION
#include "../version_git.c"
#endif

/*============================================================
RETROARCH
============================================================ */
#include "../retroarch.c"
#ifndef GRIFFIN_SPLIT_FRONTEND
#include "../runloop.c"
#endif
#include "../core_instance.c"
#ifdef HAVE_LINK
/* macOS CarbonCore declares crash; libco's amd64.c defines its own */
#define crash libco_crash
#include "../libretro-common/libco/libco.c"
#undef crash
#endif
#include "../core_session.c"
#ifdef HAVE_LINK
#include "../libretro-common/link/link_bus.c"
#include "../libretro-common/link/link_sched.c"
#include "../core_session_bus.c"
#endif
#include "../calendar_time.c"
#include "../nfc/nfc_reader.c"
#ifdef HAVE_NFC_LINUX
#include "../nfc/drivers/nfc_linux.c"
#endif
#ifdef HAVE_RUNAHEAD
#include "../runahead.c"
#endif
#include "../command.c"
#if defined(HAVE_MCP) && defined(HAVE_NETWORK_CMD) && defined(HAVE_COMMAND)
#include "../network/mcp_server.c"
#endif
#include "../ui/ui_companion_driver.c"
#ifdef HAVE_COMPANION_WIMP
#include "../ui/companion/companion_core.c"
#include "../ui/companion/companion_thumbs.c"
#include "../ui/companion/companion_dock.c"
#include "../ui/companion/companion_controls.c"
#include "../ui/companion/companion_displays.c"
#include "../ui/companion/companion_cheats.c"
#endif
#include "../libretro-common/queues/task_queue.c"

#include "../msg_hash.c"
#include "../intl/msg_hash_us.c"

/*============================================================
BLUETOOTH
============================================================ */
#ifdef HAVE_BLUETOOTH
#include "../bluetooth/bluetooth_driver.c"
#ifdef _WIN32
#include "../bluetooth/drivers/windows_bt.c"
#else
#include "../bluetooth/drivers/bluetoothctl.c"
#endif
#ifdef HAVE_DBUS
#include "../bluetooth/drivers/bluez.c"
#endif
#endif

/*============================================================
WIFI
============================================================ */
#ifdef HAVE_WIFI
#include "../network/wifi_driver.c"

#ifdef HAVE_LAKKA
#include "../network/drivers_wifi/connmanctl.c"
#endif

#include "../tasks/task_wifi.c"

#endif

/*============================================================
RECORDING
============================================================ */
#include "../record/record_driver.c"
#include "../record/record_gpu_reinit.c"
#include "../record/drivers/record_wav.c"
#include "../record/drivers/record_nvenc.c"
#include "../record/drivers/record_metal.c"
#include "../record/drivers/record_mediacodec.c"
#ifdef HAVE_RECORD_MEDIACODEC
#include "../record/record_audio_tap.c"
#include "../record/record_aac_probe.c"
#include "../record/record_mp4_audio_edit.c"
#include "../record/record_mediacodec.c"
#include "../record/record_mux_mediacodec.c"
#include "../record/record_mediacodec_file.c"
#include "../record/record_session_mediacodec.c"
#include "../record/record_dispatch_mediacodec.c"
#include "../record/record_gpu_dispatch_mediacodec.c"
#include "../record/record_android_capture.c"
#ifndef HAVE_PYROWAVE
#include "../record/record_gpu_queue.c"
#endif
#include "../record/record_audio_queue.c"
#endif
#ifdef HAVE_RECORD_METAL
#ifndef HAVE_PYROWAVE
#include "../record/record_gpu_queue.c"
#endif
#include "../record/record_audio_queue.c"
#include "../record/record_gpu_worker_vt.c"
#include "../record/record_avfoundation_worker.c"
#include "../record/record_avfoundation_session.c"
#include "../libretro-common/formats/h265/rh265_sps_crop.c"
#if defined(HAVE_NETWORKING) && defined(HAVE_RTMP) && defined(HAVE_RFLV)
#include "../record/record_stream_vt.c"
#include "../record/record_stream_output_vt.c"
#include "../record/record_vt_packet.c"
#include "../libretro-common/net/net_wake.c"
#endif
#endif
#ifdef HAVE_FFMPEG
#include "../record/drivers/record_ffmpeg.c"
#endif

#ifdef HAVE_PYROWAVE
#ifndef HAVE_NETWORKING
#error PyroWave streaming requires networking
#endif
#include "../libretro-common/formats/pyrowave/rpyrowave.c"
#include "../libretro-common/formats/pyrowave/rpyrowave_image.c"
#include "../libretro-common/formats/pyrowave/rpyrowave_gpu.c"
#include "../libretro-common/formats/pyrowave/rpyrowave_stream.c"
#include "../libretro-common/net/rpyrowave_socket.c"
#include "../record/record_gpu_queue.c"
#include "../record/record_pyrowave_core.c"
#include "../record/record_pyrowave_source.c"
#include "../record/record_pyrowave_source_d3d12.c"
#include "../record/record_pyrowave_source_d3d11.c"
#ifndef HAVE_RECORD_MEDIACODEC
#include "../record/record_audio_tap.c"
#endif
#include "../record/record_pyrowave_video_link.c"
#include "../record/drivers/record_pyrowave.c"
#include "../record/record_pyrowave_receiver.c"
#ifndef HAVE_MDNS
#define HAVE_MDNS 1
#endif
#include "../libretro-common/net/net_mdns.c"
#include "../libretro-common/net/net_mdns_socket.c"
#include "../record/record_pyrowave_lan.c"
#if (!defined(HAVE_OPENGLES) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE))) || defined(HAVE_OPENGLES3)
#include "../record/record_pyrowave_gl.c"
#ifdef HAVE_OPENGL_CORE
#include "../record/record_pyrowave_source_gl.c"
#endif
#endif
#ifdef HAVE_VULKAN
#include "../record/record_pyrowave_vulkan.c"
#include "../record/record_pyrowave_source_vulkan.c"
#endif
#ifdef HAVE_D3D12
#include "../record/record_pyrowave_d3d12.c"
#endif
#ifdef HAVE_D3D11
#include "../record/record_pyrowave_d3d11.c"
#endif
#ifdef HAVE_METAL
#include "../record/record_pyrowave_metal.c"
#include "../record/record_pyrowave_metal_runtime.c"
#endif
#endif

/*============================================================
THREAD
============================================================ */
#if defined(HAVE_THREADS)

#if defined(XENON)
#include "../thread/xenon_sdl_threads.c"
#endif

#include "../libretro-common/rthreads/rthreads.c"
#include "../libretro-common/rthreads/tpool.c"
#include "../gfx/video_thread_wrapper.c"
#include "../gfx/video_thread_hw.c"
#include "../audio/audio_thread_wrapper.c"
#include "../frontend/thread_elevation.c"
#if defined(__linux__) || defined(__FreeBSD__) \
   || defined(__OpenBSD__) || defined(__NetBSD__)
#include "../gfx/common/dbus_runtime.c"
#include "../gfx/common/dbus_common.c"
#include "../gfx/common/mutter_displayconfig.c"
#include "../frontend/thread_elevation/rtkit.c"
#include "../frontend/thread_elevation/eevdf.c"
#endif
#elif defined(GRIFFIN_NEEDS_RTHREADS)
#include "../libretro-common/rthreads/rthreads.c"
#endif

/* needed for playlists, netplay lobbies and achievements */
#include "../libretro-common/formats/json/rjson.c"

/*============================================================
NETPLAY
============================================================ */
#ifdef HAVE_NETWORKING
#include "../network/natt_desc.c"
#include "../network/natt.c"
#ifndef GRIFFIN_SPLIT_FRONTEND
#include "../network/netplay/netplay_frontend.c"
#endif
#include "../network/netplay/netplay_link.c"
#include "../libretro-common/link/link_net.c"
#include "../network/netplay/netplay_room_parse.c"
#include "../libretro-common/net/net_compat.c"
#include "../libretro-common/net/net_socket.c"
#include "../libretro-common/net/net_resolve.c"
#include "../libretro-common/net/net_http.c"
#ifdef HAVE_RTMP
#include "../libretro-common/net/net_rtmp.c"
#endif
#ifdef HAVE_IFINFO
#include "../libretro-common/net/net_ifinfo.c"
#endif
#include "../tasks/task_http.c"
#include "../tasks/task_netplay_lan_scan.c"
#include "../tasks/task_netplay_nat_traversal.c"
#ifdef HAVE_BLUETOOTH
#include "../tasks/task_bluetooth.c"
#endif
#include "../tasks/task_netplay_find_content.c"
#include "../tasks/task_pl_thumbnail_download.c"
#endif

/*============================================================
DATA RUNLOOP
============================================================ */
#include "../tasks/task_powerstate.c"
#include "../tasks/task_content.c"
#ifdef HAVE_CDROM
#include "../tasks/task_content_disc.c"
#endif
#ifdef HAVE_PATCH
#include "../tasks/patch_stream.c"
#include "../tasks/task_patch.c"
#ifdef HAVE_XDELTA
/* The VCDIFF decoder defines no macros of its own, so the unity build
 * needs no cleanup after it - xdelta3 leaked adler32, Q, W and Z into
 * every translation unit that followed. */
#include "../libretro-common/encodings/encoding_vcdiff.c"
#endif
#endif
#include "../save.c"
#include "../tasks/task_save.c"
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
#include "../tasks/task_keychain.c"
#endif
#include "../tasks/task_movie.c"
#include "../tasks/task_content_prefetch.c"
#include "../tasks/task_image.c"
#include "../tasks/task_file_transfer.c"
#include "../tasks/task_nbio_slice.c"
#include "../tasks/task_playlist_manager.c"
#include "../tasks/task_pl_thumbnail_match.c"
#include "../tasks/task_core_backup.c"
#ifdef HAVE_TRANSLATE
#include "../tasks/task_translation.c"
#endif
#ifdef HAVE_COMPRESSION
#include "../tasks/task_decompress_manifest.c"
#include "../tasks/task_decompress.c"
#endif
#include "../tasks/task_database.c"
#ifdef HAVE_LIBRETRODB
#include "../tasks/task_database_cue.c"
#include "../libretro-common/formats/xdvdfs/xdvdfs.c"
#include "../libretro-common/formats/zar/zar.c"
#include "../libretro-common/formats/wux/wux.c"
#include "../libretro-common/formats/zip/rzip_archive.c"
#endif
#if defined(HAVE_LIBRETRODB) || defined(HAVE_CHEEVOS)
#include "../libretro-common/formats/ciso/ciso.c"
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_MENU)
#include "../tasks/task_core_updater.c"
#endif

/*============================================================
SCREENSHOTS
============================================================ */
#ifdef HAVE_SCREENSHOTS
#include "../tasks/task_screenshot.c"
#endif

/*============================================================
PLAYLISTS
============================================================ */
#include "../playlist.c"

/*============================================================
MENU
============================================================ */
#ifdef HAVE_GFX_WIDGETS
#include "../gfx/gfx_widgets.c"
#ifdef HAVE_SCREENSHOTS
#include "../gfx/widgets/gfx_widget_screenshot.c"
#endif
#include "../gfx/widgets/gfx_widget_volume.c"
#include "../gfx/widgets/gfx_widget_camera_pip.c"
#include "../gfx/widgets/gfx_widget_generic_message.c"
#include "../gfx/widgets/gfx_widget_libretro_message.c"
#include "../gfx/widgets/gfx_widget_progress_message.c"
#ifdef HAVE_CHEEVOS
#include "../gfx/widgets/gfx_widget_achievement_popup.c"
#include "../gfx/widgets/gfx_widget_leaderboard_display.c"
#endif
#include "../gfx/widgets/gfx_widget_load_content_animation.c"
#endif

#ifdef HAVE_MENU
#include "../menu/menu_str.c"
#ifndef GRIFFIN_SPLIT_MENU
#include "../menu/menu_driver.c"
#endif
#include "../menu/menu_timedate.c"
#include "../libretro-common/formats/subtitle/rsubtitle_vtt.c"
#include "../libretro-common/formats/subtitle/rsubtitle_ass.c"
#include "../libretro-common/formats/subtitle/rsubtitle_srt.c"
#include "../tasks/task_subtitle.c"
#include "../gfx/gfx_media_subtitle.c"
#include "../menu/menu_media_controls.c"
#include "../menu/menu_media_browser.c"
#ifndef GRIFFIN_SPLIT_MENU
#include "../menu/menu_setting.c"
#endif
#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
#include "../menu/menu_screensaver.c"
#endif

#include "../menu/cbs/menu_cbs_ok.c"
#include "../menu/cbs/menu_cbs_cancel.c"
#include "../menu/cbs/menu_cbs_select.c"
#include "../menu/cbs/menu_cbs_start.c"
#include "../menu/cbs/menu_cbs_drag.c"
#include "../menu/cbs/menu_cbs_drop.c"
#include "../menu/cbs/menu_cbs_info.c"
#include "../menu/cbs/menu_cbs_left.c"
#include "../menu/cbs/menu_cbs_right.c"
#include "../menu/cbs/menu_cbs_title.c"
#include "../menu/cbs/menu_cbs_deferred_push.c"
#include "../menu/cbs/menu_cbs_scan.c"
#include "../menu/cbs/menu_cbs_get_value.c"
#include "../menu/cbs/menu_cbs_label.c"
#include "../menu/cbs/menu_cbs_sublabel.c"
#ifndef GRIFFIN_SPLIT_MENU
#include "../menu/menu_displaylist.c"
#endif
#include "../menu/menu_dirwalk.c"
#include "../menu/menu_contentless_cores.c"
#ifdef HAVE_LIBRETRODB
#include "../menu/menu_explore.c"
#include "../tasks/task_menu_explore.c"
#include "../tasks/task_database_info.c"
#endif
#endif

#if defined(HAVE_RGUI) || (defined(HAVE_PIX16) && defined(HAVE_LANGEXTRA))
#include "../menu/drivers/rgui_bitmapfont.c"
#endif
#if defined(HAVE_RGUI) && !defined(GRIFFIN_SPLIT_MENU)
#include "../menu/drivers/rgui.c"
#endif

#if defined(HAVE_XMB) && !defined(GRIFFIN_SPLIT_MENU)
#include "../menu/drivers/xmb.c"
#endif

#ifdef HAVE_PIX16
#include "../menu/drivers/pix16.c"
#endif

#if defined(HAVE_OZONE) && !defined(GRIFFIN_SPLIT_MENU)
#include "../menu/drivers/ozone.c"
#endif

#ifdef HAVE_MATERIALUI
#include "../menu/drivers/materialui.c"
#endif

#if defined(HAVE_NETWORKING)
#include "../libretro-common/net/net_http_parse.c"
#endif

/*============================================================
DEPENDENCIES
============================================================ */
#ifdef HAVE_CHD
#ifdef HAVE_RCHD
/* The built-in reader, and the codecs it calls directly. Huffman is not
 * optional: a version 5 map is Huffman-coded, so it is needed to open
 * an image at all. libchdr's own huffman is a different interface and
 * does not serve -- it exports huffman_*, this wants rhuff_*.
 *
 * Every codec rchd can call is already in this unit -- deflate and crc32
 * always, rflac whenever HAVE_CHD is, rzstd with HAVE_RZSTD, r7z_lzma
 * just below -- so the codecs are switched on here rather than in each
 * console Makefile, which then needs only HAVE_CHD and HAVE_RCHD. */
#ifndef HAVE_RCHD_DEFLATE
#define HAVE_RCHD_DEFLATE 1
#endif
#ifndef HAVE_RCHD_LZMA
#define HAVE_RCHD_LZMA 1
#endif
#ifndef HAVE_RCHD_FLAC
#define HAVE_RCHD_FLAC 1
#endif
#if defined(HAVE_RZSTD) && !defined(HAVE_RCHD_ZSTD)
#define HAVE_RCHD_ZSTD 1
#endif
#include "../libretro-common/encodings/encoding_huffman.c"
#include "../libretro-common/formats/chd/rchd.c"
/* rchd's LZMA codec, built here whether or not the 7z backend is. */
#define GRIFFIN_HAVE_R7Z_LZMA 1
#include "../libretro-common/formats/7z/r7z_lzma.c"
#else
#include "../libretro-common/formats/libchdr/libchdr_zlib.c"
#include "../libretro-common/formats/libchdr/libchdr_bitstream.c"
#include "../libretro-common/formats/libchdr/libchdr_cdrom.c"
#include "../libretro-common/formats/libchdr/libchdr_chd.c"
#include "../libretro-common/formats/libchdr/libchdr_huffman.c"

#if defined(HAVE_FLAC) || defined(HAVE_RFLAC)
#include "../libretro-common/formats/libchdr/libchdr_flac.c"
#include "../libretro-common/formats/libchdr/libchdr_flac_codec.c"
#endif

/* CHD decodes LZMA through r7z_lzma, which no longer has anything to
 * do with whether the 7z archive backend is built. */
#include "../libretro-common/formats/libchdr/libchdr_lzma.c"
#define GRIFFIN_HAVE_R7Z_LZMA 1
#include "../libretro-common/formats/7z/r7z_lzma.c"

#ifdef HAVE_RZSTD
#include "../libretro-common/formats/libchdr/libchdr_zstd.c"
#endif
#endif  /* !HAVE_RCHD */

#include "../libretro-common/streams/chd_stream.c"
#endif

#ifdef HAVE_7ZIP
#ifndef GRIFFIN_HAVE_R7Z_LZMA
#include "../libretro-common/formats/7z/r7z_lzma.c"
#define GRIFFIN_HAVE_R7Z_LZMA 1
#endif
#include "../libretro-common/formats/7z/r7z_archive.c"
#include "../libretro-common/formats/7z/r7z_lzma_stream.c"
#include "../libretro-common/formats/7z/r7z_lzma2.c"
#include "../libretro-common/formats/7z/r7z_bcj2.c"
#include "../libretro-common/formats/7z/r7z_filters.c"
#ifndef HAVE_RRAR
#include "../libretro-common/formats/rar/rrar_ppmd7.c"
#endif
#endif


#ifdef WANT_LIBFAT
#include "../deps/libfat/cache.c"
#include "../deps/libfat/directory.c"
#include "../deps/libfat/disc.c"
#include "../deps/libfat/fatdir.c"
#include "../deps/libfat/fatfile.c"
#include "../deps/libfat/file_allocation_table.c"
#include "../deps/libfat/filetime.c"
#include "../deps/libfat/libfat.c"
#include "../deps/libfat/lock.c"
#include "../deps/libfat/partition.c"
#endif

#ifdef WANT_IOSUHAX
#include "../os/wiiu/fs/iosuhax.c"
#endif

/*============================================================
XML
============================================================ */
#include "../libretro-common/formats/xml/rxml.c"
#include "../libretro-common/formats/logiqx_dat/logiqx_dat.c"

/*============================================================
 AUDIO UTILS
============================================================ */
#include "../libretro-common/audio/conversion/s16_to_float.c"
#include "../libretro-common/audio/conversion/float_to_s16.c"
#include "../libretro-common/audio/conversion/float_to_s32.c"
#include "../libretro-common/audio/conversion/stereo_to_mono_float.c"
#include "../libretro-common/audio/conversion/mono_to_stereo_float.c"
#ifdef HAVE_AUDIOMIXER
#include "../libretro-common/audio/audio_mix.c"
#endif

/*============================================================
 LIBRETRODB
============================================================ */
#ifdef HAVE_LIBRETRODB
#include "../libretro-db/bintree.c"
#include "../libretro-db/libretrodb.c"
#include "../libretro-db/rmsgpack.c"
#include "../libretro-db/rmsgpack_dom.c"
#include "../libretro-db/query.c"
#include "../database_info.c"
#endif

/*============================================================
HTTP SERVER
============================================================ */
#if defined(HAVE_DISCORD)
#include "../network/discord.c"
#endif

/*============================================================
SSL
============================================================ */
#if defined(HAVE_SSL)
#if defined(HAVE_RETROSSL)
#include "../libretro-common/net/net_socket_ssl_retro.c"
#include "../network/tls_log.c"
#elif defined(HAVE_BEARSSL)
/* a system BearSSL, linked; only the socket layer over it is here */
#include "../libretro-common/net/net_socket_ssl_bear.c"
#elif defined(HAVE_NETWORKING)
/* a system mbedTLS, linked; only the socket layer over it is here */
#include "../libretro-common/net/net_socket_ssl_mbed.c"
#include "../network/tls_log.c"
#endif
#endif

/*============================================================
PLAYLIST NAME SANITIZATION
============================================================ */
#include "../libretro-common/playlists/label_sanitization.c"

/*============================================================
MANUAL CONTENT SCAN
============================================================ */
#include "../manual_content_scan.c"

/*============================================================
DISK CONTROL INTERFACE
============================================================ */
#include "../disk_control_interface.c"

/*============================================================
MISC FILE FORMATS
============================================================ */
#include "../libretro-common/formats/m3u/rm3u.c"

/*============================================================
TIME
============================================================ */
#include "../libretro-common/time/rtime.c"

/*============================================================
ANDROID PLAY FEATURE DELIVERY
============================================================ */
#if defined(ANDROID)
#include "../os/android/play_feature_delivery.c"
#endif


/*============================================================
FFMPEG
============================================================ */

/*============================================================
STEAM INTEGRATION USING MIST
============================================================ */
#ifdef HAVE_MIST
#include "../steam/steam.c"
#include "../tasks/task_steam.c"
#endif

#ifdef HAVE_PRESENCE
#include "../network/presence.c"
#endif

/*============================================================
CLOUD SYNC
============================================================ */
#ifdef HAVE_CLOUDSYNC
#include "../tasks/task_cloudsync.c"
#include "../tasks/task_cloudsync_path.c"
#include "../network/cloud_sync_driver.c"
#include "../network/cloud_sync/webdav.c"
#ifdef HAVE_SSL
#include "../network/cloud_sync/google_drive.c"
#endif
#ifdef HAVE_SMBCLIENT
#include "../network/cloud_sync/smb.c"
#endif
#ifdef HAVE_NFSCLIENT
#include "../network/cloud_sync/nfs.c"
#endif
#ifdef HAVE_S3
/* SigV4 signs with crypto/kdf.c's SHA-256 and HMAC */
#ifndef HAVE_CRYPTO
#error "HAVE_S3 needs HAVE_CRYPTO"
#endif
#include "../network/cloud_sync/s3.c"
#endif
#endif

/*============================================================
GAME AI
============================================================ */
#if defined(HAVE_GAME_AI)
#include "../ai/game_ai.c"
#endif

/*============================================================
SMB CLIENT
============================================================ */
#ifdef HAVE_SMBCLIENT
#ifdef HAVE_RETROSMB
#include "../libretro-common/net/net_smb2.c"
#include "../libretro-common/net/net_krb5.c"
#endif
#include "../libretro-common/vfs/vfs_implementation_smb.c"
#endif
#ifdef HAVE_NFSCLIENT
#include "../libretro-common/net/net_nfs3.c"
#include "../libretro-common/vfs/vfs_implementation_nfs.c"
#endif
/* Always: statically linked cores read ahead through it too */
#include "../libretro-common/vfs/vfs_prefetch.c"

#if defined(_WIN32) && !defined(__WINRT__)
#if defined(HAVE_VULKAN) || defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGLES)
#include "../gfx/common/win_dxgi_present.c"
#endif
#ifdef HAVE_VULKAN
#include "../gfx/common/win_vulkan_dxgi.c"
#endif
#endif
