/* Single-source definitions: video output misc group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

/* Rows marked _H reserve a MENU_ENUM_LABEL_HELP_ enum member;
 * outside the enum pass they behave exactly like the base row. */
#ifndef SETTINGS_DEF_ENUM_PASS
#ifndef S_BOOL_H
#define S_BOOL_H S_BOOL
#endif
#endif
S_BOOL_EX(video_scale_integer, VIDEO_SCALE_INTEGER,
      "video_scale_integer",
      DEFAULT_SCALE_INTEGER, SD_FLAG_NONE, 0, CMD_EVENT_VIDEO_APPLY_STATE_CHANGES, setting_bool_action_left_with_refresh, NULL, NULL, NULL, setting_bool_action_left_with_refresh, setting_bool_action_right_with_refresh, 0,
      "Integer Scale",
      "Scale video in integer steps only. The base size depends on core-reported geometry and aspect ratio.")
S_UINT_EX(video_scale_integer_axis, VIDEO_SCALE_INTEGER_AXIS,
      "video_scale_integer_axis",
      DEFAULT_SCALE_INTEGER_AXIS, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_VIDEO_APPLY_STATE_CHANGES, 0, VIDEO_SCALE_INTEGER_AXIS_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_scale_integer_axis, NULL, NULL, NULL, NULL, 0,
      "Integer Scale Axis",
      "Scale either height or width, or both height and width. Half steps apply only to high resolution sources.")
S_UINT_EX(video_scale_integer_scaling, VIDEO_SCALE_INTEGER_SCALING,
      "video_scale_integer_scaling",
      DEFAULT_SCALE_INTEGER_SCALING, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_VIDEO_APPLY_STATE_CHANGES, 0, VIDEO_SCALE_INTEGER_SCALING_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_scale_integer_scaling, NULL, NULL, NULL, NULL, 0,
      "Integer Scale Scaling",
      "Round down or up to the next integer. 'Smart' drops to underscale when image is cropped too much, and finally falls back to non-integer scaling if the underscale margins are too large.")
S_UINT_EX(video_hw_decode, VIDEO_HW_DECODE,
      "video_hw_decode",
      DEFAULT_VIDEO_HW_DECODE, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_REINIT, 0, VIDEO_HW_DECODE_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_hw_decode, NULL, NULL, setting_video_hw_decode_left, setting_video_hw_decode_right, ST_UI_TYPE_UINT_COMBOBOX,
      "Hardware Video Decode",
      "Decode video previews on the GPU where the video driver can (H.264 with Vulkan), leaving the CPU free; 'Off' decodes them on the CPU. Applies to previews opened from now on.")
/* Kept in backdrop presets, not in the main configuration */
#ifndef SETTINGS_DEF_CONFIG_PASS
S_BOOL_EX(video_backdrop_enable, VIDEO_BACKDROP_ENABLE,
      "video_backdrop_enable",
      DEFAULT_VIDEO_BACKDROP_ENABLE, SD_FLAG_NONE, 0, 0, setting_bool_action_left_with_refresh, NULL, NULL, NULL, setting_bool_action_left_with_refresh, setting_bool_action_right_with_refresh, 0,
      "Enable Backdrop",
      "Draw an image behind the game screen. The shader chain applies to the game only, not to the backdrop.")
S_BOOL_H(video_backdrop_autoload, VIDEO_BACKDROP_AUTOLOAD,
      "video_backdrop_autoload",
      DEFAULT_VIDEO_BACKDROP_AUTOLOAD, SD_FLAG_NONE, 0, 0,
      "Auto-Load Backdrop",
      "When no Backdrop Image is set, pick one from the Backdrops directory, first found of: '[content folder]/[game].png', '[content folder]/backdrop.png', '[core]/[game].png', '[core]/backdrop.png', 'backdrop.png'. A game name matches with its bracketed tags, then with them dropped one at a time from the end, e.g. 'Game (USA) [!]', 'Game (USA)', 'Game'. A JPEG, WebP, BMP or TGA image with the same name works too.")
S_BOOL(video_backdrop_download, VIDEO_BACKDROP_DOWNLOAD,
      "video_backdrop_download",
      DEFAULT_VIDEO_BACKDROP_DOWNLOAD, SD_FLAG_NONE, 0, 0,
      "Download Missing Backdrop",
      "When Auto-Load finds no image for the game, identify it as the content scanner does and download its box art from the thumbnail server into '[content folder]/[game].png' in the Backdrops directory.")
S_PATH_DS(path_video_backdrop, VIDEO_BACKDROP,
      "video_backdrop",
      directory_backdrop, SD_FLAG_NONE, 0, "png", NULL, 0,
      "Backdrop Image",
      "An image to use in place of the auto-loaded one. Press Start to clear it and go back to auto-loading.")
S_UINT_EX(video_backdrop_scale, VIDEO_BACKDROP_SCALE,
      "video_backdrop_scale",
      DEFAULT_VIDEO_BACKDROP_SCALE, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, VIDEO_BACKDROP_SCALE_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_backdrop_scale, NULL, NULL, setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh, ST_UI_TYPE_UINT_COMBOBOX,
      "Backdrop Scaling",
      "'Stretch' fills the window, ignoring the image's aspect ratio. 'Fit' shows the whole image, 'Fill' covers the window and crops the image, both keeping its aspect ratio. 'Manual' sets its height with Backdrop Scale. 'Split' fits its height, cuts it in the middle and moves the halves to the window's edges, filling the gap from beside the cut.")
