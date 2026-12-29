#include <compat/intrinsics.h>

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
   SETTINGS_PAGE(INPUT_HOTKEY_BINDS),
   SETTINGS_PAGE(INPUT_MENU_SETTINGS),
   SETTINGS_PAGE(INPUT_BEHAVIOR_SETTINGS),
   SETTINGS_PAGE(INPUT_MAPPING_SETTINGS),
   SETTINGS_PAGE(INPUT_PERIPHERAL_SETTINGS),
   SETTINGS_PAGE(INPUT_PORT_SETUP_SETTINGS),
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
   SETTINGS_PAGE(VIDEO_LAYOUT_NEXT_SETTINGS),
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

bool menu_settings_search_enabled(const char *label)
{
   size_t i;
   const menu_ctx_driver_t *driver = menu_driver_state.driver_ctx;
   if (!label || !*label || !driver ||
         !(string_is_equal(driver->ident, "glui") ||
           string_is_equal(driver->ident, "ozone") ||
           string_is_equal(driver->ident, "xmb")))
      return false;
   if (string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_TAB_STR) ||
       string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_STR) ||
       string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_ANALOG_LIST_STR) ||
       string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_OPTIONS_LIST_STR) ||
       string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_PERIPHERALS_LIST_STR) ||
       string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST_STR))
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
static menu_rows_t settings_scan;

/* Settings owns the descriptors borrowed for one synchronous page scan. */
static void settings_search_release_borrow(void *setting)
{
   (void)setting;
}

/* Split once for the entire settings scan. Each word needs at least
 * one byte and a separator or terminator in the original terms. */
typedef struct settings_search_query
{
   const menu_search_terms_t *terms;
   struct
   {
      uint8_t offset;
      uint8_t len;
      unsigned term : 6;
      unsigned number : 1;
      unsigned in_section : 1;
   } words[MENU_SEARCH_FILTER_MAX_TERMS * (MENU_SEARCH_FILTER_MAX_LENGTH / 2)];
   size_t count;
   size_t section_checked;
} settings_search_query_t;

static void settings_search_prepare(settings_search_query_t *query,
      const menu_search_terms_t *terms)
{
   size_t i;
   query->terms = terms;
   query->count = 0;
   for (i = 0; i < terms->size; i++)
   {
      const char *src = terms->terms[i];
      while (*src)
      {
         size_t len;
         if (*src == ' ')
         {
            src++;
            continue;
         }
         len = strcspn(src, " ");
         query->words[query->count].term = (uint8_t)i;
         query->words[query->count].offset = (uint8_t)(src - terms->terms[i]);
         query->words[query->count].len = (uint8_t)len;
         query->words[query->count].number = strspn(src, "0123456789") == len;
         query->count++;
         src += len;
      }
   }
}

/* A bare port number must not match the 2 in L2, p2 or Port 12.
 * Explicit keys such as p2_l2 still use ordinary substring matching. */
static bool settings_search_contains(const char *text, const char *word,
      size_t len, bool number)
{
   const char *match = text;
   while ((match = compat_strcasestr_len(match, word, len)) != NULL)
   {
      if (!number || ((match == text || !ISALNUM(match[-1])) &&
               !ISALNUM(match[len])))
         return true;
      match++;
   }
   return false;
}

static bool settings_search_match(settings_search_query_t *query,
      const rarch_setting_t *setting, const char *section,
      enum msg_hash_enums id, unsigned type)
{
   size_t i;
   const char *help = NULL;
   for (i = 0; i < query->count; i++)
   {
      size_t len = query->words[i].len;
      bool number = query->words[i].number;
      const char *word = query->terms->terms[query->words[i].term]
            + query->words[i].offset;
      /* Every row visits words in order. Only check the breadcrumb
       * for words reached by at least one candidate on this page. */
      if (i == query->section_checked)
      {
         query->words[i].in_section = settings_search_contains(section,
               word, len, number);
         query->section_checked++;
      }
      if (!query->words[i].in_section
            && !settings_search_contains(setting->short_description, word, len, number)
            && !settings_search_contains(setting->name, word, len, number))
      {
         /* Only use static descriptions. Dynamic handlers may need
          * a real menu stack or read the current setting value. */
         if (!help)
         {
            menu_file_list_cbs_t cbs = {0};
            if (id == MSG_UNKNOWN)
               return false;
            cbs.enum_idx = id;
            cbs.sublabel_enum = MSG_UNKNOWN;
            menu_cbs_init_bind_sublabel(&cbs, NULL, NULL, type, 0);
            if (cbs.sublabel_enum == MSG_UNKNOWN)
               return false;
            help = msg_hash_to_str((enum msg_hash_enums)cbs.sublabel_enum);
         }
         if (!settings_search_contains(help, word, len, number))
            return false;
      }
   }
   return true;
}

