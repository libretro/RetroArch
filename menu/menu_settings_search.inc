/* Only follow Settings links emitted by the active build. Never run
 * deferred pushes: these can open browsers, scan devices or start tasks. */
#define SETTINGS_PAGE(name) { MENU_ENUM_LABEL_##name, \
      MENU_ENUM_LABEL_DEFERRED_##name##_LIST, DISPLAYLIST_##name##_LIST }
static const struct
{
   enum msg_hash_enums link;
   enum msg_hash_enums deferred;
   enum menu_displaylist_ctl_state screen;
} settings_pages[] = {
   SETTINGS_PAGE(ACCESSIBILITY_SETTINGS),
   SETTINGS_PAGE(AI_SERVICE_SETTINGS),
   SETTINGS_PAGE(AUDIO_OUTPUT_SETTINGS),
   SETTINGS_PAGE(AUDIO_SETTINGS),
   SETTINGS_PAGE(AUDIO_SYNCHRONIZATION_SETTINGS),
   SETTINGS_PAGE(AUDIO_THREADING_SETTINGS),
   SETTINGS_PAGE(CAMERA_SETTINGS),
   SETTINGS_PAGE(CHEEVOS_APPEARANCE_SETTINGS),
   SETTINGS_PAGE(CHEEVOS_VISIBILITY_SETTINGS),
   SETTINGS_PAGE(CLOUD_SYNC_SETTINGS),
   SETTINGS_PAGE(CONFIGURATION_SETTINGS),
   SETTINGS_PAGE(CORE_SETTINGS),
   SETTINGS_PAGE(CRT_SWITCHRES_SETTINGS),
   SETTINGS_PAGE(DIRECTORY_SETTINGS),
   SETTINGS_PAGE(DRIVER_SETTINGS),
   SETTINGS_PAGE(FRAME_THROTTLE_SETTINGS),
   SETTINGS_PAGE(FRAME_TIME_COUNTER_SETTINGS),
   SETTINGS_PAGE(INPUT_HAPTIC_FEEDBACK_SETTINGS),
   SETTINGS_PAGE(INPUT_MENU_SETTINGS),
   SETTINGS_PAGE(INPUT_SENSOR_SETTINGS),
   SETTINGS_PAGE(INPUT_SETTINGS),
   SETTINGS_PAGE(INPUT_TURBO_FIRE_SETTINGS),
   SETTINGS_PAGE(LATENCY_SETTINGS),
   SETTINGS_PAGE(LOGGING_SETTINGS),
   SETTINGS_PAGE(MENU_SETTINGS),
   SETTINGS_PAGE(MENU_SOUNDS),
   SETTINGS_PAGE(MENU_VIEWS_SETTINGS),
   SETTINGS_PAGE(MIDI_SETTINGS),
   SETTINGS_PAGE(NETWORK_SETTINGS),
   SETTINGS_PAGE(ONSCREEN_DISPLAY_SETTINGS),
   SETTINGS_PAGE(ONSCREEN_NOTIFICATIONS_SETTINGS),
   SETTINGS_PAGE(ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS),
#ifdef HAVE_OVERLAY
   SETTINGS_PAGE(ONSCREEN_OVERLAY_SETTINGS),
   SETTINGS_PAGE(OSK_OVERLAY_SETTINGS),
   SETTINGS_PAGE(OVERLAY_LIGHTGUN_SETTINGS),
   SETTINGS_PAGE(OVERLAY_MOUSE_SETTINGS),
#endif
   SETTINGS_PAGE(PLAYLIST_SETTINGS),
   SETTINGS_PAGE(POWER_MANAGEMENT_SETTINGS),
   SETTINGS_PAGE(PRIVACY_SETTINGS),
   SETTINGS_PAGE(QUICK_MENU_VIEWS_SETTINGS),
   SETTINGS_PAGE(RECORDING_SETTINGS),
   SETTINGS_PAGE(RETRO_ACHIEVEMENTS_SETTINGS),
   SETTINGS_PAGE(REWIND_SETTINGS),
   SETTINGS_PAGE(SAVING_SETTINGS),
   SETTINGS_PAGE(SETTINGS_VIEWS_SETTINGS),

   SETTINGS_PAGE(UPDATER_SETTINGS),
   SETTINGS_PAGE(USER_INTERFACE_SETTINGS),
   SETTINGS_PAGE(USER_SETTINGS),
   SETTINGS_PAGE(VIDEO_DLSS_NR_SETTINGS),
   SETTINGS_PAGE(VIDEO_FULLSCREEN_MODE_SETTINGS),
   SETTINGS_PAGE(VIDEO_GAME_SCREENS_SETTINGS),
   SETTINGS_PAGE(VIDEO_HDR_SETTINGS),
   SETTINGS_PAGE(VIDEO_HEADSET_SETTINGS),
   SETTINGS_PAGE(VIDEO_OUTPUT_SETTINGS),
   SETTINGS_PAGE(VIDEO_SCALING_SETTINGS),
   SETTINGS_PAGE(VIDEO_SETTINGS),
   SETTINGS_PAGE(VIDEO_STEREO_SETTINGS),
   SETTINGS_PAGE(VIDEO_SYNCHRONIZATION_SETTINGS),
   SETTINGS_PAGE(VIDEO_THREADING_SETTINGS),
   SETTINGS_PAGE(VIDEO_WINDOWED_MODE_SETTINGS),
#ifdef HAVE_MICROPHONE
   SETTINGS_PAGE(MICROPHONE_SETTINGS),
#endif
#ifdef HAVE_MIST
   SETTINGS_PAGE(STEAM_SETTINGS),
#endif
};
#undef SETTINGS_PAGE

