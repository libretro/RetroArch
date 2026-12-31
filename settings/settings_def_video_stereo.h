/* Single-source definitions: stereo 3D and screens group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

S_ACTION(VIDEO_STEREO_SETTINGS,
      "video_stereo_settings",
      "Stereo 3D",
      "Change how stereo 3D from cores that support it is shown.")
S_UINT_EX(video_stereo_mode, VIDEO_STEREO_MODE,
      "video_stereo_mode",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 5, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_stereo_mode, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Stereo Mode",
      "How to show both eyes of stereo 3D content. 2D shows the left eye only. Side by Side (Full) suits headset viewer apps and cross-eyed viewing; Side by Side (Half) and Top-Bottom suit 3D TVs.")
S_BOOL(video_stereo_swap_eyes, VIDEO_STEREO_SWAP_EYES,
      "video_stereo_swap_eyes",
      false, SD_FLAG_NONE, 0, 0,
      "Swap Eyes",
      "Exchange the left and right eye images. Use for cross-eyed viewing, or when a display shows the eyes or rows reversed.")
S_ACTION(VIDEO_GAME_SCREENS_SETTINGS,
      "video_game_screens_settings",
      "Game Screens",
      "Arrange a game's screens and choose where each appears, or split one image into two screens.")
S_UINT_EX(video_screen_layout, VIDEO_SCREEN_LAYOUT,
      "video_screen_layout",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 5, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_screen_layout, NULL, NULL, setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh, ST_UI_TYPE_UINT_COMBOBOX,
      "Screen Layout",
      "How to arrange the screens of multi-screen systems.")
S_BOOL(video_screen_swap, VIDEO_SCREEN_SWAP,
      "video_screen_swap",
      false, SD_FLAG_NONE, 0, 0,
      "Swap Screens",
      "Trade the places of the game's two main screens, across displays too.")
S_FLOAT_EX(video_screen_ratio, VIDEO_SCREEN_RATIO,
      "video_screen_ratio",
      VIDEO_SCREEN_RATIO_DEFAULT, SETTING_FMT_1, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, VIDEO_SCREEN_RATIO_MIN, VIDEO_SCREEN_RATIO_MAX, 0.5, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Large Screen Ratio",
      "How many times bigger the large screen is than the small ones.")
S_UINT_EX(video_screen_small_position, VIDEO_SCREEN_SMALL_POSITION,
      "video_screen_small_position",
      VIDEO_SMALL_POSITION_RIGHT, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 7, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_screen_small_position, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Small Screen Position",
      "Where the small screens go beside the large one.")
S_UINT_EX(video_screen_small_size, VIDEO_SCREEN_SMALL_SIZE,
      "video_screen_small_size",
      VIDEO_SMALL_SIZE_MAX, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, VIDEO_SMALL_SIZE_MIN, VIDEO_SMALL_SIZE_MAX, 5, 0, setting_action_ok_uint, setting_get_string_representation_percentage, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Small Screen Size",
      "The size of every screen after the first, as a share of its full size.")
S_UINT_EX(video_screen_gap, VIDEO_SCREEN_GAP,
      "video_screen_gap",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, VIDEO_SCREEN_GAP_MAX, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Screen Gap",
      "Space between screens, in the game's pixels.")
S_UINT_EX(video_screen_rotation, VIDEO_SCREEN_ROTATION,
      "video_screen_rotation",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 3, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_video_rotation, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Rotation",
      "Turn the whole screen layout counter-clockwise, including image screens, without turning the menu or floating headset screens.")
S_ACTION(VIDEO_LAYOUT_NEXT_SETTINGS,
      "video_layout_next_settings",
      "Next Layout Includes",
      "Choose the layouts the Next Screen Layout hotkey steps through.")
S_BOOL_NS(video_layout_next_vertical, VIDEO_LAYOUT_NEXT_VERTICAL,
      "video_layout_next_vertical",
      true, SD_FLAG_NONE, 0, 0,
      "Vertical")
S_BOOL_NS(video_layout_next_horizontal, VIDEO_LAYOUT_NEXT_HORIZONTAL,
      "video_layout_next_horizontal",
      true, SD_FLAG_NONE, 0, 0,
      "Horizontal")
S_BOOL_NS(video_layout_next_auto, VIDEO_LAYOUT_NEXT_AUTO,
      "video_layout_next_auto",
      false, SD_FLAG_NONE, 0, 0,
      "Auto")
S_BOOL_NS(video_layout_next_large_small, VIDEO_LAYOUT_NEXT_LARGE_SMALL,
      "video_layout_next_large_small",
      true, SD_FLAG_NONE, 0, 0,
      "Large + Small")
S_BOOL_NS(video_layout_next_hybrid, VIDEO_LAYOUT_NEXT_HYBRID,
      "video_layout_next_hybrid",
      true, SD_FLAG_NONE, 0, 0,
      "Hybrid")
S_BOOL_NS(video_layout_next_single, VIDEO_LAYOUT_NEXT_SINGLE,
      "video_layout_next_single",
      true, SD_FLAG_NONE, 0, 0,
      "Single")
S_UINT_EX(video_split_screens, VIDEO_SPLIT_SCREENS,
      "video_split_screens",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 2, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_split_screens, NULL, NULL, setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh, ST_UI_TYPE_UINT_COMBOBOX,
      "Split Frame Into Screens",
      "Show a game whose core gives no screen layout as two screens, cut from its image top and bottom or left and right, for cores that draw two screens into one image. A core that gives its own layout keeps it.")
S_UINT_EX(video_split_gap, VIDEO_SPLIT_GAP,
      "video_split_gap",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, VIDEO_SPLIT_GAP_MAX, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Split Gap",
      "Image pixels between the two screens that neither shows, for a core that leaves a gap between them.")
#if defined(HAVE_VIDEO_WINDOWS) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(video_windows_enable, VIDEO_WINDOWS_ENABLE,
      "video_windows_enable",
      DEFAULT_VIDEO_WINDOWS_ENABLE, SD_FLAG_NONE, SDESC_FLG_REFRESH, 0,
      "Separate Screen Windows",
      "Allow secondary screens to use separate desktop windows.")
S_UINT_EX(video_menu_follows, VIDEO_MENU_FOLLOWS,
      "video_menu_follows",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, VIDEO_MENU_FOLLOWS_SEPARATE, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_menu_follows, NULL, NULL, setting_uint_action_left_video_menu_follows, setting_uint_action_right_video_menu_follows, ST_UI_TYPE_UINT_COMBOBOX,
      "Menu Follows",
      "Puts the menu on this game screen's display, with or without a game. Separate gives it a display of its own.")
S_UINT_EX(video_notifications_window, VIDEO_NOTIFICATIONS_WINDOW,
      "video_notifications_window",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_notifications_window, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Notifications",
      "Where notifications appear when the menu is on another display than the game.")
S_ACTION_EX(VIDEO_SCREEN_WINDOWS_RESTORE,
      "video_screen_windows_restore", SD_FLAG_NONE, setting_action_video_screen_windows_restore, NULL, 0,
      "Restore Screen Windows",
      "Reopen screen windows closed from their title bar, at their saved size and position, when the game resumes.")
S_ACTION_EX(VIDEO_LAYOUT_DISPLAY_CLEAR,
      "video_layout_display_clear", SD_FLAG_NONE, setting_action_video_layout_display_clear, NULL, 0,
      "Use the Default Layout",
      "Remove this display's own layout, so that it follows the default again.")

#if defined(ANDROID) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX(video_blank_unused_screens, VIDEO_BLANK_UNUSED_SCREENS,
      "video_blank_unused_screens",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 2, 1, 0, setting_action_ok_uint, setting_get_string_representation_video_blank_unused_screens, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Blank Unused Screens",
      "Cover built-in screens RetroArch isn't using with black. The screen is not switched off, so it saves power on OLED panels only. External displays are left alone, and Android's main screen can't be covered. Needs Android 12 or later.")
#endif
#endif
