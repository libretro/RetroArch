/* Single-source definitions: core backup setting.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

/* Descriptor and configuration rows are #ifdef HAVE_NETWORKING #ifdef HAVE_UPDATE_CORES; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_NETWORKING) && defined(HAVE_UPDATE_CORES) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(core_updater_auto_backup, CORE_UPDATER_AUTO_BACKUP,
      "core_updater_auto_backup",
      DEFAULT_CORE_UPDATER_AUTO_BACKUP, SD_FLAG_NONE, 0, 0,
      "Backup Cores When Updating",
      "Automatically create a backup of any installed cores when performing an online update. Enables easy rollback to a working core if an update introduces a regression.")
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_UPDATE_CORES) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(core_updater_auto_backup_compress, CORE_UPDATER_AUTO_BACKUP_COMPRESS,
      "core_updater_auto_backup_compress",
      DEFAULT_CORE_UPDATER_AUTO_BACKUP_COMPRESS, SD_FLAG_NONE, 0, 0,
      "Compress Automatic Core Backups",
      "Store the backup an online update takes of a core compressed, at about half the core's size. When disabled, the replaced core is moved into the backups as it is: updating takes no time compressing it, but each backup takes about twice the space.")
#endif
#if defined(__PS3__) && defined(HAVE_NETWORKING) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(new_version_notify, NEW_VERSION_NOTIFY,
      "new_version_notify",
      DEFAULT_NEW_VERSION_NOTIFY, SD_FLAG_NONE, 0, 0,
      "Tell Me About New Versions",
      "Look for a newer version of RetroRSX when it starts, and show what is new. Nothing is downloaded or installed.")
#endif