static bool menu_settings_search_enabled(const char *label)
{
   size_t i;
   const menu_ctx_driver_t *driver = menu_driver_state.driver_ctx;
   if (!label || !*label || !driver ||
         !(string_is_equal(driver->ident, "glui") ||
           string_is_equal(driver->ident, "ozone") ||
           string_is_equal(driver->ident, "xmb")))
      return false;
   if (string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_TAB_STR) ||
       string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_STR))
      return true;
   for (i = 0; i < ARRAY_SIZE(settings_pages); i++)
      if (string_is_equal(label, msg_hash_to_str(settings_pages[i].deferred)))
         return true;
   return false;
}

bool menu_settings_search_active(void)
{
   const menu_search_terms_t *terms = menu_entries_search_get_terms();
   return terms && terms->settings_scope;
}

/* Transient rows have no driver nodes, pooled callbacks or stack state.
 * entry_idx holds the enum for the duration of a screen scan only. */
static file_list_t settings_scan;

static bool settings_search_match(const menu_search_terms_t *terms,
      const char *title, const char *key, const char *section)
{
   size_t i;
   for (i = 0; i < terms->size; i++)
   {
      char query[sizeof(terms->terms[0])];
      char *word;
      strlcpy(query, terms->terms[i], sizeof(query));
      word = query;
      while (*word)
      {
         char *next = strchr(word, ' ');
         if (next)
            *next++ = '\0';
         if (*word && !compat_strcasestr(title, word)
               && !compat_strcasestr(key, word)
               && !compat_strcasestr(section, word))
            return false;
         if (!next)
            break;
         word = next;
      }
   }
   return true;
}

unsigned menu_settings_search_build(file_list_t *out, settings_t *settings,
      const menu_search_terms_t *terms)
{
   size_t queue[ARRAY_SIZE(settings_pages) + 1];
   bool seen[ARRAY_SIZE(settings_pages)] = {false};
   size_t head = 0, tail = 1;
   queue[0] = ARRAY_SIZE(settings_pages);
   while (head < tail && !settings->bools.kiosk_mode_enable)
   {
      size_t i, page = queue[head++];
      bool root = page == ARRAY_SIZE(settings_pages);
      rarch_setting_t *group = root ? NULL :
            menu_setting_find_enum(settings_pages[page].link);
      const char *section = group && group->short_description
            ? group->short_description : "";
      menu_displaylist_build_list(&settings_scan, settings,
            root ? DISPLAYLIST_SETTINGS_ALL : settings_pages[page].screen, false);
      for (i = 0; i < settings_scan.size; i++)
      {
         size_t j;
         enum msg_hash_enums id = (enum msg_hash_enums)
               settings_scan.list[i].entry_idx;
         rarch_setting_t *setting = menu_setting_find_enum(id);
         if (!setting)
            continue;
         if (setting->type == ST_ACTION)
         {
            for (j = 0; j < ARRAY_SIZE(settings_pages); j++)
               if (!seen[j] && settings_pages[j].link == id)
               {
                  seen[j] = true;
                  queue[tail++] = j;
                  break;
               }
            continue;
         }
         if (setting->type < ST_BOOL || setting->type > ST_STRING_OPTIONS
               || !setting->short_description || !setting->name
               || !settings_search_match(terms, setting->short_description,
                     setting->name, section))
            continue;
         for (j = 0; j < out->size; j++)
         {
            const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
                  out->list[j].actiondata;
            if (cbs && cbs->setting == setting)
               break;
         }
         if (j == out->size)
            menu_entries_append(out, setting->short_description, setting->name,
                  id, settings_scan.list[i].type, 0, 0, setting);
      }
      file_list_clear(&settings_scan);
   }
   file_list_deinitialize(&settings_scan);
   memset(&settings_scan, 0, sizeof(settings_scan));
   if (!out->size)
      menu_entries_append(out, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_SETTINGS_FOUND),
            MENU_ENUM_LABEL_NO_SETTINGS_FOUND_STR, MENU_ENUM_LABEL_NO_SETTINGS_FOUND,
            FILE_TYPE_NONE, 0, 0, NULL);
   return (unsigned)out->size;
}
