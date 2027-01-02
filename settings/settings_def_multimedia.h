/* Single-source definitions: builtin multimedia group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

/* config key "builtin_mediaplayer_enable" differs from the label string; the
 * configuration.c row stays literal for this setting. */
#ifndef SETTINGS_DEF_CONFIG_PASS
S_BOOL(multimedia_builtin_mediaplayer_enable, USE_BUILTIN_PLAYER,
      "use_builtin_player",
      DEFAULT_BUILTIN_MEDIAPLAYER_ENABLE, SD_FLAG_NONE, 0, 0,
      "Use Built-In Media Player",
      "Show Media Player supported files in File Browser.")
#endif
/* The menu image viewer does not require the legacy core. */
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU) || defined(SETTINGS_DEF_STRINGS_PASS)
/* config key "builtin_imageviewer_enable" differs from the label string; the
 * configuration.c row stays literal for this setting. */
#ifndef SETTINGS_DEF_CONFIG_PASS
S_BOOL(multimedia_builtin_imageviewer_enable, USE_BUILTIN_IMAGE_VIEWER,
      "use_builtin_image_viewer",
      DEFAULT_BUILTIN_IMAGEVIEWER_ENABLE, SD_FLAG_NONE, 0, 0,
      "Use Built-In Image Viewer",
      "Show Image Viewer supported files in File Browser.")
#endif
#endif

S_BOOL(media_player_beside_menu, MEDIA_PLAYER_BESIDE_MENU,
      "media_player_beside_menu",
      false, SD_FLAG_NONE, 0, 0,
      "Play Media Beside Menu",
      "Open a movie or song from the Ozone file browser beside the menu. Press RetroPad Y for playback controls and Back to resume browsing. Resume a game to keep playing in picture-in-picture.")

S_UINT(media_player_pip_divisor, MEDIA_PLAYER_PIP_DIVISOR,
      "media_player_pip_divisor",
      3, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 2, 4, 1, 0,
      setting_action_ok_uint, NULL,
      "PiP Size",
      "Select to cycle between a quarter, a third and half of the screen width and height in Menu + Media.")

S_UINT(media_player_pip_corner, MEDIA_PLAYER_PIP_CORNER,
      "media_player_pip_corner",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 3, 1, 0,
      setting_action_ok_uint, NULL,
      "Picture-in-Picture Corner",
      "Select Menu + Media again to move the picture. Resume a game to see it. Press Y in the menu for controls.")

S_UINT(media_player_side_volume, MEDIA_PLAYER_SIDE_VOLUME,
      "media_player_side_volume",
      100, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 100, 5, 0,
      setting_action_ok_uint, setting_get_string_representation_percentage,
      "Media Volume",
      "Change the side player's volume without affecting game audio.")

S_UINT(media_player_game_share, MEDIA_PLAYER_GAME_SHARE,
      "media_player_game_share",
      60, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 30, 70, 10, 0,
      setting_action_ok_uint, setting_get_string_representation_percentage,
      "Game Screen Share",
      "Select Game + Media again to change the split. Open a movie or song from Load Content, then resume the game.")

S_BOOL(media_player_swap_panes, MEDIA_PLAYER_SWAP_PANES,
      "media_player_swap_panes",
      false, SD_FLAG_NONE, 0, 0,
      "Swap Panes",
      "In Game + Media, place the game on the right in landscape or below the player in portrait.")

S_BOOL(media_player_split_game, MEDIA_PLAYER_SPLIT_GAME,
      "media_player_split_game",
      false, SD_FLAG_NONE, 0, 0,
      "Game + Media",
      "Open a movie or song from Load Content, then resume the game. Press Y in the menu for controls.")

S_BOOL(media_player_split_queue, MEDIA_PLAYER_SPLIT_QUEUE,
      "media_player_split_queue",
      false, SD_FLAG_NONE, 0, 0,
      "Show Playback Queue Beside Media",
      "In Ozone, browse music and movies beside the player in landscape. Use Up and Down to browse, OK to play or Back to return to the controls.")

S_BOOL(media_player_continuous, MEDIA_PLAYER_CONTINUOUS,
      "media_player_continuous",
      true, SD_FLAG_NONE, 0, 0,
      "Continuous Playback",
      "Automatically play the next song or video in the current folder in natural filename order. Stop at the end of the folder or on a playback error.")