/* A scan borrows canonical rows until the search returns. Match the
 * enum lookup's description check and refresh the value on each use. */
static bool settings_search_read(rarch_setting_t *setting)
{
   if (!setting->short_description || !*setting->short_description)
      return false;
   if (setting->actions->read)
      setting->actions->read(setting);
   return true;
}

/* Split 1024 descriptor slots into 32 groups. Each group records the
 * slots that have appeared and the
 * blocks of 32 result rows containing them. A hit in both masks still
 * requires a pointer comparison. Block bits repeat after 1024 rows. */
struct settings_search_group
{
   uint32_t members;
   uint32_t blocks;
};

static INLINE unsigned settings_search_slot(const rarch_setting_t *setting)
{
   return (unsigned)((uintptr_t)setting / sizeof(*setting)) & 1023;
}

static INLINE void settings_search_record(struct settings_search_group *group,
      uint32_t member, size_t row)
{
   group->members |= member;
   group->blocks |= (uint32_t)1 << ((row / 32) & 31);
}

static bool settings_search_has_result(const menu_rows_t *out,
      const rarch_setting_t *setting, uint32_t blocks)
{
   while (blocks)
   {
      size_t first = (size_t)compat_ctz(blocks) * 32;
      for (; first < out->size; first += 1024)
      {
         size_t i, end = MIN(first + 32, out->size);
         for (i = first; i < end; i++)
         {
            const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
                  out->list[i].actiondata;
            if (cbs && cbs->setting == setting)
               return true;
         }
      }
      blocks &= blocks - 1;
   }
   return false;
}

