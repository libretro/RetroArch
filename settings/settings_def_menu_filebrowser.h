/* Single-source definitions: file browser group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

S_UINT(menu_file_browser_view, MENU_FILE_BROWSER_VIEW,
      "menu_file_browser_view",
      MENU_FILE_BROWSER_VIEW_LIST, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_FILE_BROWSER_VIEW_LAST-1, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_menu_file_browser_view,
      "View",
      "Show files as a list or as tiles with previews. The view button and Start update this setting in supported file browsers.")
S_UINT(menu_file_browser_sort, MENU_FILE_BROWSER_SORT,
      "menu_file_browser_sort",
      MENU_BROWSER_SORT_NAME, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_BROWSER_SORT_LAST-1, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_menu_file_browser_sort,
      "Sort By",
      "Order files by name, modification date, size or extension. Folders stay first. Use the sort button or tilt the right stick in supported browsers.")
S_BOOL(menu_file_browser_descending, MENU_FILE_BROWSER_DESCENDING,
      "menu_file_browser_descending",
      false, SD_FLAG_NONE, 0, 0,
      "Descending Order",
      "Show Z to A, newest first or largest first, depending on the selected sort order.")
S_UINT(menu_file_browser_remote_video, MENU_FILE_BROWSER_REMOTE_VIDEO,
      "menu_file_browser_remote_video",
      0, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 1, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_remote_video,
      "Remote Video Playback",
      "Download the entire video to disk before playback or stream it as needed. Streaming requires a server that supports HTTP range requests.")
S_UINT(menu_file_browser_tile_density, MENU_FILE_BROWSER_TILE_DENSITY,
      "menu_file_browser_tile_density",
      MENU_TILE_DENSITY_DEFAULT, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_TILE_DENSITY_LAST-1, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_menu_file_browser_tile_density,
      "Tile Density",
      "Auto adjusts tile size to screen orientation and pixel density. Choose Compact to see more files or Large for bigger previews and text.")
S_BOOL(menu_file_browser_folder_previews, MENU_FILE_BROWSER_FOLDER_PREVIEWS,
      "menu_file_browser_folder_previews",
      true, SD_FLAG_NONE, 0, 0,
      "Folder Previews",
      "Show a picture or video frame inside folder icons in Tiles view. Turn off to skip folder scans and keep individual file thumbnails.")
S_BOOL(menu_file_browser_list_autoplay, MENU_FILE_BROWSER_LIST_AUTOPLAY,
      "menu_file_browser_list_autoplay",
      true, SD_FLAG_NONE, 0, 0,
      "List View Autoplay",
      "Play the highlighted video or animated image in the Pix16 preview panel. Turn off to show a still until the file opens.")
S_BOOL(menu_file_browser_tile_autoplay, MENU_FILE_BROWSER_TILE_AUTOPLAY,
      "menu_file_browser_tile_autoplay",
      false, SD_FLAG_NONE, 0, 0,
      "Tiles View Autoplay",
      "Animate visible previews in Tiles view. Turn off to animate only the selected tile.")
S_UINT(menu_file_browser_extension_display, MENU_FILE_BROWSER_EXTENSION_DISPLAY,
      "menu_file_browser_extension_display",
      DEFAULT_MENU_FILE_BROWSER_EXTENSION_DISPLAY, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, MENU_FILE_BROWSER_EXTENSION_DISPLAY_LAST-1, 1, 0,
      setting_action_ok_uint, setting_get_string_representation_uint_menu_file_browser_extension_display,
      "File Extension Display",
      "Specify when to show file extensions while browsing for content. File pickers for shaders, overlays, configs and other settings files always show them.")
S_BOOL(menu_navigation_browser_filter_supported_extensions_enable, NAVIGATION_BROWSER_FILTER_SUPPORTED_EXTENSIONS_ENABLE,
      "menu_navigation_browser_filter_supported_extensions_enable",
      true, SD_FLAG_NONE, 0, 0,
      "Filter Unknown Extensions",
      "Filter files being shown in File Browser by supported extensions.")
/* config key "filter_by_current_core" differs from the label string; the
 * configuration.c row stays literal for this setting. */
#ifndef SETTINGS_DEF_CONFIG_PASS
S_BOOL(filter_by_current_core, FILTER_BY_CURRENT_CORE,
      "filter_by_current_Core",
      DEFAULT_FILTER_BY_CURRENT_CORE, SD_FLAG_NONE, 0, 0,
      "Filter by Current Core",
      "Filter files being shown in File Browser by current core.")
#endif
S_BOOL(use_last_start_directory, USE_LAST_START_DIRECTORY,
      "use_last_start_directory",
      DEFAULT_USE_LAST_START_DIRECTORY, SD_FLAG_NONE, 0, 0,
      "Remember Last Used Start Directory",
      "Open File Browser at the last used location when loading content from the Start Directory. Note: Location will be reset to default upon restarting RetroArch.")
/* Descriptor and configuration rows are #ifdef HAVE_DYNAMIC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_DYNAMIC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(core_suggest_always, CORE_SUGGEST_ALWAYS,
      "core_suggest_always",
      DEFAULT_CORE_SUGGEST_ALWAYS, SD_FLAG_NONE, 0, 0,
      "Always Suggest Cores",
      "Suggest available cores even when a core is manually loaded.")
#endif
