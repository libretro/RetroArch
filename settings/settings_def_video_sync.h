/* Single-source definitions: video synchronization group.
 *
 * One row per setting, consumed by multi-include expansion.  Each
 * consumer defines S_BOOL / S_UINT / S_INT (fixed arity per kind,
 * strict C89, no variadics) and includes this file:
 *
 *   S_BOOL(field, TOKEN, config_name_string,
 *          default, sd_flags, desc_flags, cmd,
 *          us_display_string, us_sublabel_string)
 *   S_UINT / S_INT additionally carry min, max, step, offset_by,
 *          ok_handler, repr_handler before the two strings.
 *
 * The descriptor argument span matches SDESC_<kind>_ROW exactly.
 * Row order is authoritative for menu display order.  h2json.py
 * parses these rows when building the Crowdin source upload.
 * video_scanline_sync stays outside this file: upstream carries no
 * label-table row for it, so migrating it would change behavior. */

/* Rows marked _H reserve a MENU_ENUM_LABEL_HELP_ enum member;
 * outside the enum pass they behave exactly like the base row. */
#ifndef SETTINGS_DEF_ENUM_PASS
#ifndef S_UINT_H
#define S_UINT_H S_UINT
#endif
#ifndef S_BOOL_H
#define S_BOOL_H S_BOOL
#endif
#endif

S_BOOL(video_vsync, VIDEO_VSYNC,
      "video_vsync",
      DEFAULT_VSYNC, SD_FLAG_CMD_APPLY_AUTO, SDESC_FLG_REFRESH, CMD_EVENT_VIDEO_SET_BLOCKING_STATE,
      "Vertical Sync (VSync)",
      "Synchronize the output video of the graphics card to the refresh rate of the screen. Recommended.")
S_UINT(video_swap_interval, VIDEO_SWAP_INTERVAL,
      "video_swap_interval",
      DEFAULT_SWAP_INTERVAL, SD_FLAG_CMD_APPLY_AUTO | SD_FLAG_LAKKA_ADVANCED, SDESC_RANGE_MINMAX, CMD_EVENT_REINIT, 0, MAXIMUM_SWAP_INTERVAL, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_swap_interval,
      "VSync Swap Interval",
      "Use a custom swap interval for VSync. Effectively reduces monitor refresh rate by the specified factor. 'Auto' sets factor based on core-reported frame rate, providing improved frame pacing when running e.g. 30 fps content on a 60 Hz display or 60 fps content on a 120 Hz display.")
S_UINT_H(video_shader_subframes, VIDEO_SHADER_SUBFRAMES,
      "video_shader_subframes",
      DEFAULT_SHADER_SUBFRAMES, SD_FLAG_CMD_APPLY_AUTO | SD_FLAG_LAKKA_ADVANCED, SDESC_RANGE_MINMAX, CMD_EVENT_REINIT, 1, 16, 1, 1, setting_action_ok_uint, setting_get_string_representation_shader_subframes,
      "Shader Sub-frames",
      "WARNING: Rapid flickering may cause image persistence on some displays. Use at your own risk // Simulates a basic rolling scanline over multiple sub-frames by dividing the screen up vertically and rendering each part of the screen according to how many sub-frames there are.")
S_BOOL_H(video_scan_subframes, VIDEO_SCAN_SUBFRAMES,
      "video_scan_subframes",
      DEFAULT_SCAN_SUBFRAMES, SD_FLAG_CMD_APPLY_AUTO, SDESC_FLG_REFRESH, CMD_EVENT_REINIT,
      "Rolling scanline simulation",
      "WARNING: Rapid flickering may cause image persistence on some displays. Use at your own risk // Simulates a basic rolling scanline over multiple sub-frames by dividing the screen up vertically and rendering each part of the screen according to how many sub-frames there are.")
S_UINT_H(video_max_swapchain_images, VIDEO_MAX_SWAPCHAIN_IMAGES,
      "video_max_swapchain_images",
      DEFAULT_MAX_SWAPCHAIN_IMAGES, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_REINIT, MINIMUM_MAX_SWAPCHAIN_IMAGES, MAXIMUM_MAX_SWAPCHAIN_IMAGES, 1, MINIMUM_MAX_SWAPCHAIN_IMAGES, setting_action_ok_uint, NULL,
      "Max Swapchain Images",
      "Tells the video driver to explicitly use a specified buffering mode.")
