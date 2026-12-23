/* Single-source definitions: saving group.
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
#ifndef S_UINT_EX_H
#define S_UINT_EX_H S_UINT_EX
#endif
#endif
/* Descriptor and configuration rows are #ifdef HAVE_THREADS; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_THREADS) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX_H(autosave_interval, AUTOSAVE_INTERVAL,
      "autosave_interval",
      DEFAULT_AUTOSAVE_INTERVAL, SD_FLAG_CMD_APPLY_AUTO, (SDESC_FLG_HAS_RANGE | SDESC_FLG_ENFORCE_MIN), CMD_EVENT_AUTOSAVE_INIT, 0, 0, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_autosave_interval, NULL, NULL, NULL, NULL, 0,
      "Save File: SaveRAM Autosave Interval",
      "Automatically save the non-volatile SaveRAM at a regular interval (in seconds). At 10 seconds or less, a save made in the game is also written a few seconds after the game finishes it. Changes are also saved when the menu opens, on pause and at close. On local folders each save goes to a temporary file first, so it is never left half-written.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_THREADS; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_THREADS) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX_H(savestate_automatic_interval, SAVESTATE_AUTOMATIC_INTERVAL,
      "savestate_automatic_interval",
      DEFAULT_SAVESTATE_AUTOMATIC_INTERVAL, SD_FLAG_CMD_APPLY_AUTO, (SDESC_FLG_HAS_RANGE | SDESC_FLG_ENFORCE_MIN), 0, 0, 0, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_autosave_interval, NULL, NULL, NULL, NULL, 0,
      "Save State: Automatic Interval",
      "Automatically save a state at a regular interval (in seconds). Set to 0 to disable.")
#endif
S_BOOL_EX(savestate_auto_index, SAVESTATE_AUTO_INDEX,
      "savestate_auto_index",
      DEFAULT_SAVESTATE_AUTO_INDEX, SD_FLAG_NONE, 0, 0, setting_bool_action_left_with_refresh, NULL, NULL, NULL, setting_bool_action_left_with_refresh, setting_bool_action_right_with_refresh, 0,
      "Save State: Increment Index Automatically",
      "Before making a save state, the save state index is automatically increased. When loading content, the index will be set to the highest existing index.")
S_UINT_EX(savestate_max_keep, SAVESTATE_MAX_KEEP,
      "savestate_max_keep",
      DEFAULT_SAVESTATE_MAX_KEEP, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 999, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Save State: Maximum Auto-Increment to Keep",
      "Limit the number of save states that will be created when 'Increment Index Automatically' is enabled. If limit is exceeded when saving a new state, the existing state with the lowest index will be deleted. A value of '0' means unlimited states will be recorded.")
S_UINT_EX(savestate_slot_size, SAVESTATE_SLOT_SIZE,
      "savestate_slot_size",
      DEFAULT_SAVESTATE_SLOT_SIZE, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 1, 1000, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Save State: Slot Size",
      "Number of save state slots the slot hotkeys and the State Slot setting cycle through.")
/* Descriptor and configuration rows are #ifdef HAVE_BSV_MOVIE; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_BSV_MOVIE) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL_EX(replay_auto_index, REPLAY_AUTO_INDEX,
      "replay_auto_index",
      DEFAULT_REPLAY_AUTO_INDEX, SD_FLAG_NONE, 0, 0, setting_bool_action_left_with_refresh, NULL, NULL, NULL, setting_bool_action_left_with_refresh, setting_bool_action_right_with_refresh, 0,
      "Replay: Increment Index Automatically",
      "Before making a replay, the replay index is automatically increased. When loading content, the index will be set to the highest existing index.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_BSV_MOVIE; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_BSV_MOVIE) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX(replay_max_keep, REPLAY_MAX_KEEP,
      "replay_max_keep",
      DEFAULT_REPLAY_MAX_KEEP, SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0, 0, 999, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Replay: Maximum Auto-Increment to Keep",
      "Limit the number of replays that will be created when 'Increment Index Automatically' is enabled. If limit is exceeded when recording a new replay, the existing replay with the lowest index will be deleted. A value of '0' means unlimited replays will be recorded.")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_BSV_MOVIE; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_BSV_MOVIE) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX_H(replay_checkpoint_interval, REPLAY_CHECKPOINT_INTERVAL,
      "replay_checkpoint_interval",
      DEFAULT_REPLAY_CHECKPOINT_INTERVAL, SD_FLAG_CMD_APPLY_AUTO, (SDESC_FLG_HAS_RANGE | SDESC_FLG_ENFORCE_MIN), 0, 0, 0, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_autosave_interval, NULL, NULL, NULL, NULL, 0,
      "Replay: Checkpoint Interval",
      "Automatically bookmark the game state during replay recording at a regular interval (in seconds).")
#endif
/* Descriptor and configuration rows are #ifdef HAVE_BSV_MOVIE; the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_BSV_MOVIE) || defined(SETTINGS_DEF_STRINGS_PASS)
/* The configuration row lives under defined(HAVE_BSV_MOVIE); other passes are
 * unaffected. */
