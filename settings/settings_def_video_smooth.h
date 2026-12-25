/* Single-source definitions: bilinear filtering setting.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

S_BOOL(video_smooth, VIDEO_SMOOTH,
      "video_smooth",
      DEFAULT_VIDEO_SMOOTH, SD_FLAG_NONE, 0, CMD_EVENT_REINIT,
      "Bilinear Filtering",
      "Add a slight blur to the image to soften hard pixel edges. This option has very little impact on performance. Should be disabled if using shaders.")
S_UINT(video_rsx_crt, VIDEO_RSX_CRT,
      "video_rsx_crt",
      DEFAULT_VIDEO_RSX_CRT, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_NONE, 0, 2, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_video_rsx_crt,
      "CRT Filter",
      "Draw the game like a CRT TV: Scanlines darkens the gaps between the game's lines, CRT also adds an aperture-grille mask. Drawn by the RSX in the same pass as the picture. Looks best with Integer Scale or at 1080p.")
S_BOOL(video_rsx_crt_tv, VIDEO_RSX_CRT_TV,
      "video_rsx_crt_tv",
      DEFAULT_VIDEO_RSX_CRT_TV, SD_FLAG_NONE, 0, CMD_EVENT_VIDEO_SET_ASPECT_RATIO,
#ifdef HAVE_CRT_TOOLSET
      "CRT TV Picture / 240p Setup",
      "Left/Right toggles line doubling. OK turns it on and restarts into CRT Toolset for native 240p or 288p. Close content first. Requires 4.93 CFW and analog SD. Reboot to restore stock timing.")
#else
      "CRT TV Picture (240p)",
      "For a real CRT TV on AV Multi Out in 480i, 576i, 240p or 288p: every game line fills exactly two rows, so both fields show the same picture. Replaces Integer Scale and the CRT Filter there. Does not switch the TV to 240p, and does nothing at 720p or 1080p.")
#endif