unsigned menu_settings_search_build(menu_rows_t *out, settings_t *settings,
      const menu_search_terms_t *terms)
{
   /* Queue entries point back to their parent, so only the current
    * breadcrumb needs a text buffer. Each page is visited at most once. */
   struct search_page
   {
      rarch_setting_t *group;
      unsigned parent;
      enum menu_displaylist_ctl_state screen;
   } *queue;
   const unsigned queue_max = ARRAY_SIZE(settings_pages) + MAX_USERS + 1;
   struct settings_search_group groups[32] = {{0}};
   size_t existing;
   bool seen[ARRAY_SIZE(settings_pages)] = {false};
   unsigned head = 0, tail = 1;
   settings_search_query_t query;
   if (!(queue = (struct search_page*)malloc(queue_max * sizeof(*queue))))
      return (unsigned)out->size;
   for (existing = 0; existing < out->size; existing++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
            out->list[existing].actiondata;
      if (cbs && cbs->setting)
      {
         unsigned slot = settings_search_slot(cbs->setting);
         settings_search_record(&groups[slot >> 5],
               (uint32_t)1 << (slot & 31), existing);
      }
   }
   settings_scan.userdata_free = settings_search_release_borrow;
   settings_search_prepare(&query, terms);
   queue[0].screen = DISPLAYLIST_SETTINGS_ALL;
   queue[0].group  = NULL;
   /* The scratch list is reused for each page and released after the
    * search. Most pages fit without repeated row-array growth. */
   if (!settings->bools.kiosk_mode_enable)
      menu_rows_reserve(&settings_scan, 80);
   while (head < tail && !settings->bools.kiosk_mode_enable)
   {
      unsigned page = head++, ancestor;
      size_t i, used = 0;
      const char *row_section = NULL;
      char section[MENU_LABEL_MAX_LENGTH] = {0};
      unsigned path[ARRAY_SIZE(settings_pages) + 1];
      size_t depth = 0;
      for (ancestor = page; ancestor; ancestor = queue[ancestor].parent)
         path[depth++] = ancestor;
      while (depth)
      {
         rarch_setting_t *group = queue[path[--depth]].group;
         if (settings_search_read(group) && group->short_description
               && used < sizeof(section) - 1)
         {
            if (used)
               used += strlcpy_lit(section + used, " / ", sizeof(section) - used);
            if (used < sizeof(section) - 1)
               used += strlcpy(section + used, group->short_description, sizeof(section) - used);
         }
      }
      if (queue[page].screen == DISPLAYLIST_USER_BINDS_LIST)
      {
         /* Same named group and row types as the Port N Controls page. */
         MENU_DISPLAYLIST_PARSE_SETTINGS(&settings_scan,
               msg_hash_to_str((enum msg_hash_enums)queue[page].group->enum_idx), PARSE_NONE, false,
               MENU_SETTINGS_INPUT_BEGIN);
      }
      else
         menu_displaylist_build_list(&settings_scan, settings,
               queue[page].screen, false);
      query.section_checked = 0;
      for (i = 0; i < settings_scan.size; i++)
      {
         size_t j;
         unsigned slot;
         uint32_t member;
         struct settings_search_group *group;
         enum msg_hash_enums id = (enum msg_hash_enums)
               settings_scan.list[i].entry_idx;
         rarch_setting_t *setting = (rarch_setting_t*)settings_scan.list[i].userdata;
         if (setting)
         {
            if (!settings_search_read(setting))
               continue;
         }
         else
            setting = id == MSG_UNKNOWN
                  ? menu_setting_find(settings_scan.list[i].label)
                  : menu_setting_find_enum(id);
         if (!setting)
            continue;
         if (setting->type == ST_ACTION)
         {
            if (queue[page].screen == DISPLAYLIST_INPUT_SETTINGS_LIST
                  && id >= MENU_ENUM_LABEL_INPUT_USER_1_BINDS
                  && id < MENU_ENUM_LABEL_INPUT_USER_1_BINDS + MAX_USERS
                  && tail < queue_max)
            {
               queue[tail].parent = page;
               queue[tail].group = setting;
               queue[tail++].screen = DISPLAYLIST_USER_BINDS_LIST;
               continue;
            }
            for (j = 0; j < ARRAY_SIZE(settings_pages); j++)
               if (!seen[j] && settings_pages[j].link == id)
               {
                  seen[j] = true;
                  queue[tail].parent = page;
                  queue[tail].group = setting;
                  queue[tail++].screen = settings_pages[j].screen;
                  break;
               }
            continue;
         }
         if (setting->type < ST_BOOL || setting->type > ST_BIND
               || !setting->short_description || !setting->name
               || !settings_search_match(&query, setting, section,
                     id, settings_scan.list[i].type))
            continue;
         slot = settings_search_slot(setting);
         group = &groups[slot >> 5];
         member = (uint32_t)1 << (slot & 31);
         if ((group->members & member)
               && settings_search_has_result(out, setting, group->blocks))
            continue;
         j = out->size;
         /* A second result amortises the store allocation across row
          * names, labels and shared breadcrumbs. */
         if (j == 1 && !out->strings)
            menu_rows_set_strings(out, 1024);
         if (menu_entries_append(out, setting->short_description,
                  setting->name, id, settings_scan.list[i].type, 0, 0, setting))
         {
            settings_search_record(group, member, j);
            /* All results from this page have the same breadcrumb.
             * The row setter copies as usual if the store is unavailable. */
            if (out->strings && !row_section)
               row_section = menu_rows_shared_label(out, section);
            menu_rows_set_alt_at_offset(out, j, row_section ? row_section : section);
         }
      }
      menu_rows_clear(&settings_scan);
   }
   free(queue);
   menu_rows_deinitialize(&settings_scan);
   memset(&settings_scan, 0, sizeof(settings_scan));
   if (!out->size)
      menu_entries_append(out, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_SETTINGS_FOUND),
            MENU_ENUM_LABEL_NO_SETTINGS_FOUND_STR, MENU_ENUM_LABEL_NO_SETTINGS_FOUND,
            FILE_TYPE_NONE, 0, 0, NULL);
   return (unsigned)out->size;
}
