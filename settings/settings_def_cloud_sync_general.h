/* Single-source definitions: cloud sync general group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL_EX(cloud_sync_enable, CLOUD_SYNC_ENABLE,
      "cloud_sync_enable",
      false, SD_FLAG_NONE, 0, 0, setting_bool_action_left_with_refresh, NULL, NULL, NULL, setting_bool_action_left_with_refresh, setting_bool_action_right_with_refresh, 0,
      "Enable Cloud Sync",
      "Attempt to sync configs, sram, and states to a cloud storage provider.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(cloud_sync_destructive, CLOUD_SYNC_DESTRUCTIVE,
      "cloud_sync_destructive",
      false, SD_FLAG_NONE, 0, 0,
      "Destructive Cloud Sync",
      "When enabled, a file a sync deletes or replaces on the server is not kept on the server. Local files a sync replaces or deletes are copied to backups first either way.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(cloud_sync_sync_save_files, CLOUD_SYNC_SYNC_SAVE_FILES,
      "cloud_sync_sync_save_files",
      true, SD_FLAG_NONE, 0, 0,
      "Sync: Save Files",
      "When enabled, the save folder set in the main configuration is synced to cloud; a folder set by an override or the command line is not. Saves a core keeps in the system directory, such as some memory cards, sync only with Sync: System Files, unless the system directory is the save directory or inside it.")
S_BOOL(cloud_sync_sync_save_states, CLOUD_SYNC_SYNC_SAVE_STATES,
      "cloud_sync_sync_save_states",
      true, SD_FLAG_NONE, 0, 0,
      "Sync: Save States",
      "When enabled, the state folder set in the main configuration is synced to cloud; a folder set by an override or the command line is not.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(cloud_sync_sync_configs, CLOUD_SYNC_SYNC_CONFIGS,
      "cloud_sync_sync_configs",
      true, SD_FLAG_NONE, 0, 0,
      "Sync: Configuration Files",
      "When enabled, configuration files will be synced to cloud.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(cloud_sync_sync_thumbs, CLOUD_SYNC_SYNC_THUMBS,
      "cloud_sync_sync_thumbs",
      false, SD_FLAG_NONE, 0, 0,
      "Sync: Thumbnail Images",
      "When enabled, thumbnail images will be synced to cloud. Not generally recommended except for large collections of custom thumbnail images; otherwise the thumbnail downloader is a better choice.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(cloud_sync_sync_system, CLOUD_SYNC_SYNC_SYSTEM,
      "cloud_sync_sync_system",
      false, SD_FLAG_NONE, 0, 0,
      "Sync: System Files",
      "When enabled, system files will be synced to cloud, including saves some cores keep there, such as memory cards. This can significantly increase the time it takes to sync; use with caution.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_CLOUDSYNC; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_CLOUDSYNC) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX(cloud_sync_sync_mode, CLOUD_SYNC_SYNC_MODE,
      "cloud_sync_sync_mode",
      CLOUD_SYNC_MODE_AUTOMATIC, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, CLOUD_SYNC_MODE_LAST-1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_cloud_sync_sync_mode, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Sync Mode",
      "Automatic: Sync on RetroArch startup and when cores are unloaded; content launched from the command line starts once the startup sync ends. Manual: Only sync when 'Sync Now' button is manually triggered.")
#endif

#if (defined(HAVE_CLOUDSYNC) && defined(HAVE_NFSCLIENT)) || defined(SETTINGS_DEF_STRINGS_PASS)
#ifndef SETTINGS_DEF_CONFIG_PASS
S_STRING(cloud_sync_nfs_subdir, CLOUD_SYNC_NFS_SUBDIR,
      "cloud_sync_nfs_subdir",
      "", SD_FLAG_ALLOW_INPUT, 0, NULL, NULL, setting_generic_action_start_default, NULL, NULL, NULL, ST_UI_TYPE_STRING_LINE_EDIT,
      "NFS Sync Subdirectory",
      "Directory under the NFS export for cloud sync. Files are stored in its cloud_sync folder. Leave empty to use NFS Subdirectory, or enter / to use the export root.")
#endif
#endif