S_BOOL(video_waitable_swapchains, VIDEO_WAITABLE_SWAPCHAINS,
      "video_waitable_swapchains",
      DEFAULT_WAITABLE_SWAPCHAINS, SD_FLAG_CMD_APPLY_AUTO, SDESC_FLG_REFRESH, CMD_EVENT_REINIT,
      "Waitable Swapchains",
      "Hard-synchronize the CPU and GPU. Reduces latency at the cost of performance.")
S_BOOL(video_d3d9ex_present, VIDEO_D3D9EX_PRESENT,
      "video_d3d9ex_present",
      DEFAULT_VIDEO_D3D9EX_PRESENT, SD_FLAG_CMD_APPLY_AUTO, SDESC_FLG_REFRESH, CMD_EVENT_REINIT,
      "Direct3D 9Ex Presentation",
      "With the Direct3D 9 drivers on Windows Vista and later, present as Direct3D 11 does: a window through the flip model, and with Waitable Swapchains and Max Frame Latency honoured when V-Sync is on. Changes frame pacing. Off: presented as before.")
S_BOOL(video_threaded_present_repeat, VIDEO_THREADED_PRESENT_REPEAT,
      "video_threaded_present_repeat",
      DEFAULT_VIDEO_THREADED_PRESENT_REPEAT, SD_FLAG_NONE, SDESC_FLG_REFRESH, CMD_EVENT_NONE,
      "Threaded Video Frame Repeat",
      "With Threaded Video, keep presenting the last frame at the display's refresh rate while the core falls behind, instead of leaving the previous present on screen. Keeps Black Frame Insertion and refresh-rate shader effects steady through core stutter. Applies where the video driver can repeat a frame; not applied with shader sub-frames.")
S_BOOL(video_threaded_display_pacing, VIDEO_THREADED_DISPLAY_PACING,
      "video_threaded_display_pacing",
      DEFAULT_VIDEO_THREADED_DISPLAY_PACING, SD_FLAG_NONE, SDESC_FLG_REFRESH, CMD_EVENT_NONE,
      "Threaded Video Display Pacing",
      "With Threaded Video, start each core frame as late as the next display refresh allows, from measured core and render times, instead of on a fixed timer. Lowers latency to what Frame Delay reaches on unthreaded video, and a frame that runs long is repeated rather than missed. With Driver Pacing in effect, the driver releases each frame, and the hold only keeps it on the display's refresh. Off: the timer paces, as before.")
S_BOOL(video_threaded_pacing_vblank, VIDEO_THREADED_PACING_VBLANK,
      "video_threaded_pacing_vblank",
      DEFAULT_VIDEO_THREADED_PACING_VBLANK, SD_FLAG_NONE, 0, CMD_EVENT_NONE,
      "Display Pacing On VBlank Events",
      "With Threaded Video Display Pacing, V-Sync off and fullscreen, release each core frame on the display's own vblank events instead of a timer. Applies where the display server has those events (Windows, KMS, X11, Wayland) and the video driver's present tears rather than waits (Direct3D 11/12, Vulkan; OpenGL through DXGI, on KMS, or past the compositor); the timer paces elsewhere, and wherever the events stop or keep no fixed rate. The tear line then stays at one height. Off: the timer, as before.")
S_BOOL(video_present_timing_from_display, VIDEO_PRESENT_TIMING_FROM_DISPLAY,
      "video_present_timing_from_display",
      DEFAULT_VIDEO_PRESENT_TIMING_FROM_DISPLAY, SD_FLAG_NONE, 0, CMD_EVENT_NONE,
      "Pace Repeats From The Display",
      "Time repeated frames from when the display says a present actually reached it, rather than from the frontend's own clock. Applies where the video driver can report it; the clock is used everywhere else, and wherever the report goes stale. Turn off to always use the clock.")
