/* Single-source definitions: menu appearance group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_INT(menu_changed_setting_source, MENU_CHANGED_SETTING_SOURCE,
      "menu_changed_setting_source",
      DEFAULT_MENU_CHANGED_SETTING_SOURCE, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, MENU_CHANGED_SETTING_SOURCE_CONFIG, MENU_CHANGED_SETTING_SOURCE_DEFAULT, 1, 0, setting_action_ok_uint, setting_get_string_representation_menu_changed_setting_source,
      "Highlight Settings Changed From...",
      "Choose whether changed settings are compared with the global configuration or RetroArch's defaults.")
S_UINT_EX(menu_changed_setting_color, MENU_CHANGED_SETTING_COLOR,
      "menu_changed_setting_color",
      DEFAULT_MENU_CHANGED_SETTING_COLOR, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_CHANGED_SETTING_COLOR_OFF, 1, 0, setting_action_ok_menu_changed_setting_color, setting_get_string_representation_menu_changed_setting_color, NULL, setting_action_ok_menu_changed_setting_color, NULL, setting_uint_action_right_menu_changed_setting_color, 0,
      "Changed Setting Highlight Color",
      "Set the tint for changed menu values. Off uses the regular text color. Auto chooses a contrasting color; otherwise enter a color as #RRGGBB.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_UINT(menu_icon_resolution, MENU_ICON_RESOLUTION,
      "menu_icon_resolution",
      0, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_REINIT, 0, 3, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_menu_icon_resolution,
      "Procedural Icon Resolution",
      "Set the maximum texture size for generated menu icons. Auto uses display size, menu scaling, DPI where supported, and available memory. Halving the resolution uses a quarter of the texture memory. Custom images keep their original resolution.")
S_BOOL(menu_texture_mipmapping, MENU_TEXTURE_MIPMAPPING,
      "menu_texture_mipmapping",
      DEFAULT_MENU_TEXTURE_MIPMAPPING, SD_FLAG_CMD_APPLY_AUTO, 0, CMD_EVENT_REINIT,
      "Mip-Mapping",
      "Generate mip-maps for menu images. Keeps icons, thumbnails and wallpapers smooth when drawn below their native size, at the cost of slightly higher video memory usage.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_BOOL(menu_quick_classic, MENU_QUICK_CLASSIC,
      "menu_quick_classic",
      false, SD_FLAG_NONE, 0, 0,
      "Classic Quick Menu",
      "Use the menu driver's standard lists instead of the expanding Quick Menu overlay.")
S_BOOL(menu_pause_libretro, PAUSE_LIBRETRO,
      "menu_pause_libretro",
      false, SD_FLAG_CMD_APPLY_AUTO, 0, CMD_EVENT_MENU_PAUSE_LIBRETRO,
      "Pause Content When Menu Is Active",
      "Pause the content if the menu is active.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_BOOL(menu_savestate_resume, MENU_SAVESTATE_RESUME,
      "menu_savestate_resume",
      DEFAULT_MENU_SAVESTATE_RESUME, SD_FLAG_ADVANCED, 0, 0,
      "Resume Content After Using Save States",
      "Automatically close the menu and resume content after saving or loading a state. Disabling this can improve save state performance on very slow devices.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_BOOL(menu_auto_insert_disk, MENU_AUTO_INSERT_DISK,
      "menu_auto_insert_disk",
      DEFAULT_MENU_AUTO_INSERT_DISK, SD_FLAG_ADVANCED, 0, 0,
      "Auto Insert Selected Disc",
      "Selecting a different disc while the tray is closed ejects it and inserts the new disc automatically. When disabled, eject before selecting a disc. A disc selected with the tray open is inserted manually.")
#endif
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_BOOL(menu_insert_disk_resume, MENU_INSERT_DISK_RESUME,
      "menu_insert_disk_resume",
      DEFAULT_MENU_INSERT_DISK_RESUME, SD_FLAG_ADVANCED, 0, 0,
      "Resume Content After Changing Discs",
      "Automatically close the menu and resume content after inserting or loading a new disc.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_UINT_EX(quit_on_close_content, QUIT_ON_CLOSE_CONTENT,
      "quit_on_close_content",
      DEFAULT_QUIT_ON_CLOSE_CONTENT, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, QUIT_ON_CLOSE_CONTENT_LAST-1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_quit_on_close_content, NULL, NULL, NULL, NULL, 0,
      "Quit on Close Content",
      "Automatically quit RetroArch when closing content. 'CLI' quits only when content is launched via command line.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_UINT_EX(menu_screensaver_timeout, MENU_SCREENSAVER_TIMEOUT,
      "menu_screensaver_timeout",
      DEFAULT_MENU_SCREENSAVER_TIMEOUT, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 1800, 10, 0, setting_action_ok_uint_special, setting_get_string_representation_uint_menu_screensaver_timeout, NULL, NULL, NULL, NULL, 0,
      "Menu Screensaver Timeout",
      "While menu is active, a screensaver will be displayed after the specified period of inactivity.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_UINT_EX(menu_timedate_mode, TIMEDATE_MODE,
      "menu_timedate_mode",
      DEFAULT_MENU_TIMEDATE_MODE, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_TIMEDATE_MODE_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_menu_timedate_mode, NULL, NULL, setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh, ST_UI_TYPE_UINT_COMBOBOX,
      "Date and Time Format",
      "Automatic shows the month, day and time in the order used in your time zone, on the 12-hour or 24-hour clock as chosen. Manual uses the chosen 'Style of Date and Time'.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_BOOL(menu_timedate_12hour, TIMEDATE_12HOUR,
      "menu_timedate_12hour",
      DEFAULT_MENU_TIMEDATE_12HOUR, SD_FLAG_NONE, 0, 0,
      "12-Hour Clock",
      "Show the time on the 12-hour clock with AM/PM instead of the 24-hour clock while 'Date and Time Format' is Automatic.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_UINT_EX(menu_timedate_style, TIMEDATE_STYLE,
      "menu_timedate_style",
      DEFAULT_MENU_TIMEDATE_STYLE, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_TIMEDATE_STYLE_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_menu_timedate_style, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Style of Date and Time",
      "Change the style current date and/or time is shown inside the menu.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_UINT_EX(menu_timedate_date_separator, TIMEDATE_DATE_SEPARATOR,
      "menu_timedate_date_separator",
      DEFAULT_MENU_TIMEDATE_DATE_SEPARATOR, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_TIMEDATE_DATE_SEPARATOR_LAST - 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_menu_timedate_date_separator, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Date Separator",
      "Specify character to use as a separator between year/month/day components when current date is shown inside the menu.")
#endif
/* The configuration row lives under defined(HAVE_MENU); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_MENU))
S_BOOL(menu_backdrop_blur, MENU_BACKDROP_BLUR,
      "menu_backdrop_blur",
      DEFAULT_MENU_BACKDROP_BLUR, SD_FLAG_NONE, 0, 0,
      "Background Blur",
      "Blur the menu behind message boxes, the on-screen keyboard and plastic XMB options panels, where the video driver can.")
#endif
