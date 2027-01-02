/* Single-source definitions: HDR tuning group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

S_FLOAT_EX(video_hdr_menu_nits, MENU_HDR_BRIGHTNESS_NITS,
      "video_hdr_menu_nits",
      DEFAULT_MENU_HDR_BRIGHTNESS_NITS, SETTING_FMT_0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 40.0, 1000.0, 10.0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Brightness",
      "Brightness of the menu in cd/m2 (nits) when using an HDR display. Only visible when HDR is enabled in Settings > Video > HDR.")
S_FLOAT_EX(video_hdr_paper_white_nits, VIDEO_HDR_PAPER_WHITE_NITS,
      "video_hdr_paper_white_nits",
      DEFAULT_VIDEO_HDR_PAPER_WHITE_NITS, SETTING_FMT_0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0.0, 10000.0, 10.0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Paper White (nits)",
      "Adjust the brightness of ordinary whites in the game. Use a familiar scene and keep detail visible in light areas.")
S_FLOAT_EX(video_hdr_max_nits, VIDEO_HDR_MAX_NITS,
      "video_hdr_max_nits",
      DEFAULT_VIDEO_HDR_MAX_NITS, SETTING_FMT_0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 100.0, 10000.0, 50.0, setting_action_ok_uint, setting_get_string_representation_video_hdr_max_nits, NULL, NULL, NULL, NULL, 0,
      "Peak Brightness (nits)",
      "Set the highlight limit for HDR-aware cores. Match your display specification or enable Use Display Peak.")
S_BOOL(video_hdr_use_display_peak, VIDEO_HDR_USE_DISPLAY_PEAK,
      "video_hdr_use_display_peak",
      DEFAULT_VIDEO_HDR_USE_DISPLAY_PEAK, SD_FLAG_NONE, 0, 0,
      "Use Display Peak",
      "Use the peak brightness reported by the display. If unavailable, the manual peak value applies.")
S_BOOL(video_hdr_send_luminance, VIDEO_HDR_SEND_LUMINANCE,
      "video_hdr_send_luminance",
      DEFAULT_VIDEO_HDR_SEND_LUMINANCE, SD_FLAG_NONE, 0, 0,
      "Send Frame Luminance",
      "Tell a Wayland compositor the brightness range the frame carries, so it maps HDR content from what is in the frame rather than from an assumption. Off, the frame is described as Windows-scRGB, as before. Takes effect when the video driver restarts.")
S_UINT_EX(video_hdr_expand_gamut, VIDEO_HDR_EXPAND_GAMUT,
      "video_hdr_expand_gamut",
      DEFAULT_VIDEO_HDR_EXPAND_GAMUT, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 3, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_hdr_expand_gamut, NULL, NULL, NULL, NULL, 0,
      "Colour Boost",
      "Uses your display's full colour range to create a brighter, more saturated image. For colours more faithful to the original game design, set this to Accurate.")
