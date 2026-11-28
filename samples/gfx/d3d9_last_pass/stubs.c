/* What gfx/drivers/d3d9hlsl.c and d3d9cg.c link against beyond the
 * preset setup under test. A STUB is not reached there, so it is an
 * empty stand-in, declared without the headers as only the name has to
 * resolve. */

#include <stdint.h>

#define STUB(name) void name(void); void name(void) { }

STUB(RARCH_ERR)
STUB(RARCH_LOG)
STUB(RARCH_WARN)
STUB(RARCH_DBG)
STUB(config_get_ptr)
STUB(cpu_features_get_time_usec)
STUB(cpu_features_get_perf_counter)
STUB(cpu_features_perf_to_usec)
STUB(disp_get_ptr)
STUB(d3d9_create)
STUB(d3d9_create_device)
STUB(d3d9_deinitialize_symbols)
STUB(d3d9_initialize_symbols)
STUB(d3d9_load_texture_compressed)
STUB(d3d9_make_d3dpp)
STUB(d3d9_present_init)
STUB(d3d9_last_present_time)
STUB(d3d9_reset)
STUB(d3d9_supports_texture_format)
STUB(d3d_compile)
STUB(d3d_compile_from_file)
STUB(d3d_translate_filter)
STUB(filestream_close)
STUB(filestream_get_size)
STUB(filestream_open)
STUB(filestream_read)
STUB(fill_pathname_join)
STUB(font_driver_render_msg)
STUB(font_driver_resolve_params)
STUB(font_renderer_create_default)
STUB(font_renderer_get_message_width)
STUB(gfx_display_effect_coords)
STUB(gfx_display_ribbon_data)
STUB(image_texture_free)
STUB(image_texture_load)
STUB(input_driver_video_window)
STUB(menu_driver_frame)
STUB(menu_driver_init)
STUB(path_basedir)
STUB(retro_eventcount_cancel_wait)
STUB(retro_eventcount_commit_wait)
STUB(retro_eventcount_free)
STUB(retro_eventcount_init)
STUB(retro_eventcount_notify)
STUB(retro_eventcount_prepare_wait)
STUB(utf8_walk)
STUB(video_driver_cached_frame_invalidate)
STUB(video_driver_cached_frame_retire)
STUB(video_driver_get_hw_context)
STUB(video_driver_modify_disp_flags)
STUB(video_driver_set_gpu_api_version_string)
STUB(video_driver_set_output_dims)
STUB(video_driver_update_title)
STUB(video_driver_update_viewport)
STUB(video_thread_texture_handle)
STUB(video_views_first_drawn)
STUB(video_views_fit_frame)
STUB(video_views_visible)
STUB(win32_check_window)
STUB(win32_destroy_window)
STUB(win32_dwm_last_vblank_time)
STUB(win32_get_window)
STUB(win32_has_focus)
STUB(win32_monitor_from_window)
STUB(win32_monitor_info)
STUB(win32_monitor_init)
STUB(win32_set_video_mode)
STUB(win32_show_cursor)
STUB(win32_suspend_screensaver)
STUB(win32_window_init)
STUB(win32_window_keep)
STUB(win32_window_proc)
STUB(win32_window_proc_setup)
STUB(win32_window_remake)
STUB(win32_window_reset)
STUB(win32_window_tag)
STUB(win32_window_was_taken)

unsigned g_win32_resize_width;
unsigned g_win32_resize_height;

/* core_instance.c's callees, doing what the real ones do on Windows:
 * the thread id as rthreads.c reads it, and the runloop state that
 * holds instance 0. */
unsigned long __stdcall GetCurrentThreadId(void);
uintptr_t sthread_get_current_thread_id(void);
uintptr_t sthread_get_current_thread_id(void) { return GetCurrentThreadId(); }
void *runloop_state_get_ptr(void);
void *runloop_state_get_ptr(void) { static char st[1 << 16]; return st; }

#ifdef D3D9_LAST_PASS_CG
/* The Cg runtime: direct calls, and the D3D9 runtime's import pointers. */
STUB(cgCreateContext)
STUB(cgCreateProgram)
STUB(cgCreateProgramFromFile)
STUB(cgDestroyContext)
STUB(cgDestroyProgram)
STUB(cgGetError)
STUB(cgGetErrorString)
STUB(cgGetFirstParameter)
STUB(cgGetFirstStructParameter)
STUB(cgGetLastListing)
STUB(cgGetNamedParameter)
STUB(cgGetNextParameter)
STUB(cgGetParameterDirection)
STUB(cgGetParameterName)
STUB(cgGetParameterResourceIndex)
STUB(cgGetParameterSemantic)
STUB(cgGetParameterType)
STUB(cgGetParameterVariability)
STUB(cgGetProfileString)
STUB(cgSetMatrixParameterfr)
STUB(cgSetParameter1f)
STUB(cgSetParameter2fv)
STUB(cgSetParameterValuefr)
STUB(cgUpdateProgramParameters)

#define IMP_STUB(name) STUB(stub_##name) void *__imp_##name = (void*)stub_##name;
IMP_STUB(cgD3D9BindProgram)
IMP_STUB(cgD3D9GetLatestPixelProfile)
IMP_STUB(cgD3D9GetLatestVertexProfile)
IMP_STUB(cgD3D9GetOptimalOptions)
IMP_STUB(cgD3D9GetVertexDeclaration)
IMP_STUB(cgD3D9LoadProgram)
IMP_STUB(cgD3D9SetDevice)
IMP_STUB(cgD3D9SetUniform)
IMP_STUB(cgD3D9SetUniformMatrix)
IMP_STUB(cgD3D9UnloadAllPrograms)
#endif