S_BOOL(media_player_crt_switch, MEDIA_PLAYER_CRT_SWITCH,
      "media_player_crt_switch",
      false, SD_FLAG_NONE, 0, 0,
      "Use CRT SwitchRes for Fullscreen Playback",
      "Use movie dimensions and measured frame rate with the configured CRT SwitchRes engine during fullscreen playback.")

S_BOOL(media_player_refresh_rate, MEDIA_PLAYER_REFRESH_RATE,
      "media_player_refresh_rate",
      false, SD_FLAG_NONE, 0, 0,
      "Match Display Refresh Rate",
      "Use an advertised display refresh rate matching fullscreen movie cadence. Restore the previous mode when playback closes. CRT SwitchRes takes priority.")

S_UINT(media_player_seek_seconds, MEDIA_PLAYER_SEEK_SECONDS,
      "media_player_seek_seconds",
      5, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 1, 600, 1, 0,
      setting_action_ok_uint, NULL,
      "Seek Step (Seconds)",
      "How far fullscreen media controls seek forwards or backwards.")
S_BOOL(media_player_controls_top, MEDIA_PLAYER_CONTROLS_TOP,
      "media_player_controls_top",
      false, SD_FLAG_NONE, 0, 0,
      "Playback Controls at Top",
      "Place the video playback toolbar near the top of the screen.")
S_UINT(media_player_controls_scale, MEDIA_PLAYER_CONTROLS_SCALE,
      "media_player_controls_scale",
      100, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 75, 200, 5, 0,
      setting_action_ok_uint, setting_get_string_representation_percentage,
      "Control Size",
      "Resize media buttons, the seek bar and their touch targets. Available screen space limits the maximum size.")
S_UINT(media_player_controls_timeout, MEDIA_PLAYER_CONTROLS_TIMEOUT,
      "media_player_controls_timeout",
      3, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 60, 1, 0,
      setting_action_ok_uint, NULL,
      "Controls Auto-Hide Delay (Seconds)",
      "Hide idle fullscreen playback controls after this delay. Zero keeps controls visible. Controls remain visible while paused, seeking or in use.")

S_UINT(media_player_statusbars, MEDIA_PLAYER_STATUSBARS,
      "media_player_statusbars",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX | SDESC_FLG_REFRESH, CMD_EVENT_NONE, 0, 2, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_media_player_statusbars,
      "Statusbars",
      "Show the top and bottom bars while viewing movies, pictures and music. Auto-hide hides them after three seconds without input.")

S_BOOL(media_player_statusbars_windowed_hide, MEDIA_PLAYER_STATUSBARS_WINDOWED_HIDE,
      "media_player_statusbars_windowed_hide",
      true, SD_FLAG_NONE, 0, CMD_EVENT_NONE,
      "Windowed Mode - Never Show Statusbars",
      "Keep status bars hidden in windowed media viewers when Statusbars is set to Auto-hide. Fullscreen viewers retain the normal auto-hide behavior.")

S_BOOL(media_player_subtitles, MEDIA_PLAYER_SUBTITLES,
      "media_player_subtitles",
      true, SD_FLAG_NONE, 0, CMD_EVENT_NONE,
      "Subtitles",
      "Display a UTF-8 SubRip (.srt) file with the same basename as the active movie.")
S_INT(media_player_subtitle_delay, MEDIA_PLAYER_SUBTITLE_DELAY,
      "media_player_subtitle_delay",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_NONE,
      -600000, 600000, 100, 0, setting_action_ok_uint, NULL,
      "Subtitle Delay (Milliseconds)",
      "Positive values display subtitles later; negative values display them earlier.")

S_UINT(media_player_visualizer_resolution, MEDIA_PLAYER_VISUALIZER_RESOLUTION,
      "media_player_visualizer_resolution",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, CMD_EVENT_NONE, 0, 1, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_media_player_visualizer_resolution,
      "Internal Resolution",
      "Size the music visualizer renders at. 'Auto' renders at the size the menu is drawn at, scaled down to at most 3840x2160 pixels.")

S_BOOL(media_player_visualizer_lod, MEDIA_PLAYER_VISUALIZER_LOD,
      "media_player_visualizer_lod",
      true, SD_FLAG_NONE, 0, CMD_EVENT_NONE,
      "Level of Detail",
      "Reduce music visualizer mesh and spectrum detail with distance. Disable to use the full mesh and spectrum detail. Applies while playing; disabling can increase rendering cost.")