S_FLOAT_EX(video_backdrop_zoom, VIDEO_BACKDROP_ZOOM,
      "video_backdrop_zoom",
      DEFAULT_VIDEO_BACKDROP_ZOOM, "%.2fx", SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0.05, 10.0, 0.05, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Backdrop Scale",
      "The backdrop's height in window heights, keeping its aspect ratio.")
S_FLOAT_EX(video_backdrop_split_center, VIDEO_BACKDROP_SPLIT_CENTER,
      "video_backdrop_split_center",
      DEFAULT_VIDEO_BACKDROP_SPLIT_CENTER, "%.3f", SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0.0, 1.0, 0.010, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Backdrop Split Center",
      "How much of the image's width, from its middle, stays whole in the middle of the window when split.")
S_FLOAT_EX(video_backdrop_split_repeat, VIDEO_BACKDROP_SPLIT_REPEAT,
      "video_backdrop_split_repeat",
      DEFAULT_VIDEO_BACKDROP_SPLIT_REPEAT, "%.3f", SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0.0, 0.5, 0.005, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Backdrop Split Repeat Width",
      "Fill the gaps of a split backdrop with copies of a band this much of the image's width, taken beside the cut. At 0 the pixels at the cut are stretched across the gap instead.")
S_UINT_EX(video_backdrop_align, VIDEO_BACKDROP_ALIGN,
      "video_backdrop_align",
      DEFAULT_VIDEO_BACKDROP_ALIGN, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, VIDEO_BACKDROP_ALIGN_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_backdrop_align, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Backdrop Alignment",
      "Center the backdrop on the window, or on the game screen when that is off center. Backdrop Offset X and Y move it from there.")
S_FLOAT_EX(video_backdrop_offset_x, VIDEO_BACKDROP_OFFSET_X,
      "video_backdrop_offset_x",
      DEFAULT_VIDEO_BACKDROP_OFFSET_X, "%.3f", SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, -1.0, 1.0, 0.005, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Backdrop Offset X",
      "Move the backdrop right, or left when negative, in window widths.")
S_FLOAT_EX(video_backdrop_offset_y, VIDEO_BACKDROP_OFFSET_Y,
      "video_backdrop_offset_y",
      DEFAULT_VIDEO_BACKDROP_OFFSET_Y, "%.3f", SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, -1.0, 1.0, 0.005, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Backdrop Offset Y",
      "Move the backdrop down, or up when negative, in window heights.")
S_UINT_EX(video_backdrop_wrap, VIDEO_BACKDROP_WRAP,
      "video_backdrop_wrap",
      DEFAULT_VIDEO_BACKDROP_WRAP, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, VIDEO_BACKDROP_WRAP_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_backdrop_wrap, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Backdrop Repeat",
      "Fill the window around the backdrop with copies of it. 'Mirror' flips every other copy, so the edges meet. Not used when split.")
S_FLOAT_EX(video_backdrop_opacity, VIDEO_BACKDROP_OPACITY,
      "video_backdrop_opacity",
      DEFAULT_VIDEO_BACKDROP_OPACITY, "%.3f", SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0.0, 1.0, 0.010, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Backdrop Opacity",
      "Modify the opacity level of the backdrop image.")
#endif
S_ACTION_EX(VIDEO_BACKDROP_PRESET_SAVE_GLOBAL,
      "video_backdrop_preset_save_global", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_SAVE_GLOBAL,
      "Save Global Backdrop Preset",
      "Save the backdrop settings for all content without a core, content directory or game preset.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_SAVE_CORE,
      "video_backdrop_preset_save_core", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_SAVE_CORE,
      "Save Core Backdrop Preset",
      "Save the backdrop settings for all content run with this core.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_SAVE_CONTENT_DIR,
      "video_backdrop_preset_save_content_dir", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_SAVE_CONTENT_DIR,
      "Save Content Directory Backdrop Preset",
      "Save the backdrop settings for all content in the same directory as the current file.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_SAVE_GAME,
      "video_backdrop_preset_save_game", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_SAVE_GAME,
      "Save Game Backdrop Preset",
      "Save the backdrop settings for the current content only.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_REMOVE_GLOBAL,
      "video_backdrop_preset_remove_global", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_REMOVE_GLOBAL,
      "Remove Global Backdrop Preset",
      "Delete the global backdrop preset.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_REMOVE_CORE,
      "video_backdrop_preset_remove_core", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_REMOVE_CORE,
      "Remove Core Backdrop Preset",
      "Delete the backdrop preset for this core.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_REMOVE_CONTENT_DIR,
      "video_backdrop_preset_remove_content_dir", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_REMOVE_CONTENT_DIR,
      "Remove Content Directory Backdrop Preset",
      "Delete the backdrop preset for the current content directory.")
S_ACTION_EX(VIDEO_BACKDROP_PRESET_REMOVE_GAME,
      "video_backdrop_preset_remove_game", SD_FLAG_NONE, NULL, NULL, CMD_EVENT_BACKDROP_PRESET_REMOVE_GAME,
      "Remove Game Backdrop Preset",
      "Delete the backdrop preset for the current content.")
S_ACTION_EX(BACKDROP_SETTINGS,
      "backdrop_settings", SD_FLAG_NONE, NULL, NULL, 0,
      "Backdrop",
      "Draw an image behind the game screen, under the shader chain's output.")
      "Choose a hardware decoder supported by the active video driver. Auto selects automatically; Off uses software decoding. Unsupported video formats use software. Changing this setting reinitializes video.")