S_BOOL(video_skip_dupe_frames, VIDEO_SKIP_DUPE_FRAMES,
      "video_skip_dupe_frames",
      DEFAULT_VIDEO_SKIP_DUPE_FRAMES, SD_FLAG_NONE, 0, CMD_EVENT_NONE,
      "Skip Duplicate Frames",
      "Do not present a frame the core marks as a repeat of the previous one, so the display receives the content's own frame rate: 30 fps content arrives at 30 Hz. For frame generation and interpolation tools that work on presented frames. While repeats are skipped, audio sync, Scanline Sync or the frontend's timer paces the content instead of VSync. Needs Frame Duping in the core. Not applied with the menu open, fast-forward, Black Frame Insertion, shader sub-frames or Threaded Video Frame Repeat.")
S_BOOL(video_skip_late_frames, VIDEO_SKIP_LATE_FRAMES,
      "video_skip_late_frames",
      DEFAULT_VIDEO_SKIP_LATE_FRAMES, SD_FLAG_CMD_APPLY_AUTO, SDESC_FLG_REFRESH, CMD_EVENT_REINIT,
      "Skip Late Frames",
      "With V-Sync, and the Vulkan driver or OpenGL on Wayland, wait for the display for about one refresh at most, and skip the frame when it is late, instead of holding the core. Keeps the audio from breaking up when a desktop compositor stalls, at the cost of a frame not shown. Off: wait for as long as it takes.")
S_INT(video_max_frame_latency, VIDEO_MAX_FRAME_LATENCY,
      "video_max_frame_latency",
      DEFAULT_MAX_FRAME_LATENCY, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_REINIT, -1, MAXIMUM_MAX_FRAME_LATENCY, 1, -1, setting_action_ok_uint, NULL,
      "Max Frame Latency",
      "Tells the video driver to explicitly use a specified buffering mode.")
S_BOOL(video_hard_sync, VIDEO_HARD_SYNC,
      "video_hard_sync",
      DEFAULT_HARD_SYNC, SD_FLAG_NONE, SDESC_FLG_REFRESH, CMD_EVENT_NONE,
      "Hard GPU Sync",
      "Hard-synchronize the CPU and GPU. Reduces latency at the cost of performance.")
S_UINT_H(video_hard_sync_frames, VIDEO_HARD_SYNC_FRAMES,
      "video_hard_sync_frames",
      DEFAULT_HARD_SYNC_FRAMES, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_NONE, MINIMUM_HARD_SYNC_FRAMES, MAXIMUM_HARD_SYNC_FRAMES, 1, 0, setting_action_ok_uint, NULL,
      "Hard GPU Sync Frames",
      "Set how many frames the CPU can run ahead of the GPU when using 'Hard GPU Sync'.")
S_BOOL(video_scanline_sync, VIDEO_SCANLINE_SYNC,
      "video_scanline_sync",
      DEFAULT_SCANLINE_SYNC, SD_FLAG_CMD_APPLY_AUTO, SDESC_FLG_REFRESH, CMD_EVENT_VIDEO_SET_BLOCKING_STATE,
      "Scanline Sync",
      "Synchronize video presentation to scanline position prediction based on core time. Requirements: VSync off, Frame Delay off, display Hz near 1x core FPS and GPU at max clocks.")
S_UINT(video_scanline_sync_offset, VIDEO_SCANLINE_SYNC_OFFSET,
      "video_scanline_sync_offset",
      DEFAULT_SCANLINE_SYNC_OFFSET, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_NONE, 0, MAXIMUM_SCANLINE_SYNC_OFFSET, 1, 0, setting_action_ok_uint, NULL,
      "Scanline Sync Offset",
      "Adjust Scanline Sync offset manually. Otherwise offset is calculated based on vertical blanking and frame cache sizes.")
S_UINT(video_driver_pacing, VIDEO_DRIVER_PACING,
      "video_driver_pacing",
      DEFAULT_VIDEO_DRIVER_PACING, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_NONE, 0, 2, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_driver_pacing,
      "Driver Pacing",
      "Let the graphics driver pace frames with late input and a short queue. Uses NVIDIA Reflex (Vulkan VK_NV_low_latency2, D3D11/12 NVAPI, or Vulkan via DXGI) or Vulkan AMD Anti-Lag (VK_AMD_anti_lag). See Statistics/System Information for status. 'On + Boost' raises GPU clocks. Unavailable with Scanline Sync. Threaded Video Display Pacing preserves display refresh; the driver limits content rate when no other limiter does. Frame Delay stands aside while active.")