#if !defined(SETTINGS_DEF_CONFIG_PASS) || (defined(HAVE_BSV_MOVIE))
S_BOOL_H(replay_checkpoint_deserialize, REPLAY_CHECKPOINT_DESERIALIZE,
      "replay_checkpoint_deserialize",
      DEFAULT_REPLAY_CHECKPOINT_DESERIALIZE, SD_FLAG_NONE, 0, 0,
      "Replay: Checkpoint Deserialize",
      "Whether to deserialize checkpoints stored in replays during regular playback.")
#endif
#endif
S_BOOL(content_runtime_log, CONTENT_RUNTIME_LOG,
      "content_runtime_log",
      DEFAULT_CONTENT_RUNTIME_LOG, SD_FLAG_NONE, 0, 0,
      "Save Runtime Log (Per Core)",
      "Keep track of how long each item of content has run for, with records separated by core.")
S_BOOL(content_runtime_log_aggregate, CONTENT_RUNTIME_LOG_AGGREGATE,
      "content_runtime_log_aggregate",
      DEFAULT_CONTENT_RUNTIME_LOG_AGGREGATE, SD_FLAG_NONE, 0, 0,
      "Save Runtime Log (Aggregate)",
      "Keep track of how long each item of content has run for, recorded as the aggregate total across all cores.")
/* Descriptor and configuration rows are #if defined(HAVE_COMPRESSION); the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_COMPRESSION) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX(save_file_compression, SAVE_FILE_COMPRESSION,
      "save_file_compression",
      DEFAULT_SAVE_FILE_COMPRESSION, SD_FLAG_ADVANCED | SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_SAVE_FILE_COMPRESSION_APPLY, 0, SAVE_FILE_COMPRESSION_LAST-1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_save_file_compression, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Save File: Compression",
      "Write save files in an archived format, with the Compression Codec. Dramatically reduces file size at the expense of (negligibly) increased saving/loading times.\nCore-specific: a core that encodes its own saves keeps its own format; the rest are compressed as with Standard.")
#endif
/* Descriptor and configuration rows are #if defined(HAVE_COMPRESSION); the string
 * tables always carry this row via the strings pass. */
#if defined(HAVE_COMPRESSION) || defined(SETTINGS_DEF_STRINGS_PASS)
S_BOOL(savestate_file_compression, SAVESTATE_FILE_COMPRESSION,
      "savestate_file_compression",
      DEFAULT_SAVESTATE_FILE_COMPRESSION, SD_FLAG_ADVANCED, 0, 0,
      "Save State: Compression",
      "Write save state files in an archived format. Dramatically reduces file size at the expense of increased saving/loading times.")
#endif
/* Descriptor and configuration rows are #if defined(HAVE_COMPRESSION); the string
 * tables always carry this row via the strings pass. The menu shows the row
 * only when both codecs are compiled in. */
#if defined(HAVE_COMPRESSION) || defined(SETTINGS_DEF_STRINGS_PASS)
S_UINT_EX(save_compression_codec, SAVE_COMPRESSION_CODEC,
      "save_compression_codec",
      DEFAULT_SAVE_COMPRESSION_CODEC, SD_FLAG_ADVANCED, SDESC_RANGE_MINMAX, CMD_EVENT_SAVE_COMPRESSION_CODEC_APPLY, 0, 1, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_save_compression_codec, NULL, NULL, NULL, NULL, ST_UI_TYPE_UINT_COMBOBOX,
      "Compression Codec",
      "The codec every compressed file is written with, including save files, save states, playlists, core backups and the core info cache. Zstandard loads several times faster than Deflate and saves somewhat faster, for files somewhat larger. Files written with either codec are read back; only new files change.")
#endif
S_UINT_EX(save_backup_retention, SAVE_BACKUP_RETENTION,
      "save_backup_retention",
      DEFAULT_SAVE_BACKUP_RETENTION, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_SAVE_BACKUP_RETENTION_APPLY, 0, 2, 1, 0, setting_action_ok_uint, setting_get_string_representation_uint_save_backup_retention, NULL, NULL, setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh, ST_UI_TYPE_UINT_COMBOBOX,
      "Save Backup Retention",
      "How backups of each save, and the recovery files it makes this session, are kept: every one, only the newest, or fewer as they age (the first and last of each 30 seconds for the last hour, one per hour for a day, one per day for 30 days, then one per week). A save's newest recovery file is kept while it is newer than the save.")
S_UINT_EX(save_backup_retention_keep, SAVE_BACKUP_RETENTION_KEEP,
      "save_backup_retention_keep",
      DEFAULT_SAVE_BACKUP_RETENTION_KEEP, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_SAVE_BACKUP_RETENTION_APPLY, 1, 1000, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Save Backups to Keep",
      "With Keep Newest, how many backups each save keeps, and how many of the recovery files it made this session.")
S_UINT_EX(save_backup_retention_max_age, SAVE_BACKUP_RETENTION_MAX_AGE,
      "save_backup_retention_max_age",
      DEFAULT_SAVE_BACKUP_RETENTION_MAX_AGE, SD_FLAG_CMD_APPLY_AUTO, SDESC_RANGE_MINMAX, CMD_EVENT_SAVE_BACKUP_RETENTION_APPLY, 0, 3650, 1, 0, setting_action_ok_uint, NULL, NULL, NULL, NULL, NULL, 0,
      "Save Backup Maximum Age",
      "With Thin Over Time, backups older than this many days are deleted, as are recovery files a save made this session. 0 keeps them forever.")
