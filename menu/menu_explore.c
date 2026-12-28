/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2020 - Daniel De Matteis
 *  Copyright (C) 2020      - Psyraven
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stddef.h>

#include <compat/strcasestr.h>
#include <compat/strl.h>
#include <array/array_storage.h>
#include <retro_math.h>
#include <formats/rjson.h>
#include <formats/rjson_stream.h>
#include <formats/rjson_helpers.h>
#include <retro_endianness.h>
#include <encodings/crc32.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "../gfx/gfx_surface.h"
#include "menu_driver.h"
#include "menu_cbs.h"
#include "../retroarch.h"
#include "../configuration.h"
#include "../file_path_special.h"
#include "../msg_hash_lbl_str.h"
#include "../playlist.h"
#include "../verbosity.h"
#include "../libretro-db/libretrodb.h"
#include "../tasks/tasks_internal.h"
#include "../gfx/gfx_thumbnail_results.h"

/* Explore */
enum
{
   EXPLORE_BY_DEVELOPER          = 0,
   EXPLORE_BY_PUBLISHER,
   EXPLORE_BY_RELEASEYEAR,
   EXPLORE_BY_RELEASEMONTH,
   EXPLORE_BY_PLAYERCOUNT,
   EXPLORE_BY_GENRE,
   EXPLORE_BY_ACHIEVEMENTS,
   EXPLORE_BY_CATEGORY,
   EXPLORE_BY_LANGUAGE,
   EXPLORE_BY_CONSOLE_EXCLUSIVE,
   EXPLORE_BY_PLATFORM_EXCLUSIVE,
   EXPLORE_BY_RUMBLE,
   EXPLORE_BY_SCORE,
   EXPLORE_BY_MEDIA,
   EXPLORE_BY_CONTROLS,
   EXPLORE_BY_ARTSTYLE,
   EXPLORE_BY_GAMEPLAY,
   EXPLORE_BY_NARRATIVE,
   EXPLORE_BY_PACING,
   EXPLORE_BY_PERSPECTIVE,
   EXPLORE_BY_SETTING,
   EXPLORE_BY_VISUAL,
   EXPLORE_BY_VEHICULAR,
   EXPLORE_BY_ENHANCEMENT_HW,
   EXPLORE_BY_ORIGIN,
   EXPLORE_BY_REGION,
   EXPLORE_BY_FRANCHISE,
   EXPLORE_BY_TAGS,
   EXPLORE_BY_SYSTEM,
   EXPLORE_CAT_COUNT,

   EXPLORE_OP_EQUAL              = 0,
   EXPLORE_OP_MIN,
   EXPLORE_OP_MAX,
   EXPLORE_OP_RANGE,

   EXPLORE_ICONS_OFF             = 0,
   EXPLORE_ICONS_CONTENT         = 1,
   EXPLORE_ICONS_SYSTEM_CATEGORY = 2,

   EXPLORE_TYPE_ADDITIONALFILTER = FILE_TYPE_RDB, /* database icon */
   EXPLORE_TYPE_VIEW             = FILE_TYPE_PLAIN, /* file icon */
   EXPLORE_TYPE_FILTERNULL       = MENU_SETTINGS_LAST,
   EXPLORE_TYPE_SEARCH,
   EXPLORE_TYPE_SHOWALL,
   EXPLORE_TYPE_FIRSTCATEGORY,
   EXPLORE_TYPE_FIRSTITEM        = EXPLORE_TYPE_FIRSTCATEGORY + EXPLORE_CAT_COUNT
};

/* Arena allocator */
typedef struct ex_arena
{
   char *ptr;
   char *end;
   void *blocks;
} ex_arena;

typedef struct
{
   uint32_t idx;
   char str[1];
} explore_string_t;

typedef struct
{
   const struct playlist_entry* playlist_entry;
   explore_string_t *by[EXPLORE_CAT_COUNT];
   explore_string_t **split;
#ifdef EXPLORE_SHOW_ORIGINAL_TITLE
   char* original_title;
#endif
} explore_entry_t;

struct explore_state
{
   ex_arena arena;
   explore_string_t **by[EXPLORE_CAT_COUNT];
   struct retro_array_size entries_size, playlists_size, icons_size;
   struct retro_array_size by_size[EXPLORE_CAT_COUNT];
   uint8_t *seen;
   struct retro_array_size seen_size;
   explore_entry_t *entries;
   playlist_t **playlists;
   uint8_t *thumb_pushed; /* per playlist: its matches are held */
   size_t thumb_last;     /* the playlist an entry was last found in */
   unsigned thumb_gen;    /* the store's generation they were held in */
   gfx_surface_t **icons;
   const char *label_explore_item_str;

   char base_content_directory[DIR_MAX_LENGTH];
   char title[1024];
   bool has_unknown[EXPLORE_CAT_COUNT];
   unsigned show_icons;

   unsigned          view_levels;
   char              view_search[1024];
   uint8_t           view_op[EXPLORE_CAT_COUNT];
   bool              view_use_split[EXPLORE_CAT_COUNT];
   unsigned          view_cats[EXPLORE_CAT_COUNT];
   explore_string_t* view_match[EXPLORE_CAT_COUNT];
   uint32_t          view_idx_min[EXPLORE_CAT_COUNT];
   uint32_t          view_idx_max[EXPLORE_CAT_COUNT];
};

static const struct
{
   const char* rdbkey;
   enum msg_hash_enums name_enum, by_enum;
   bool use_split, is_company, is_numeric, is_boolean;
}
explore_by_info[EXPLORE_CAT_COUNT] =
{
   { "developer",          MENU_ENUM_LABEL_VALUE_RDB_ENTRY_DEVELOPER,           MENU_ENUM_LABEL_VALUE_EXPLORE_BY_DEVELOPER,          true,  true,  false, false },
   { "publisher",          MENU_ENUM_LABEL_VALUE_RDB_ENTRY_PUBLISHER,           MENU_ENUM_LABEL_VALUE_EXPLORE_BY_PUBLISHER,          true,  true,  false, false },
   { "releaseyear",        MENU_ENUM_LABEL_VALUE_EXPLORE_CATEGORY_RELEASE_YEAR, MENU_ENUM_LABEL_VALUE_EXPLORE_BY_RELEASE_YEAR,       false, false, true,  false },
   { "releasemonth",       MENU_ENUM_LABEL_VALUE_RDB_ENTRY_RELEASE_MONTH,       MENU_ENUM_LABEL_VALUE_EXPLORE_BY_RELEASE_MONTH,      false, false, true,  false },
   { "users",              MENU_ENUM_LABEL_VALUE_EXPLORE_CATEGORY_PLAYER_COUNT, MENU_ENUM_LABEL_VALUE_EXPLORE_BY_PLAYER_COUNT,       false, false, true,  false },
   { "genre",              MENU_ENUM_LABEL_VALUE_RDB_ENTRY_GENRE,               MENU_ENUM_LABEL_VALUE_EXPLORE_BY_GENRE,              true,  false, false, false },
   { "achievements",       MENU_ENUM_LABEL_VALUE_RDB_ENTRY_ACHIEVEMENTS,        MENU_ENUM_LABEL_VALUE_EXPLORE_BY_ACHIEVEMENTS,       false, false, false, true  },
   { "category",           MENU_ENUM_LABEL_VALUE_RDB_ENTRY_CATEGORY,            MENU_ENUM_LABEL_VALUE_EXPLORE_BY_CATEGORY,           true,  false, false, false },
   { "language",           MENU_ENUM_LABEL_VALUE_RDB_ENTRY_LANGUAGE,            MENU_ENUM_LABEL_VALUE_EXPLORE_BY_LANGUAGE,           true,  false, false, false },
   { "console_exclusive",  MENU_ENUM_LABEL_VALUE_RDB_ENTRY_CONSOLE_EXCLUSIVE,   MENU_ENUM_LABEL_VALUE_EXPLORE_BY_CONSOLE_EXCLUSIVE,  false, false, false, true  },
   { "platform_exclusive", MENU_ENUM_LABEL_VALUE_RDB_ENTRY_PLATFORM_EXCLUSIVE,  MENU_ENUM_LABEL_VALUE_EXPLORE_BY_PLATFORM_EXCLUSIVE, false, false, false, true  },
   { "rumble",             MENU_ENUM_LABEL_VALUE_RDB_ENTRY_RUMBLE,              MENU_ENUM_LABEL_VALUE_EXPLORE_BY_RUMBLE,             false, false, false, true  },
   { "score",              MENU_ENUM_LABEL_VALUE_RDB_ENTRY_SCORE,               MENU_ENUM_LABEL_VALUE_EXPLORE_BY_SCORE,              true,  false, false, false },
   { "media",              MENU_ENUM_LABEL_VALUE_RDB_ENTRY_MEDIA,               MENU_ENUM_LABEL_VALUE_EXPLORE_BY_MEDIA,              true,  false, false, false },
   { "controls",           MENU_ENUM_LABEL_VALUE_RDB_ENTRY_CONTROLS,            MENU_ENUM_LABEL_VALUE_EXPLORE_BY_CONTROLS,           true,  false, false, false },
   { "artstyle",           MENU_ENUM_LABEL_VALUE_RDB_ENTRY_ARTSTYLE,            MENU_ENUM_LABEL_VALUE_EXPLORE_BY_ARTSTYLE,           true,  false, false, false },
   { "gameplay",           MENU_ENUM_LABEL_VALUE_RDB_ENTRY_GAMEPLAY,            MENU_ENUM_LABEL_VALUE_EXPLORE_BY_GAMEPLAY,           true,  false, false, false },
   { "narrative",          MENU_ENUM_LABEL_VALUE_RDB_ENTRY_NARRATIVE,           MENU_ENUM_LABEL_VALUE_EXPLORE_BY_NARRATIVE,          true,  false, false, false },
   { "pacing",             MENU_ENUM_LABEL_VALUE_RDB_ENTRY_PACING,              MENU_ENUM_LABEL_VALUE_EXPLORE_BY_PACING,             true,  false, false, false },
   { "perspective",        MENU_ENUM_LABEL_VALUE_RDB_ENTRY_PERSPECTIVE,         MENU_ENUM_LABEL_VALUE_EXPLORE_BY_PERSPECTIVE,        true,  false, false, false },
   { "setting",            MENU_ENUM_LABEL_VALUE_RDB_ENTRY_SETTING,             MENU_ENUM_LABEL_VALUE_EXPLORE_BY_SETTING,            true,  false, false, false },
   { "visual",             MENU_ENUM_LABEL_VALUE_RDB_ENTRY_VISUAL,              MENU_ENUM_LABEL_VALUE_EXPLORE_BY_VISUAL,             true,  false, false, false },
   { "vehicular",          MENU_ENUM_LABEL_VALUE_RDB_ENTRY_VEHICULAR,           MENU_ENUM_LABEL_VALUE_EXPLORE_BY_VEHICULAR,          true,  false, false, false },
   { "enhancement_hw",     MENU_ENUM_LABEL_VALUE_RDB_ENTRY_ENHANCEMENT_HW,      MENU_ENUM_LABEL_VALUE_EXPLORE_BY_ENHANCEMENT_HW,     false, false, false, false },
   { "origin",             MENU_ENUM_LABEL_VALUE_RDB_ENTRY_ORIGIN,              MENU_ENUM_LABEL_VALUE_EXPLORE_BY_ORIGIN,             false, false, false, false },
   { "region",             MENU_ENUM_LABEL_VALUE_EXPLORE_CATEGORY_REGION,       MENU_ENUM_LABEL_VALUE_EXPLORE_BY_REGION,             true,  false, false, false },
   { "franchise",          MENU_ENUM_LABEL_VALUE_RDB_ENTRY_FRANCHISE,           MENU_ENUM_LABEL_VALUE_EXPLORE_BY_FRANCHISE,          true,  false, false, false },
   { "tags",               MENU_ENUM_LABEL_VALUE_EXPLORE_CATEGORY_TAG,          MENU_ENUM_LABEL_VALUE_EXPLORE_BY_TAG,                true,  false, false, false },
   { "system",             MENU_ENUM_LABEL_VALUE_CORE_INFO_SYSTEM_NAME,         MENU_ENUM_LABEL_VALUE_EXPLORE_BY_SYSTEM_NAME,        false, false, false, false },
};

/* TODO/FIXME - static global */
static explore_state_t* explore_state;

#if defined(_MSC_VER)
#define EX_ALIGNOF(type) ((int)__alignof(type))
#else
#define EX_ALIGNOF(type) ((int)__alignof__(type))
#endif

#define EX_ARENA_ALIGNMENT 8
#define EX_ARENA_BLOCK_SIZE (64 * 1024)
#define EX_ARENA_ALIGN_UP(n, a) (((n) + (a) - 1) & ~((a) - 1))

static void ex_arena_grow(ex_arena *arena, size_t min_size)
{
   size_t bytes = MAX(min_size, EX_ARENA_BLOCK_SIZE);
   size_t header = EX_ARENA_ALIGN_UP(sizeof(void*), EX_ARENA_ALIGNMENT);
   char *block;
   if (bytes > SIZE_MAX - header - EX_ARENA_ALIGNMENT)
      return;
   bytes = EX_ARENA_ALIGN_UP(bytes, EX_ARENA_ALIGNMENT);
   if (!(block = (char*)malloc(header + bytes)))
      return;
   memcpy(block, &arena->blocks, sizeof(arena->blocks));
   arena->blocks = block;
   arena->ptr = block + header;
   arena->end = arena->ptr + bytes;
}

static void *ex_arena_alloc(ex_arena *arena, size_t len)
{
   void *ptr  = NULL;
   if (!arena->ptr || len > (size_t)(arena->end - arena->ptr))
      ex_arena_grow(arena, len);
   /* Re-check after grow: on OOM the grow function leaves
    * arena->ptr and arena->end unchanged, so the capacity
    * check still fails.  Return NULL so callers can bail
    * rather than dereference stale or NULL storage. */
   if (!arena->ptr || len > (size_t)(arena->end - arena->ptr))
      return NULL;
   ptr        = arena->ptr;
   arena->ptr = (char *)
      EX_ARENA_ALIGN_UP((uintptr_t)(arena->ptr + len), EX_ARENA_ALIGNMENT);
   return ptr;
}

static void ex_arena_free(ex_arena *arena)
{
   while (arena->blocks)
   {
      void *block = arena->blocks;
      memcpy(&arena->blocks, block, sizeof(arena->blocks));
      free(block);
   }
   arena->ptr    = NULL;
   arena->end    = NULL;
   arena->blocks = NULL;
}

/* Hash function */
static uint32_t ex_hash32_nocase_filtered(
      const unsigned char *s, size_t len,
      unsigned char f_first, unsigned char f_last)
{
   const unsigned char *end = NULL;
   uint32_t hash            = (uint32_t)0x811c9dc5;
   for (end = s + len; s != end;)
   {
      unsigned char c = *(s++);
      if (c >= f_first && c <= f_last)
         hash = ((hash * (uint32_t)0x01000193)
               ^ (uint32_t)((c >= 'A' && c <= 'Z')
                  ? (c | 0x20) : c));
   }
   if (hash)
      return hash;
   return 1;
}

static int explore_qsort_func_nums(const void *a_, const void *b_)
{
   const char *a = (*(const explore_string_t**)a_)->str;
   const char *b = (*(const explore_string_t**)b_)->str;
   return atoi(a) - atoi(b);
}

static int explore_qsort_func_strings(const void *a_, const void *b_)
{
   const char *a = (*(const explore_string_t**)a_)->str;
   const char *b = (*(const explore_string_t**)b_)->str;
   int a0 = TOLOWER(a[0]), b0 = TOLOWER(b[0]);
   return (a0 != b0 ? (a0 - b0) : strcasecmp(a, b));
}

static int explore_qsort_func_entries(const void *a_, const void *b_)
{
   const char *a = ((const explore_entry_t*)a_)->playlist_entry->label;
   const char *b = ((const explore_entry_t*)b_)->playlist_entry->label;
   int a0 = TOLOWER(a[0]), b0 = TOLOWER(b[0]);
   if (a0 != b0)
      return a0 - b0;
   return strcasecmp(a, b);
}

static int explore_qsort_func_menulist(const void *a_, const void *b_)
{
   const struct menu_row *a = (const struct menu_row*)a_;
   const struct menu_row *b = (const struct menu_row*)b_;
   if (a->path[0] != b->path[0])
      return (unsigned char)a->path[0] - (unsigned char)b->path[0];
   return strcasecmp(a->path, b->path);
}

static int explore_check_company_suffix(const char* p, bool search_reverse)
{
   int p0, p0_lc, p1, p1_lc, p2, p2_lc;
   if (search_reverse)
   {
      p -= (p[-1] == '.' ? 4 : 3);
      if (p[-1] != ' ')
         return 0;
   }
   if (p[0] == '\0' || p[1] == '\0' || p[2] == '\0')
      return 0;
   p0     = p[0];
   p1     = p[1];
   p2     = p[2];
   p0_lc  = TOLOWER(p0);
   p1_lc  = TOLOWER(p1);
   p2_lc  = TOLOWER(p2);
   if (   (p0_lc == 'i' && p1_lc == 'n' && p2_lc == 'c') /*, Inc */
       || (p0_lc == 'l' && p1_lc == 't' && p2_lc == 'd') /*, Ltd */
       || (p0_lc == 't' && p1_lc == 'h' && p2_lc == 'e') /*, The */
         )
      return (p[3] == '.' ? 4 : 3);
   return 0;
}

struct explore_source
{
   const struct playlist_entry *source;
   uint32_t entry_index, meta_count;
};

/* Slot values are one-based indices. Name matches borrow their playlist
 * label; numerical category and CRC keys use the full hash directly. */
struct explore_slot
{
   uint32_t hash;
   uint32_t value;
};

struct explore_index
{
   struct explore_slot *slots;
   size_t capacity, count;
};

static size_t explore_probe(const struct explore_index *index, uint32_t hash,
      const struct explore_source *sources, const char *label)
{
   size_t i = hash & (index->capacity - 1);
   while (index->slots[i].value)
   {
      if (index->slots[i].hash == hash && (!label ||
               !strcmp(label, sources[index->slots[i].value - 1].source->label)))
         break;
      i = (i + 1) & (index->capacity - 1);
   }
   return i;
}

static struct explore_slot *explore_slot(struct explore_index *index,
      uint32_t hash, const struct explore_source *sources, const char *label,
      bool insert)
{
   size_t i;
   if (index->capacity)
   {
      i = explore_probe(index, hash, sources, label);
      if (index->slots[i].value)
         return &index->slots[i];
   }
   if (!insert)
      return NULL;
   if (index->count >= index->capacity / 2)
   {
      size_t cap = index->capacity ? index->capacity * 2 : 16;
      struct explore_slot *slots;
      if (cap <= index->capacity || cap > SIZE_MAX / sizeof(*slots) ||
            !(slots = (struct explore_slot*)calloc(cap, sizeof(*slots))))
         return NULL;
      for (i = 0; i < index->capacity; i++)
         if (index->slots[i].value)
         {
            size_t pos = index->slots[i].hash & (cap - 1);
            while (slots[pos].value)
               pos = (pos + 1) & (cap - 1);
            slots[pos] = index->slots[i];
         }
      free(index->slots);
      index->slots = slots;
      index->capacity = cap;
   }
   i = explore_probe(index, hash, sources, label);
   index->slots[i].hash = hash;
   return &index->slots[i];
}

static void explore_index_free(struct explore_index *index)
{
   free(index->slots);
   memset(index, 0, sizeof(*index));
}

static uint32_t explore_label_hash(const char *s)
{
   uint32_t hash = 2166136261U;
   while (*s)
      hash = (hash ^ (unsigned char)*s++) * 16777619U;
   return hash;
}

static void explore_add_unique_string(
      explore_state_t *state,
      struct explore_index maps[EXPLORE_CAT_COUNT], explore_entry_t *e,
      unsigned cat, const char *str,
      explore_string_t ***split_buf, struct retro_array_size *split_size)
{
   bool is_company;
   if (!str || !*str)
   {
      state->has_unknown[cat] = true;
      return;
   }

   if (!explore_by_info[cat].use_split)
      split_buf = NULL;
   is_company   = explore_by_info[cat].is_company;

   for (;;)
   {
      size_t _len             = 0;
      uint32_t hash           = 0;
      explore_string_t* entry = NULL;
      const char *sep         = split_buf
            ? menu_database_value_end(str) : str + strlen(str);
      const char *p           = sep;

      while (*str == ' ')
         str++;
      while (p > str && p[-1] == ' ')
         p--;

      if (is_company && p - str > 5)
      {
         p -= explore_check_company_suffix(p, true);
         while (p > str && (p[-1] == ' ' || p[-1] == ','))
            p--;
      }

      if (p > str)
      {
         struct explore_slot *slot;
         _len                 = p - str;
         hash                 = ex_hash32_nocase_filtered(
               (unsigned char*)str, _len, '0', 255);
         slot = explore_slot(&maps[cat], hash, NULL, NULL, true);
         if (!slot)
            return;
         if (slot->value)
            entry = state->by[cat][slot->value - 1];

         if (!entry)
         {
            /* On OOM this value goes unindexed until the next scan. */
            if (state->by_size[cat].count < UINT32_MAX &&
                  RETRO_ARRAY_RESERVE(explore_string_t*, state->by[cat],
                     state->by_size[cat], state->by_size[cat].count + 1) &&
                  (entry = (explore_string_t*)ex_arena_alloc(&state->arena,
                        sizeof(explore_string_t) + _len)))
            {
               memcpy(entry->str, str, _len);
               entry->str[_len] = '\0';
               state->by[cat][state->by_size[cat].count++] = entry;
               slot->value = (uint32_t)state->by_size[cat].count;
               maps[cat].count++;
            }
         }

         if (entry)
         {
            if (!e->by[cat])
               e->by[cat] = entry;
            else
               RETRO_ARRAY_APPEND(explore_string_t*, (*split_buf), (*split_size), entry);
         }
      }

      if (!*sep)
         return;
      str = sep + 3;
   }
}

static void explore_unload_icons(explore_state_t *state)
{
   unsigned i;
   if (!state)
      return;
   for (i = 0; i != state->icons_size.count; i++)
   {
      gfx_surface_free(state->icons[i]);
      state->icons[i] = NULL;
   }
}

static void explore_load_icons(explore_state_t *state)
{
   char path[PATH_MAX_LENGTH];
   size_t i, _len, system_count;
   bool supports_rgba = gfx_surface_wants_rgba();
   if (!state)
      return;

   if ((system_count = state->by_size[EXPLORE_BY_SYSTEM].count) <= 0)
      return;

   /* unload any icons that could exist from a previous call to this */
   explore_unload_icons(state);

   if (RETRO_ARRAY_RESIZE(gfx_surface_t*, state->icons, state->icons_size,
            system_count) != system_count)
      return;
   memset(state->icons, 0, (state->icons_size.count * sizeof(*state->icons)));

   fill_pathname_application_special(path, sizeof(path),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_SYSICONS);
   if (!*path)
      return;

   _len = fill_pathname_slash(path, sizeof(path));

   for (i = 0; i != system_count; i++)
   {
      size_t __len = _len;
      __len       += strlcpy(path + _len,
                 state->by[EXPLORE_BY_SYSTEM][i]->str,
                 sizeof(path)     - _len);
      if (__len >= sizeof(path))
         continue;
      strlcpy_lit(path + __len, ".png", sizeof(path) - __len);
      if (!path_is_valid(path))
         continue;

      if (!state->icons[i])
         state->icons[i] = gfx_surface_new_still(gfx_display_texture_filter());
      gfx_surface_submit_path(state->icons[i], path, supports_rgba);
   }
}

/* ---- the explore index, built in resumable steps ----
 *
 * Three phases, each advanced by menu_explore_build_step() until the
 * budget callback says stop: the playlists are read (the playlist
 * parser's own resumable form) and their entries indexed by RDB; each
 * RDB is walked, one cursor item at a time; the categories and the
 * entries are sorted, one per step.  menu_explore_build_list() is
 * begin + one unbudgeted step + end, so the blocking and the sliced
 * builds cannot drift apart. */

struct explore_rdb
{
   libretrodb_t *handle;
   struct explore_index playlist_crcs, playlist_names;
   struct explore_source *sources;
   struct retro_array_size sources_size;
   size_t count;
   char systemname[NAME_MAX_LENGTH];
};

enum explore_build_phase
{
   EXPLORE_BUILD_PLAYLISTS = 0,
   EXPLORE_BUILD_RDBS,
   EXPLORE_BUILD_SORT,
   EXPLORE_BUILD_DONE
};

struct explore_build
{
   explore_state_t *state;
   struct explore_rdb *rdbs;
   struct retro_array_size rdbs_size, split_size;
   struct explore_index rdb_indices, cat_maps[EXPLORE_CAT_COUNT];
   explore_string_t **split_buf;
   libretro_vfs_implementation_dir *dir;
   playlist_parse_t *parse;     /* the playlist being read     */
   playlist_t *playlist;        /* the playlist being indexed  */
   libretrodb_cursor_t *cur;    /* the RDB being walked        */
   const char *directory_playlist;
   const char *directory_database;
   size_t entry_pos;            /* next entry of the playlist  */
   size_t used_entries;
   size_t rdb_pos;              /* next RDB to walk            */
   unsigned sort_pos;           /* next category to sort       */
   uint32_t fhash;
   enum explore_build_phase phase;
   char fname[NAME_MAX_LENGTH]; /* the playlist file's name    */
   char tmp[PATH_MAX_LENGTH];
};

static bool explore_build_within(bool (*within)(void*), void *ud)
{
   return !within || within(ud);
}

/* One playlist entry into the RDB index. */
static void explore_build_index_entry(struct explore_build *b,
      const struct playlist_entry *entry)
{
   const char *directory_database = b->directory_database;
   const char *fname              = b->fname;
   const char *fext               = strrchr(fname, '.');
   uint32_t fhash                 = b->fhash;
   char *tmp                      = b->tmp;
   size_t used_entries            = 0;
   struct explore_rdb *rdbs       = b->rdbs;
   struct explore_slot *rdb_slot;
   {
         uint32_t rdb_num;
         uint32_t entry_crc32;
         struct explore_source src = { NULL, (uint32_t)-1, 0 };
         struct explore_rdb* rdb             = NULL;
         const char *db_name                 = fname;
         const char *db_ext                  = fext;
         uint32_t rdb_hash                   = fhash;

         /* We also could build label from file name, for now it's required */
         if (!entry->label || !*entry->label)
            goto end;

         /* For auto scanned playlists the entry db_name matches the
          * lpl file name and we can just use that */
         if (entry->db_name && *entry->db_name
               && strcasecmp(entry->db_name, fname))
         {
            db_name = entry->db_name;
            db_ext  = strrchr(db_name, '.');
            if (!db_ext)
               db_ext = db_name + strlen(db_name);
            rdb_hash = ex_hash32_nocase_filtered(
               (unsigned char*)db_name, db_ext - db_name, '0', 255);
         }

         rdb_slot = explore_slot(&b->rdb_indices, rdb_hash, NULL, NULL, true);
         if (!rdb_slot)
            goto end;
         rdb_num = rdb_slot->value;
         if (!rdb_num)
         {
            size_t _len;
            struct explore_rdb newrdb = {0};
            char *ext_path          = NULL;

            newrdb.handle           = libretrodb_new();
            if (!newrdb.handle)
               goto end;


            _len                    = db_ext - db_name;
            if (_len >= sizeof(newrdb.systemname))
               _len                 = sizeof(newrdb.systemname)-1;
            memcpy(newrdb.systemname, db_name, _len);
            newrdb.systemname[_len] = '\0';

            fill_pathname_join_special(
                  tmp, directory_database, db_name, sizeof(b->tmp));

            /* Replace the extension - change 'lpl' to 'rdb' */
            if ((    ext_path = path_get_extension_mutable(tmp))
                  && ext_path[0] == '.'
                  && ext_path[1] == 'l'
                  && ext_path[2] == 'p'
                  && ext_path[3] == 'l')
            {
               ext_path[1] = 'r';
               ext_path[2] = 'd';
               ext_path[3] = 'b';
            }

            if (libretrodb_open(tmp, newrdb.handle, false) != 0)
            {
               /* Invalid RDB file */
               libretrodb_free(newrdb.handle);
               rdb_slot->value = UINT32_MAX;
               b->rdb_indices.count++;
               goto end;
            }

            if (b->rdbs_size.count >= UINT32_MAX - 1 ||
                  !RETRO_ARRAY_RESERVE(struct explore_rdb, rdbs, b->rdbs_size,
                     b->rdbs_size.count + 1))
            {
               libretrodb_close(newrdb.handle);
               libretrodb_free(newrdb.handle);
               goto end;
            }
            rdbs[b->rdbs_size.count++] = newrdb;
            rdb_slot->value = rdb_num = (uint32_t)b->rdbs_size.count;
            b->rdb_indices.count++;
         }

         if (rdb_num == UINT32_MAX)
            goto end;

         rdb = &rdbs[rdb_num - 1];
         if (rdb)
         {
            struct explore_slot *slot;
            struct explore_index *index;
            rdb->count++;
            entry_crc32 = (uint32_t)strtoul(
                  (entry->crc32 ? entry->crc32 : ""), NULL, 16);
            src.source = entry;
            index = entry_crc32 ? &rdb->playlist_crcs : &rdb->playlist_names;
            slot = explore_slot(index, entry_crc32 ? entry_crc32 : explore_label_hash(entry->label),
                  rdb->sources, entry_crc32 ? NULL : entry->label, true);
            if (!slot)
               goto end;
            if (!slot->value)
            {
               if (rdb->sources_size.count >= UINT32_MAX ||
                     !RETRO_ARRAY_RESERVE(struct explore_source, rdb->sources,
                        rdb->sources_size, rdb->sources_size.count + 1))
                  goto end;
               slot->value = (uint32_t)++rdb->sources_size.count;
               index->count++;
            }
            rdb->sources[slot->value - 1] = src;
         }
         used_entries++;
   }
end:
   b->rdbs        = rdbs;
   b->used_entries += used_entries;
}

/* One RDB cursor item into the entries. */
static void explore_build_take_item(struct explore_build *b,
      struct explore_rdb *rdb, struct rmsgpack_dom_value *itemp)
{
   explore_state_t *state             = b->state;
   struct explore_index *cat_maps = b->cat_maps;
   explore_string_t **split_buf       = b->split_buf;
   struct rmsgpack_dom_value item     = *itemp;
   {
         unsigned k, l, cat;
         explore_entry_t* e;
         const char *fields[EXPLORE_CAT_COUNT];
         char numeric_buf[EXPLORE_CAT_COUNT][16];
         uint32_t crc32                     = 0;
         uint32_t meta_count                = 0;
         char *name                         = NULL;
#ifdef EXPLORE_SHOW_ORIGINAL_TITLE
         char *original_title               = NULL;
#endif
         struct explore_source* src         = NULL;

         if (item.type != RDT_MAP)
            goto end;

         for (k = 0; k < EXPLORE_CAT_COUNT; k++)
            fields[k]                       = NULL;

         for (k = 0; k < item.val.map.len; k++)
         {
            const char *key_str             = NULL;
            struct rmsgpack_dom_value *key  = &item.val.map.items[k].key;
            struct rmsgpack_dom_value *val  = &item.val.map.items[k].value;
            if (!key || !val || key->type != RDT_STRING)
               continue;

            key_str                         = key->val.string.buff;
            if (!strcmp(key_str, "crc"))
            {
               switch (val->val.binary.len)
               {
                  case 1:
                     crc32 = *(uint8_t*)val->val.binary.buff;
                     break;
                  case 2:
                     crc32 = swap_if_little16(*(uint16_t*)val->val.binary.buff);
                     break;
                  case 4:
                     crc32 = swap_if_little32(*(uint32_t*)val->val.binary.buff);
                     break;
                  default:
                     crc32 = 0;
                     break;
               }

               continue;
            }
            else if (!strcmp(key_str, "name"))
            {
               name = val->val.string.buff;
               continue;
            }
#ifdef EXPLORE_SHOW_ORIGINAL_TITLE
            else if (!strcmp(key_str, "original_title"))
            {
               original_title = val->val.string.buff;
               continue;
            }
#endif

            for (cat = 0; cat != EXPLORE_CAT_COUNT; cat++)
            {
               if (strcmp(key_str, explore_by_info[cat].rdbkey) != 0)
                  continue;

               meta_count++;
               if (explore_by_info[cat].is_numeric)
               {
                  if (val->type >= RDT_STRING)
                     break;
                  snprintf(numeric_buf[cat],
                        sizeof(numeric_buf[cat]),
                        "%d", (int)val->val.int_);
                  fields[cat] = numeric_buf[cat];
                  break;
               }
               if (explore_by_info[cat].is_boolean)
               {
                  if (val->type >= RDT_STRING)
                     break;
                  fields[cat] = msg_hash_to_str(val->val.int_ ?
                        MENU_ENUM_LABEL_VALUE_YES : MENU_ENUM_LABEL_VALUE_NO);
                  break;
               }
               if (val->type != RDT_STRING)
                  break;
               fields[cat] = val->val.string.buff;
               break;
            }
         }

         if (crc32)
         {
            struct explore_slot *slot = explore_slot(&rdb->playlist_crcs, crc32,
                  NULL, NULL, false);
            if (slot)
               src = &rdb->sources[slot->value - 1];
         }
         if (!src && name)
         {
            struct explore_slot *slot = explore_slot(&rdb->playlist_names,
                  explore_label_hash(name), rdb->sources, name, false);
            if (slot)
               src = &rdb->sources[slot->value - 1];
         }
         if (!src)
            goto end;
         if (src->entry_index != (uint32_t)-1 && src->meta_count >= meta_count)
            goto end;

         if (src->entry_index == (uint32_t)-1)
         {
            if (state->entries_size.count >= UINT32_MAX ||
                  !RETRO_ARRAY_RESERVE(explore_entry_t, state->entries, state->entries_size,
                     state->entries_size.count + 1))
               goto end;
            src->entry_index = (uint32_t)state->entries_size.count++;
         }
         e = &state->entries[src->entry_index];
         src->meta_count = meta_count;
         e->playlist_entry = src->source;
         for (l = 0; l < EXPLORE_CAT_COUNT; l++)
            e->by[l]       = NULL;
         e->split          = NULL;
#ifdef EXPLORE_SHOW_ORIGINAL_TITLE
         e->original_title = NULL;
#endif

         fields[EXPLORE_BY_SYSTEM] = rdb->systemname;

         for (cat = 0; cat != EXPLORE_CAT_COUNT; cat++)
         {
            explore_add_unique_string(state,
                  cat_maps, e, cat,
                  fields[cat], &split_buf, &b->split_size);
         }

#ifdef EXPLORE_SHOW_ORIGINAL_TITLE
         if (original_title && *original_title)
         {
            size_t _len       = strlen(original_title) + 1;
            e->original_title = (char*)
               ex_arena_alloc(&state->arena, _len);
            /* NULL-check: arena alloc returns NULL on OOM.  Skip
             * the memcpy; e->original_title stays NULL (matches
             * the 'e->original_title = NULL' initialisation a
             * few lines above).  Callers under
             * EXPLORE_SHOW_ORIGINAL_TITLE are expected to gate
             * reads of this field. */
            if (e->original_title)
               memcpy(e->original_title, original_title, _len);
         }
#endif

         if (b->split_size.count)
         {
            size_t _len;

            _len = b->split_size.count * sizeof(*split_buf);
            e->split   = (explore_string_t **)
               ex_arena_alloc(&state->arena, _len + sizeof(*split_buf));
            /* NULL-check: arena alloc returns NULL on OOM.  Skip
             * the memcpy; e->split stays NULL.  Downstream
             * iteration in the Explore menu checks 'e->split'
             * before walking the pointer array. */
            if (e->split)
            {
               memcpy(e->split, split_buf, _len);
               e->split[b->split_size.count] = NULL;
            }
            b->split_size.count = 0;
         }

   }
end:
   b->split_buf = split_buf;
}

/* The playlist phase: one step reads dir entries, parses a playlist
 * under the budget, indexes its entries under the budget. */
static int explore_build_step_playlists(struct explore_build *b,
      bool (*within)(void*), void *ud)
{
   for (;;)
   {
      if (b->parse)
      {
         int r = playlist_parse_step(b->parse, within, ud);
         if (r == 0)
            return 0;
         b->playlist     = (r > 0) ? playlist_parse_end(b->parse) : NULL;
         if (r < 0)
            playlist_parse_abort(b->parse);
         b->parse        = NULL;
         b->entry_pos    = 0;
         b->used_entries = 0;
         if (!b->playlist)
            continue;
         if (!RETRO_ARRAY_RESERVE(playlist_t*, b->state->playlists,
                  b->state->playlists_size, b->state->playlists_size.count + 1))
            return -1;
      }
      if (b->playlist)
      {
         size_t n = playlist_size(b->playlist);
         while (b->entry_pos < n)
         {
            const struct playlist_entry *entry = NULL;
            if (!explore_build_within(within, ud))
               return 0;
            playlist_get_index(b->playlist, b->entry_pos++, &entry);
            explore_build_index_entry(b, entry);
         }
         if (b->used_entries)
            b->state->playlists[b->state->playlists_size.count++] = b->playlist;
         else
            playlist_free(b->playlist);
         b->playlist = NULL;
      }
      if (!explore_build_within(within, ud))
         return 0;
      /* The next playlist file */
      for (;;)
      {
         const char *fname = NULL;
         const char *fext  = NULL;
         playlist_config_t playlist_config;

         if (!b->dir || !retro_vfs_readdir_impl(b->dir))
         {
            if (b->dir)
               retro_vfs_closedir_impl(b->dir);
            b->dir   = NULL;
            b->phase = EXPLORE_BUILD_RDBS;
            return 0;
         }
         fname = retro_vfs_dirent_get_name_impl(b->dir);
         if (fname)
            fext = strrchr(fname, '.');
         if (!fext || strcasecmp(fext, ".lpl"))
            continue;

         playlist_config.path[0]                   = '\0';
         playlist_config_set_base_content_directory(&playlist_config,
               b->state->base_content_directory);
         playlist_config.capacity                  = COLLECTION_SIZE;
         playlist_config.old_format                = false;
         playlist_config.compress                  = false;
         playlist_config.fuzzy_archive_match       = false;
         playlist_config.autofix_paths             = false;
         fill_pathname_join_special(playlist_config.path,
               b->directory_playlist, fname, sizeof(playlist_config.path));
         strlcpy(b->fname, fname, sizeof(b->fname));
         b->fhash = ex_hash32_nocase_filtered(
               (unsigned char*)fname, fext - fname, '0', 255);
         b->parse = playlist_parse_begin(&playlist_config);
         if (!b->parse)
            return -1;
         break;
      }
   }
}

/* The RDB phase: one step walks cursor items under the budget. */
static int explore_build_step_rdbs(struct explore_build *b,
      bool (*within)(void*), void *ud)
{
   for (;;)
   {
      struct explore_rdb *rdb;
      if (b->rdb_pos == b->rdbs_size.count)
      {
         b->phase = EXPLORE_BUILD_SORT;
         return 0;
      }
      rdb = &b->rdbs[b->rdb_pos];
      if (!b->cur)
      {
         b->cur = libretrodb_cursor_new();
         if (!b->cur || libretrodb_cursor_open(rdb->handle, b->cur, NULL) != 0)
         {
            if (b->cur)
               libretrodb_cursor_free(b->cur);
            b->cur = NULL;
            goto next_rdb;
         }
      }
      for (;;)
      {
         struct rmsgpack_dom_value item;
         if (!explore_build_within(within, ud))
            return 0;
         if (libretrodb_cursor_read_item(b->cur, &item) != 0)
            break;
         explore_build_take_item(b, rdb, &item);
         rmsgpack_dom_value_free(&item);
      }
      libretrodb_cursor_close(b->cur);
      libretrodb_cursor_free(b->cur);
      b->cur = NULL;
next_rdb:
      libretrodb_close(rdb->handle);
      libretrodb_free(rdb->handle);
      rdb->handle = NULL;
      explore_index_free(&rdb->playlist_crcs);
      explore_index_free(&rdb->playlist_names);
      RETRO_ARRAY_FREE(rdb->sources, rdb->sources_size);
      b->rdb_pos++;
   }
}

/* The sort phase: one category, or the entries, per step. */
static int explore_build_step_sort(struct explore_build *b,
      bool (*within)(void*), void *ud)
{
   explore_state_t *state = b->state;
   while (b->sort_pos <= EXPLORE_CAT_COUNT)
   {
      unsigned i = b->sort_pos;
      if (!explore_build_within(within, ud))
         return 0;
      if (i < EXPLORE_CAT_COUNT)
      {
         uint32_t idx;
         size_t _len = state->by_size[i].count;

         if (state->by[i])
            qsort(state->by[i], _len, sizeof(*state->by[i]),
                  (explore_by_info[i].is_numeric ?
                     explore_qsort_func_nums : explore_qsort_func_strings));

         for (idx = 0; idx != _len; idx++)
            state->by[i][idx]->idx = idx;

         explore_index_free(&b->cat_maps[i]);
      }
      /* NULL is not a valid value as a first argument for qsort */
      else if (state->entries)
         qsort(state->entries,
            state->entries_size.count,
            sizeof(*state->entries), explore_qsort_func_entries);
      b->sort_pos++;
   }
   b->phase = EXPLORE_BUILD_DONE;
   return 1;
}

static const char *explore_base_content_directory(void)
{
   settings_t *settings = config_get_ptr();
   return settings->bools.playlist_portable_paths
         ? settings->paths.directory_menu_content : "";
}

static explore_build_t *explore_build_begin(const char *directory_playlist,
      const char *directory_database, bool borrow)
{
   size_t playlists = borrow ? 0 : strlen(directory_playlist) + 1;
   size_t databases = borrow ? 0 : strlen(directory_database) + 1;
   struct explore_build *b;

   if (playlists > SIZE_MAX - sizeof(*b)
         || databases > SIZE_MAX - sizeof(*b) - playlists)
      return NULL;
   b = (struct explore_build*)calloc(1, sizeof(*b) + playlists + databases);
   if (!b)
      return NULL;
   b->state = (explore_state_t*)calloc(1, sizeof(*b->state));
   if (!b->state)
   {
      free(b);
      return NULL;
   }
   if (!borrow)
   {
      char *paths = (char*)(b + 1);
      memcpy(paths, directory_playlist, playlists);
      memcpy(paths + playlists, directory_database, databases);
      directory_playlist = paths;
      directory_database = paths + playlists;
   }
   b->directory_playlist = directory_playlist;
   b->directory_database = directory_database;
   b->state->label_explore_item_str = MENU_ENUM_LABEL_EXPLORE_ITEM_STR;
   strlcpy(b->state->base_content_directory, explore_base_content_directory(),
         sizeof(b->state->base_content_directory));
   b->dir   = retro_vfs_opendir_impl(directory_playlist, false);
   b->phase = EXPLORE_BUILD_PLAYLISTS;
   return b;
}

explore_build_t *menu_explore_build_begin(const char *directory_playlist,
      const char *directory_database)
{
   return explore_build_begin(directory_playlist, directory_database, false);
}

explore_build_t *menu_explore_build_begin_borrowed(const char *directory_playlist,
      const char *directory_database)
{
   return explore_build_begin(directory_playlist, directory_database, true);
}

int menu_explore_build_step(explore_build_t *b,
      bool (*within)(void*), void *ud)
{
   for (;;)
   {
      int r;
      switch (b->phase)
      {
         case EXPLORE_BUILD_PLAYLISTS:
            r = explore_build_step_playlists(b, within, ud);
            break;
         case EXPLORE_BUILD_RDBS:
            r = explore_build_step_rdbs(b, within, ud);
            break;
         case EXPLORE_BUILD_SORT:
            r = explore_build_step_sort(b, within, ud);
            break;
         case EXPLORE_BUILD_DONE:
         default:
            return 1;
      }
      if (r != 0)
         return r;
      /* A phase ended: go on into the next while the budget allows,
       * otherwise the next step resumes there. */
      if (b->phase == EXPLORE_BUILD_DONE)
         return 1;
      if (!explore_build_within(within, ud))
         return 0;
   }
}

/* Releases what a build holds between steps; the state itself is
 * kept for end() or freed by abort(). */
static void explore_build_release(struct explore_build *b)
{
   unsigned i;
   if (b->parse)
      playlist_parse_abort(b->parse);
   if (b->playlist)
      playlist_free(b->playlist);
   if (b->cur)
   {
      libretrodb_cursor_close(b->cur);
      libretrodb_cursor_free(b->cur);
   }
   if (b->dir)
      retro_vfs_closedir_impl(b->dir);
   for (i = 0; i != b->rdbs_size.count; i++)
   {
      struct explore_rdb *rdb = &b->rdbs[i];
      if (rdb->handle)
      {
         libretrodb_close(rdb->handle);
         libretrodb_free(rdb->handle);
      }
      explore_index_free(&rdb->playlist_crcs);
      explore_index_free(&rdb->playlist_names);
      RETRO_ARRAY_FREE(rdb->sources, rdb->sources_size);
   }
   RETRO_ARRAY_FREE(b->rdbs, b->rdbs_size);
   explore_index_free(&b->rdb_indices);
   RETRO_ARRAY_FREE(b->split_buf, b->split_size);
   for (i = 0; i != EXPLORE_CAT_COUNT; i++)
      explore_index_free(&b->cat_maps[i]);
}

explore_state_t *menu_explore_build_end(explore_build_t *b)
{
   explore_state_t *state = b->state;
   if (b->phase != EXPLORE_BUILD_DONE)
   {
      menu_explore_build_abort(b);
      return NULL;
   }
   b->state = NULL;
   explore_build_release(b);
   free(b);
   return state;
}

void menu_explore_build_abort(explore_build_t *b)
{
   if (!b)
      return;
   explore_build_release(b);
   if (b->state)
   {
      menu_explore_free_state(b->state);
      free(b->state);
   }
   free(b);
}

/* The index's identity: every entry in order with its label and each
 * of its category strings, then every category's strings in order.
 * Two builds of the same collection - in one go or in steps - hash
 * the same.  NULL hashes the installed index. */
uint32_t menu_explore_state_hash(const explore_state_t *state)
{
   uint32_t h = 0;
   size_t i;
   unsigned c;
   if (!state)
      state = explore_state;   /* the installed index */
   if (!state)
      return 0;
   for (i = 0; i != state->entries_size.count; i++)
   {
      const explore_entry_t *e = &state->entries[i];
      const char *label        = e->playlist_entry->label;
      h = encoding_crc32(h, (const uint8_t*)label, strlen(label));
      for (c = 0; c != EXPLORE_CAT_COUNT; c++)
      {
         const char *str = e->by[c] ? e->by[c]->str : "";
         h = encoding_crc32(h, (const uint8_t*)str, strlen(str) + 1);
      }
      if (e->split)
      {
         explore_string_t **sp;
         for (sp = e->split; *sp; sp++)
            h = encoding_crc32(h, (const uint8_t*)(*sp)->str, strlen((*sp)->str) + 1);
      }
   }
   for (c = 0; c != EXPLORE_CAT_COUNT; c++)
      for (i = 0; i != state->by_size[c].count; i++)
      {
         const explore_string_t *str = state->by[c][i];
         h = encoding_crc32(h, (const uint8_t*)str->str, strlen(str->str) + 1);
         h = encoding_crc32(h, (const uint8_t*)&str->idx, sizeof(str->idx));
      }
   return h;
}

size_t menu_explore_state_entry_count(const explore_state_t *state)
{
   if (!state)
      state = explore_state;   /* the installed index */
   return state ? state->entries_size.count : 0;
}

explore_state_t *menu_explore_build_list(const char *directory_playlist,
      const char *directory_database)
{
   explore_build_t *b = menu_explore_build_begin(directory_playlist,
         directory_database);
   if (!b)
      return NULL;
   while (menu_explore_build_step(b, NULL, NULL) == 0) { }
   return menu_explore_build_end(b);
}

static int explore_action_get_title(
      const char *path, const char *label,
      unsigned menu_type, char *s, size_t len)
{
   strlcpy(s, (explore_state ? explore_state->title :
      msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_TAB)), len);
   return 0;
}

static void explore_append_title(char *s, size_t len,
      const char* fmt, ...)
{
   va_list ap;
   size_t _len = strlen(s);
   va_start(ap, fmt);
   vsnprintf(s + _len, len - _len, fmt, ap);
   va_end(ap);
}

static int explore_action_sublabel_spacer(
      menu_rows_t *list, unsigned type, unsigned i,
      const char *label, const char *path, char *s, size_t len)
{
#ifdef HAVE_OZONE
   const char *menu_driver = menu_driver_ident();
   /* Only add a blank 'spacer' sublabel when
    * using Ozone
    * > In XMB/GLUI it upsets the vertical layout
    * > In RGUI it does nothing other than
    *   unnecessarily blank out the fallback
    *   core title text in the sublabel area */
   if (!strcmp(menu_driver, "ozone"))
   {
      s[0] = ' ';
      s[1] = '\0';
   }
#endif
   return 1; /* 1 means it'll never change and can be cached */
}

static int explore_action_ok(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   const char *explore_tab = MENU_ENUM_LABEL_EXPLORE_TAB_STR;
   if (type >= EXPLORE_TYPE_FIRSTITEM || type == EXPLORE_TYPE_FILTERNULL)
   {
      struct menu_state   *menu_st  = menu_state_get_ptr();
      menu_list_t *menu_list        = menu_st->entries.list;
      menu_rows_t *menu_stack       = MENU_LIST_GET(menu_list, 0);
      unsigned prev_type            = menu_stack->list[menu_stack->size - 1].type;
      unsigned cat                  = (prev_type - EXPLORE_TYPE_FIRSTCATEGORY);
      if (cat < EXPLORE_CAT_COUNT)
      {
         explore_state_t *state = explore_state;
         unsigned lvl, lvl_max = state->view_levels;
         for (lvl = 0; lvl != lvl_max; lvl++)
            if (state->view_cats[lvl] == cat)
               break;
         if (lvl == lvl_max)
         {
            /* new matching filter */
            state->view_op[lvl] = EXPLORE_OP_EQUAL;
            state->view_use_split[lvl] = explore_by_info[cat].use_split;
            state->view_cats[lvl] = cat;
            state->view_match[lvl] = (type == EXPLORE_TYPE_FILTERNULL ?
                  NULL : state->by[cat][type-EXPLORE_TYPE_FIRSTITEM]);
            state->view_levels++;
         }
         else
         {
            /* switch from match to filter range */
            explore_string_t* r1 = state->view_match[lvl];
            explore_string_t* r2 = state->by[cat][type-EXPLORE_TYPE_FIRSTITEM];
            state->view_op[lvl] = EXPLORE_OP_RANGE;
            state->view_idx_min[lvl] = (r1->idx < r2->idx ? r1->idx : r2->idx);
            state->view_idx_max[lvl] = (r1->idx < r2->idx ? r2->idx : r1->idx);
         }
      }
   }
   filebrowser_clear_type();
   return generic_action_ok_displaylist_push(explore_tab,
         NULL, explore_tab, type, idx, entry_idx, ACTION_OK_DL_PUSH_DEFAULT);
}

static int explore_cancel(const char *path,
      const char *label, unsigned type, size_t idx)
{
   struct menu_state   *menu_st  = menu_state_get_ptr();
   menu_list_t *menu_list        = menu_st->entries.list;
   menu_rows_t *menu_stack       = MENU_LIST_GET(menu_list, 0);
   unsigned closed_type          = menu_stack->list[menu_stack->size - 1].type;
   if (closed_type >= EXPLORE_TYPE_FIRSTITEM ||
       closed_type == EXPLORE_TYPE_FILTERNULL)
   {
      /* popping one filter, check if popping filter range or match */
      unsigned prev_type = menu_stack->list[menu_stack->size - 2].type;
      unsigned cat       = (prev_type - EXPLORE_TYPE_FIRSTCATEGORY);
      unsigned lvl, lvl_max = explore_state->view_levels;
      for (lvl = 0; lvl != lvl_max; lvl++)
      {
         if (explore_state->view_cats[lvl] != cat) continue;
         if (explore_state->view_op[lvl] == EXPLORE_OP_EQUAL)
            explore_state->view_levels--;
         else
         {
            explore_state->view_op[lvl] = EXPLORE_OP_EQUAL;
            if (!explore_state->view_match[lvl])
               explore_state->view_match[lvl] =
                     explore_state->by[cat][explore_state->view_idx_min[lvl]];
         }
         break;
      }
   }
   else if (closed_type == EXPLORE_TYPE_SEARCH)
      explore_state->view_search[0] = '\0';
   return action_cancel_pop_default(path, label, type, idx);
}

void explore_menu_entry(menu_rows_t *list, explore_state_t *state,
      const char *path, unsigned type, int (*action_ok)(const char *path,
            const char *label, unsigned type, size_t idx, size_t entry_idx))
{
   menu_file_list_cbs_t *cbs;
   if (!menu_entries_append(list, path, state->label_explore_item_str,
         MENU_ENUM_LABEL_EXPLORE_ITEM, type, 0, 0, NULL))
      return;
   cbs = ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata);
   if (!cbs)
      return;
   cbs->action_ok = action_ok;
   cbs->action_cancel = explore_cancel;
}

static void explore_action_find_complete(void *userdata, const char *line)
{
   menu_input_dialog_end();
   if (line && *line)
   {
      strlcpy(explore_state->view_search, line,
            sizeof(explore_state->view_search));
      explore_action_ok(NULL, NULL, EXPLORE_TYPE_SEARCH, 0, 0);
   }
}

static int explore_action_ok_find(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t line = {0};
   line.label                 = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH);
   line.label_setting         = NULL;
   line.type                  = 0;
   line.idx                   = 0;
   line.text_type             = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.cb                    = explore_action_find_complete;
   menu_input_dialog_start(&line);
   return 0;
}

static const char* explore_get_view_path(struct menu_state *menu_st,
      menu_list_t *menu_list, menu_rows_t *menu_stack)
{
   struct menu_row *cur = (struct menu_row *)&menu_stack->list[menu_stack->size - 1];

   /* check if we are opening a saved view from the horizontal/tabs menu */
   if (cur->type == MENU_SETTING_HORIZONTAL_MENU)
   {
      const menu_ctx_driver_t *driver_ctx = menu_st->driver_ctx;
      if (driver_ctx->list_get_entry)
      {
         size_t selection = driver_ctx->list_get_selection
            ? driver_ctx->list_get_selection(menu_st->userdata) : 0;
         size_t _len      = driver_ctx->list_get_size
            ? driver_ctx->list_get_size(menu_st->userdata, MENU_LIST_TABS) : 0;
         if (selection > 0 && _len > 0)
         {
            struct menu_row *item        = NULL;
            /* Label contains the path and path contains the label */
            if ((item = (struct menu_row*)driver_ctx->list_get_entry(
                        menu_st->userdata, MENU_LIST_HORIZONTAL,
                        (unsigned)(selection - (_len +1)))))
               return item->label;
         }
      }
   }

   /* check if we are opening a saved view via Content > Playlists */
   if (    (cur->type == MENU_EXPLORE_TAB)
         && cur->path
         && memcmp(cur->path,
            MENU_ENUM_LABEL_GOTO_EXPLORE_STR,
            STRLEN_CONST(MENU_ENUM_LABEL_GOTO_EXPLORE_STR) + 1) != 0
      )
      return cur->path;

   return NULL;
}

static void explore_on_edit_views(enum msg_hash_enums msg)
{
   const char           *_msg = msg_hash_to_str(msg);
   struct menu_state *menu_st = menu_state_get_ptr();
   if (menu_st->driver_ctx->environ_cb)
      menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
               NULL, menu_st->userdata);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static int explore_action_ok_deleteview(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st    = menu_state_get_ptr();
   menu_list_t *menu_list        = menu_st->entries.list;
   menu_rows_t *menu_stack       = MENU_LIST_GET(menu_list, 0);

   filestream_delete(explore_get_view_path(menu_st, menu_list, menu_stack));
   explore_on_edit_views(MENU_ENUM_LABEL_EXPLORE_VIEW_DELETED);

   /* if we're at the top of the menu we can't cancel so just refresh
      what becomes selected after MENU_ENVIRON_RESET_HORIZONTAL_LIST. */
   if (menu_stack->size == 1)
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;

   return explore_cancel(path, label, type, idx);
}

static void explore_action_saveview_complete(void *userdata, const char *name)
{
   size_t _len;
   int count = 0, op;
   bool ok;
   char lvwpath[PATH_MAX_LENGTH];
   intfstream_t *file     = NULL;
   rjsonwriter_t* w       = NULL;
   explore_state_t *state = explore_state;
   settings_t *settings   = NULL;

   menu_input_dialog_end();
   if (!name || !*name)
      return;

   settings               = config_get_ptr();
   _len                   = fill_pathname_join_special(lvwpath,
         settings->paths.directory_playlist, name, sizeof(lvwpath));
   strlcpy_lit(lvwpath + _len, ".lvw", sizeof(lvwpath) - _len);

   if (filestream_exists(lvwpath))
   {
      const char *_msg = msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_VIEW_EXISTS);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 360, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      return;
   }

   if (!(file = intfstream_open_file(lvwpath,
         RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      runloop_msg_save_failed(lvwpath);
      return;
   }

   if (!(w = rjsonwriter_open_intfstream(file)))
   {
      /* Every rjsonwriter_* call below dereferences this without a
       * check of its own. */
      RARCH_ERR("[Explore] Failed to create json writer for %s.\n", lvwpath);
      intfstream_close(file);
      free(file);
      filestream_delete(lvwpath);
      return;
   }

   rjsonwriter_add_start_object(w);

   if (state->view_search[0])
   {
      rjsonwriter_add_newline(w);
      rjsonwriter_add_tabs(w, 1);
      rjsonwriter_add_string(w, "filter_name");
      rjsonwriter_add_colon(w);
      rjsonwriter_add_space(w);
      rjsonwriter_add_string(w, state->view_search);
      count++;
   }

   for (op = EXPLORE_OP_EQUAL; op <= EXPLORE_OP_MAX; op++)
   {
      unsigned i, n;
      for (i = n = 0; i != state->view_levels; i++)
      {
         uint8_t vop           = state->view_op[i];
         unsigned vcat         = state->view_cats[i];
         explore_string_t **by = state->by[vcat];
         if (vop != op && (vop != EXPLORE_OP_RANGE || op == EXPLORE_OP_EQUAL))
            continue;

         if (n++ == 0)
         {
            if (count++)
               rjsonwriter_add_comma(w);
            rjsonwriter_add_newline(w);
            rjsonwriter_add_tabs(w, 1);
            rjsonwriter_add_string(w,
                  (op == EXPLORE_OP_EQUAL ? "filter_equal" :
                  (op == EXPLORE_OP_MIN   ? "filter_min"   :
                  (op == EXPLORE_OP_MAX   ? "filter_max"   : ""))));
            rjsonwriter_add_colon(w);
            rjsonwriter_add_space(w);
            rjsonwriter_add_start_object(w);
         }
         if (n > 1)
            rjsonwriter_add_comma(w);
         rjsonwriter_add_newline(w);
         rjsonwriter_add_tabs(w, 2);
         rjsonwriter_add_string(w, explore_by_info[vcat].rdbkey);
         rjsonwriter_add_colon(w);
         rjsonwriter_add_space(w);
         rjsonwriter_add_string(w,
               ((op == EXPLORE_OP_EQUAL && !state->view_match[i]) ? "" :
               (op == EXPLORE_OP_EQUAL ? state->view_match[i]->str :
               (op == EXPLORE_OP_MIN   ? by[state->view_idx_min[i]]->str :
               (op == EXPLORE_OP_MAX   ? by[state->view_idx_max[i]]->str :
               "")))));
      }
      if (n)
      {
         rjsonwriter_add_newline(w);
         rjsonwriter_add_tabs(w, 1);
         rjsonwriter_add_end_object(w);
      }
   }
   rjsonwriter_add_newline(w);
   rjsonwriter_add_end_object(w);
   rjsonwriter_add_newline(w);

   /* rjsonwriter_free() performs the final flush, and the close that of
    * the file, so they say whether the view was written completely.  A short write used
    * to be announced as "view saved" and left a truncated .lvw behind -
    * which then fails to parse when the view is opened, and, because
    * saving refuses to overwrite an existing file, also blocks saving
    * the same view again under that name.  Remove the partial file so
    * the name stays free. */
   ok = rjsonwriter_free(w);
   if (intfstream_close(file) != 0)
      ok = false;
   free(file);
   if (!ok)
   {
      runloop_msg_save_failed(lvwpath);
      filestream_delete(lvwpath);
      return;
   }

   explore_on_edit_views(MENU_ENUM_LABEL_EXPLORE_VIEW_SAVED);
}

static int explore_action_ok_saveview(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t line = {0};
   line.label                 = msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_NEW_VIEW);
   line.label_setting         = NULL;
   line.type                  = 0;
   line.idx                   = 0;
   line.text_type             = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.cb                    = explore_action_saveview_complete;
   menu_input_dialog_start(&line);
   return 0;
}

static void explore_load_view(explore_state_t *state, const char* path)
{
   unsigned cat;
   rjson_t* json;
   intfstream_t *file;
   enum rjson_type type;
   uint8_t op            = ((uint8_t)-1);

   state->view_levels    = 0;
   state->view_search[0] = '\0';

   if (!(file = intfstream_open_file(path,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return;

   json = rjson_open_intfstream(file);

   /* Configure parser */
   rjson_set_options(json,
      RJSON_OPTION_ALLOW_UTF8BOM|RJSON_OPTION_ALLOW_COMMENTS);

   while ((type = rjson_next(json)) != RJSON_DONE && type != RJSON_ERROR)
   {
      unsigned int depth = rjson_get_context_depth(json);
      if (depth == 1 && type == RJSON_STRING)
      {
         const char* key = rjson_get_string(json, NULL);
         if (        !strcmp(key, "filter_name")
                  && rjson_next(json) == RJSON_STRING)
            strlcpy(state->view_search,
                  rjson_get_string(json, NULL),
		  sizeof(state->view_search));
         else if (   !strcmp(key, "filter_equal")
                  && rjson_next(json) == RJSON_OBJECT)
            op = EXPLORE_OP_EQUAL;
         else if (   !strcmp(key, "filter_min")
                  && rjson_next(json) == RJSON_OBJECT)
            op = EXPLORE_OP_MIN;
         else if (   !strcmp(key, "filter_max")
                  && rjson_next(json) == RJSON_OBJECT)
            op = EXPLORE_OP_MAX;
      }
      else if (          (depth == 2)
		      && (type == RJSON_STRING)
		      && (op != ((uint8_t)-1)))
      {
         const char* key = rjson_get_string(json, NULL);
         for (cat = 0; cat != EXPLORE_CAT_COUNT; cat++)
            if (memcmp(key, explore_by_info[cat].rdbkey,
                     strlen(explore_by_info[cat].rdbkey) + 1) == 0)
               break;
         if (cat == EXPLORE_CAT_COUNT)
            rjson_next(json); /* skip value */
         else
         {
            explore_string_t **entries = state->by[cat];
            const char* value          = NULL;
            unsigned lvl, lvl_max      = state->view_levels;
            uint8_t valid_op           = ((uint8_t)-1);
            type                       = rjson_next(json);
            if (     type == RJSON_STRING
                  || type == RJSON_NUMBER)
               value = rjson_get_string(json, NULL);
            if (value && !*value)
               value = NULL;

            for (lvl = 0; lvl != lvl_max; lvl++)
               if (state->view_cats[lvl] == cat)
                  break;

            if (!value && state->has_unknown[cat] && op == EXPLORE_OP_EQUAL)
            {
               state->view_match[lvl] = NULL;
               valid_op               = EXPLORE_OP_EQUAL;
            }
            else if (value && entries)
            {
               int cmp;
               /* use existing qsort function for binary search */
               explore_string_t *evalue     = (explore_string_t *)
                     (value - offsetof(explore_string_t, str));
               uint32_t i, ifrom, ito, imax = (uint32_t)state->by_size[cat].count;
               int (*compare_func)(const void *, const void *) =
                     (explore_by_info[cat].is_numeric
                        ? explore_qsort_func_nums
                        : explore_qsort_func_strings);

               /* binary search index where entry <= value */
               for (i = 0, ifrom = 0, ito = imax, cmp = 1; ito && cmp;)
               {
                  size_t remain = ito % 2;
                  ito           = ito / 2;
                  i             = ifrom + ito;
                  cmp           = compare_func(&evalue, &entries[i]);
                  if (cmp >= 0)
                     ifrom      = (uint32_t)(i + remain);
               }

               if (op == EXPLORE_OP_EQUAL && !cmp)
               {
                  state->view_match[lvl] = entries[i];
                  valid_op               = EXPLORE_OP_EQUAL;
               }
               else if (op == EXPLORE_OP_MIN)
               {
                  state->view_idx_min[lvl] = (cmp ? i + 1 : i);
                  valid_op                 =
                     ((lvl != lvl_max && state->view_op[lvl] == EXPLORE_OP_MAX)
                      ? EXPLORE_OP_RANGE : EXPLORE_OP_MIN);
               }
               else if (op == EXPLORE_OP_MAX)
               {
                  state->view_idx_max[lvl] = i;
                  valid_op                 =
                     ((lvl != lvl_max && state->view_op[lvl] == EXPLORE_OP_MIN)
                      ? EXPLORE_OP_RANGE : EXPLORE_OP_MAX);
               }
            }
            if (valid_op != ((uint8_t)-1))
            {
               state->view_op       [lvl] = valid_op;
               state->view_cats     [lvl] = cat;
               state->view_use_split[lvl] = explore_by_info[cat].use_split;
               if (lvl == lvl_max)
                  state->view_levels++;
            }
         }
      }
      else if (depth == 1 && type == RJSON_OBJECT_END)
         op = ((uint8_t)-1);
   }
   rjson_free(json);
   intfstream_close(file);
   free(file);
}

unsigned menu_displaylist_explore(menu_rows_t *list, settings_t *settings)
{
   unsigned i;
   char tmp[1024];
   struct explore_state *state  = explore_state;
   struct menu_state   *menu_st = menu_state_get_ptr();
   menu_handle_t *menu          = menu_st->driver_data;
   menu_list_t *menu_list       = menu_st->entries.list;
   menu_rows_t *menu_stack      = MENU_LIST_GET(menu_list, 0);
   struct menu_row *stack_top  = menu_stack->list;
   size_t depth                 = menu_stack->size;
   unsigned current_type        = (depth > 0 ? stack_top[depth - 1].type : 0);
   unsigned previous_type       = (depth > 1 ? stack_top[depth - 2].type : 0);
   unsigned current_cat         = current_type - EXPLORE_TYPE_FIRSTCATEGORY;

   /* Rows' strings go into blocks the list owns, not a strdup() each:
    * a view lists every game of a category */
   menu_rows_set_strings(list, 0);

   /* overwrite the menu title function with our custom one */
   /* depth 1 is never popped so we can only do this on sub menus */
   if (depth > 1)
      ((menu_file_list_cbs_t*)stack_top[depth - 1].actiondata)
         ->action_get_title = explore_action_get_title;

   if (     state
         && (  current_type == MENU_EXPLORE_TAB
            || current_type == MENU_SETTING_HORIZONTAL_MENU)
         && !string_is_equal(state->base_content_directory,
               explore_base_content_directory()))
   {
      playlist_free_cached();
      menu_explore_free();
      state = NULL;
   }

   if (!state)
   {
      if (!menu_explore_init_in_progress(NULL))
         task_push_menu_explore_init(
               settings->paths.directory_playlist,
               settings->paths.path_content_database);

      menu_entries_append(list,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_INITIALISING_LIST),
            MENU_ENUM_LABEL_EXPLORE_INITIALISING_LIST_STR,
            MENU_ENUM_LABEL_EXPLORE_INITIALISING_LIST,
            FILE_TYPE_NONE, 0, 0, NULL);

      return (unsigned)list->size;
   }

   /* check if we are opening a saved view */
   if (current_type == MENU_SETTING_HORIZONTAL_MENU || current_type == MENU_EXPLORE_TAB)
   {
      const char* view_path = explore_get_view_path(menu_st, menu_list, menu_stack);
      if (view_path)
      {
         explore_load_view(state, view_path);
         current_type = EXPLORE_TYPE_VIEW;
      }
   }

   /* clear any filter remaining from showing a view on the horizontal menu */
   if (current_type == MENU_EXPLORE_TAB)
   {
      state->view_levels    = 0;
      state->view_search[0] = '\0';
   }

   /* clear title string */
   state->title[0]          = '\0';

   /* append filtered categories to title */
   for (i = 0; i != state->view_levels; i++)
   {
      unsigned cat               = state->view_cats[i];
      explore_string_t **entries = state->by[cat];
      explore_string_t *match    = state->view_match[i];
      explore_append_title(state->title, sizeof(state->title), "%s%s: ", (i ? " / " : ""),
            msg_hash_to_str(explore_by_info[cat].name_enum));
      switch (state->view_op[i])
      {
         case EXPLORE_OP_EQUAL:
            explore_append_title(state->title, sizeof(state->title), "%s", (match
                  ? match->str
                  : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN)));
            break;
         case EXPLORE_OP_MIN:
            explore_append_title(state->title, sizeof(state->title), "%s - %s",
                  entries[state->view_idx_min[i]]->str,
                  entries[state->by_size[cat].count-1]->str);
            break;
         case EXPLORE_OP_MAX:
            explore_append_title(state->title, sizeof(state->title), "%s - %s",
                  entries[0]->str,
                  entries[state->view_idx_max[i]]->str);
            break;
         case EXPLORE_OP_RANGE:
            explore_append_title(state->title, sizeof(state->title), "%s - %s",
                  entries[state->view_idx_min[i]]->str,
                  entries[state->view_idx_max[i]]->str);
            break;
      }
   }

   /* append string search to title */
   if (*state->view_search)
      explore_append_title(state->title, sizeof(state->title), "%s%s: '%s'",
            (state->view_levels ? " / " : ""),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RDB_ENTRY_NAME),
            state->view_search);

   state->show_icons = (current_cat == EXPLORE_BY_SYSTEM)
         ? EXPLORE_ICONS_SYSTEM_CATEGORY
         : (current_type >= EXPLORE_TYPE_FIRSTITEM)
               ? EXPLORE_ICONS_CONTENT
               : EXPLORE_ICONS_OFF;

   if (     current_type == MENU_EXPLORE_TAB
         || current_type == EXPLORE_TYPE_ADDITIONALFILTER)
   {
      /* Explore top or selecting an additional filter category */
      unsigned cat;
      bool is_top = (current_type == MENU_EXPLORE_TAB);
      if (is_top)
         strlcpy(state->title,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_TAB),
               sizeof(state->title));
      else
         explore_append_title(state->title, sizeof(state->title), " / %s",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_ADDITIONAL_FILTER));

      if (!*state->view_search)
      {
         /* Start navigation from first item */
         if (menu_st->selection_ptr < 1)
            menu_st->selection_ptr = 1;

         explore_menu_entry(
               list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_SEARCH_NAME),
               EXPLORE_TYPE_SEARCH, explore_action_ok_find);
         if (list->size)
            ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata)->action_sublabel =
               explore_action_sublabel_spacer;
      }

      for (cat = 0; cat < EXPLORE_CAT_COUNT; cat++)
      {
         explore_string_t **entries = state->by[cat];
         if (!state->by_size[cat].count)
            continue;

         /* don't list already filtered categories unless it can be filtered by range */
         for (i = 0; i != state->view_levels; i++)
            if (state->view_cats[i] == cat)
               break;

         if (i == state->view_levels || (i == state->view_levels - 1
                  && state->view_op[i] == EXPLORE_OP_EQUAL
                  && !explore_by_info[cat].is_boolean
                  && state->by_size[cat].count > 1))
         {
            size_t _len = 0;
            strlcpy_append(tmp, sizeof(tmp), &_len,
                  msg_hash_to_str(explore_by_info[cat].by_enum));

            if (is_top)
            {
               if (explore_by_info[cat].is_numeric)
                  snprintf(tmp         + _len,
                           sizeof(tmp) - _len,
                           " (%s - %s)",
                           entries[0]->str,
                           entries[state->by_size[cat].count - 1]->str);
               else if (!explore_by_info[cat].is_boolean)
               {
                  strlcpy_append(tmp, sizeof(tmp), &_len, " (");
                  _len += snprintf(tmp + _len, sizeof(tmp) - _len,
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_ITEMS_COUNT),
                        (unsigned)state->by_size[cat].count);
                  if (_len >= sizeof(tmp))
                     _len = sizeof(tmp) - 1;
                  strlcpy_append(tmp, sizeof(tmp), &_len, ")");
               }
            }
            else if (i != state->view_levels)
            {
               strlcpy_append(tmp, sizeof(tmp), &_len, " (");
               strlcpy_append(tmp, sizeof(tmp), &_len,
                     msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_RANGE_FILTER));
               strlcpy_append(tmp, sizeof(tmp), &_len, ")");
            }

            explore_menu_entry(list, state,
                  tmp, cat + EXPLORE_TYPE_FIRSTCATEGORY, explore_action_ok);
         }
      }

      if (is_top)
      {
         if (list->size)
            ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata)->action_sublabel =
               explore_action_sublabel_spacer;
         explore_menu_entry(list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_SHOW_ALL),
               EXPLORE_TYPE_SHOWALL, explore_action_ok);
      }
   }
   else if ((!state->view_levels && !*state->view_search
         && current_cat < EXPLORE_CAT_COUNT))
   {
      /* Unfiltered list of all items in a selected explore by category */
      explore_string_t **entries = state->by[current_cat];
      size_t count = state->by_size[current_cat].count;
      for (i = 0; i < count; i++)
         explore_menu_entry(list, state,
               entries[i]->str, EXPLORE_TYPE_FIRSTITEM + i, explore_action_ok);

      if (state->has_unknown[current_cat])
      {
         if (list->size)
            ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata)->action_sublabel =
               explore_action_sublabel_spacer;
         explore_menu_entry(list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN),
               EXPLORE_TYPE_FILTERNULL, explore_action_ok);
      }

      explore_append_title(state->title, sizeof(state->title), "%s",
            msg_hash_to_str(explore_by_info[current_cat].by_enum));
   }
   else if (current_type < EXPLORE_TYPE_FIRSTITEM
         || (previous_type >= EXPLORE_TYPE_FIRSTCATEGORY
            && previous_type < EXPLORE_TYPE_FIRSTITEM))
   {
      size_t first_list_entry;
      unsigned           view_levels      = state->view_levels;
      const char*        view_search      = state->view_search;
      uint8_t*           view_op          = state->view_op;
      bool*              view_use_split   = state->view_use_split;
      unsigned*          view_cats        = state->view_cats;
      explore_string_t** view_match       = state->view_match;
      uint32_t*          view_idx_min     = state->view_idx_min;
      uint32_t*          view_idx_max     = state->view_idx_max;
      explore_entry_t*   entries          = state->entries, *e, *eend;

      size_t search_len                   = *view_search ? strlen(view_search) : 0;
      bool is_show_all                    = (!view_levels && !search_len);
      bool is_filtered_category           = (current_cat < EXPLORE_CAT_COUNT);
      bool filtered_category_have_unknown = false;

      if (is_show_all)
         explore_append_title(state->title, sizeof(state->title),
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_ALL));

      if (is_filtered_category)
      {
         size_t bytes = state->by_size[current_cat].count / 8 + 1;
         if (!RETRO_ARRAY_RESERVE(uint8_t, state->seen, state->seen_size, bytes))
            return (unsigned)list->size;
         memset(state->seen, 0, bytes);
         /* List filtered items in a selected explore by category */
         if (!view_levels || view_cats[view_levels - 1] != current_cat)
            explore_append_title(state->title, sizeof(state->title), " / %s",
                  msg_hash_to_str(explore_by_info[current_cat].by_enum));
         else
         {
            /* List all items again when setting a range filter */
            explore_append_title(state->title, sizeof(state->title), " (%s)",
                  msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_RANGE_FILTER));
            view_levels--;
         }
      }
      else if (current_type == EXPLORE_TYPE_VIEW)
      {
         /* Start navigation from first item */
         if (menu_st->selection_ptr < 1)
            menu_st->selection_ptr = 1;

         /* Show a saved view */
         state->show_icons = EXPLORE_ICONS_CONTENT;
         explore_menu_entry(list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_DELETE_VIEW),
               EXPLORE_TYPE_VIEW, explore_action_ok_deleteview);
         if (list->size)
            ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata)->action_sublabel =
               explore_action_sublabel_spacer;
      }
      else
      {
         /* Start navigation from first item */
         if (menu_st->selection_ptr < 2)
            menu_st->selection_ptr = 2;

         /* Game list */
         state->show_icons = EXPLORE_ICONS_CONTENT;
         explore_menu_entry(list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_ADD_ADDITIONAL_FILTER),
               EXPLORE_TYPE_ADDITIONALFILTER, explore_action_ok);
         explore_menu_entry(list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_SAVE_VIEW),
               EXPLORE_TYPE_VIEW, explore_action_ok_saveview);
         if (list->size)
            ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata)->action_sublabel =
               explore_action_sublabel_spacer;
      }

      first_list_entry = list->size;
      for (e = entries, eend = (entries ? entries + state->entries_size.count : NULL); e != eend; e++)
      {
         for (i = 0; i != view_levels; i++)
         {
            explore_string_t* eby = e->by[view_cats[i]];
            switch (view_op[i])
            {
               case EXPLORE_OP_EQUAL:
                  if (view_match[i] == eby)
                     continue;
                  if (view_use_split[i] && e->split)
                  {
                     explore_string_t** split = e->split;
                     do
                     {
                        if (*split == view_match[i])
                           break;
                     } while (*(++split));
                     if (*split)
                        continue;
                  }
                  goto SKIP_ENTRY;
               case EXPLORE_OP_MIN:
                  if (eby && eby->idx >= view_idx_min[i])
                     continue;
                  goto SKIP_ENTRY;
               case EXPLORE_OP_MAX:
                  if (eby && eby->idx <= view_idx_max[i])
                     continue;
                  goto SKIP_ENTRY;
               case EXPLORE_OP_RANGE:
                  if (eby && eby->idx >= view_idx_min[i]
                          && eby->idx <= view_idx_max[i])
                     continue;
                  goto SKIP_ENTRY;
            }
         }

         if (search_len && !compat_strcasestr_len(e->playlist_entry->label,
                  view_search, search_len))
            goto SKIP_ENTRY;

         if (is_filtered_category)
         {
            explore_string_t* str = e->by[current_cat];
            if (!str)
            {
               filtered_category_have_unknown = true;
               continue;
            }
            if (state->seen[str->idx / 8] & (1u << (str->idx % 8)))
               continue;
            state->seen[str->idx / 8] |= (1u << (str->idx % 8));
            explore_menu_entry(list, state, str->str,
                  EXPLORE_TYPE_FIRSTITEM + str->idx, explore_action_ok);
         }
#ifdef EXPLORE_SHOW_ORIGINAL_TITLE
         else if (e->original_title)
            explore_menu_entry(list, state, e->original_title,
                  EXPLORE_TYPE_FIRSTITEM + (e - entries), explore_action_ok);
#endif
         else
            explore_menu_entry(list, state, e->playlist_entry->label,
                  (unsigned)(EXPLORE_TYPE_FIRSTITEM + (e - entries)), explore_action_ok);
SKIP_ENTRY:;
      }

      if (is_filtered_category)
         qsort(list->list, list->size, sizeof(*list->list),
               explore_qsort_func_menulist);

      explore_append_title(state->title, sizeof(state->title),
            " (%u)", (unsigned)(list->size - first_list_entry));

      if (is_filtered_category && filtered_category_have_unknown)
      {
         if (list->size)
            ((menu_file_list_cbs_t*)list->list[list->size-1].actiondata)->action_sublabel =
               explore_action_sublabel_spacer;
         explore_menu_entry(list, state,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN),
               EXPLORE_TYPE_FILTERNULL, explore_action_ok);
      }


   }
   else
   {
      /* Content page of selected game */
      int pl_idx;
      const struct playlist_entry *pl_entry =
         state->entries[current_type - EXPLORE_TYPE_FIRSTITEM].playlist_entry;

      strlcpy(state->title, pl_entry->label, sizeof(state->title));

      for (pl_idx = 0; pl_idx != (int)state->playlists_size.count; pl_idx++)
      {
         menu_displaylist_info_t          info;
         const struct playlist_entry *pl_first = NULL;
         playlist_t                       *pl  =
            state->playlists[pl_idx];

         playlist_get_index(pl, 0, &pl_first);

         if (     (pl_entry <  pl_first)
               || (pl_entry >= pl_first + playlist_size(pl)))
            continue;

         /* Fake all the state so the content screen
          * and information screen think we're viewing via playlist */
         menu_displaylist_info_init(&info);
         playlist_set_cached_external(pl);
         menu->rpl_entry_selection_ptr = (unsigned)(pl_entry - pl_first);
         strlcpy(menu->deferred_path,
               pl_entry->path, sizeof(menu->deferred_path));
         info.list                     = list;
         menu_displaylist_ctl(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS, &info,
               settings);
         break;
      }
   }

   return (unsigned)list->size;
}

uintptr_t menu_explore_get_entry_icon(unsigned type)
{
   unsigned i;
   if (     !explore_state
         || !explore_state->show_icons
         || (type < EXPLORE_TYPE_FIRSTITEM))
      return 0;

   i = (type - EXPLORE_TYPE_FIRSTITEM);
   if (explore_state->show_icons == EXPLORE_ICONS_CONTENT)
   {
      if (i < explore_state->entries_size.count)
      {
         explore_string_t *system = explore_state->entries[i].by[EXPLORE_BY_SYSTEM];
         if (system && system->idx < explore_state->icons_size.count)
            return GFX_SURFACE_HANDLE(explore_state->icons[system->idx]);
      }
   }
   else if (explore_state->show_icons == EXPLORE_ICONS_SYSTEM_CATEGORY)
   {
      if (i < explore_state->icons_size.count)
         return GFX_SURFACE_HANDLE(explore_state->icons[i]);
   }
   return 0;
}

ssize_t menu_explore_get_entry_playlist_index(unsigned type,
      playlist_t **playlist, const struct playlist_entry **playlist_entry,
      menu_rows_t *list, size_t *list_pos, size_t *list_size)
{
   int              pl_idx;
   explore_entry_t* entry;

   if (     !explore_state
         || (type < EXPLORE_TYPE_FIRSTITEM)
         || (explore_state->show_icons != EXPLORE_ICONS_CONTENT))
      return -1;

   if (type - EXPLORE_TYPE_FIRSTITEM >= explore_state->entries_size.count)
      return -1;
   entry = &explore_state->entries[type - EXPLORE_TYPE_FIRSTITEM];
   if (!entry->playlist_entry)
      return -1;

   for (pl_idx = 0; pl_idx != (int)explore_state->playlists_size.count; pl_idx++)
   {
      const struct playlist_entry* pl_first = NULL;
      playlist_t *pl  = explore_state->playlists[pl_idx];

      playlist_get_index(pl, 0, &pl_first);

      if (     (entry->playlist_entry <  pl_first)
            || (entry->playlist_entry >= pl_first + playlist_size(pl)))
         continue;

      if (playlist)
         *playlist = pl;
      if (playlist_entry)
         *playlist_entry = entry->playlist_entry;
      explore_state->thumb_last = (size_t)pl_idx;

      /* correct numbers of list pos and list size */
      if (list && list_pos && list_size)
         while (*list_size && list->list[list->size-*list_size].type < EXPLORE_TYPE_FIRSTITEM)
            { (*list_size)--; (*list_pos)--; }

      /* Playlist needs to get cached for on-demand thumbnails */
      playlist_set_cached_external(pl);
      return (ssize_t)(entry->playlist_entry - pl_first);
   }
   return -1;
}

/* Explore holds each playlist it shows until it is freed. */
void menu_explore_push_thumbnail_match(playlist_t *playlist)
{
   size_t i;
   settings_t *settings;
   playlist_config_t *cfg;
   size_t count = explore_state ? explore_state->playlists_size.count : 0;

   /* Mostly the one its entry was just found in */
   if (     count && explore_state->thumb_last < count
         && explore_state->playlists[explore_state->thumb_last] == playlist)
      i = explore_state->thumb_last;
   else
   {
      for (i = 0; i < count; i++)
         if (explore_state->playlists[i] == playlist)
            break;
      if (i == count)
         return;
   }
   settings = config_get_ptr();
   /* An override skips the menu's handler: apply the rule first */
   gfx_thumbnail_results_set_other_regions(
         settings->bools.playlist_thumbnail_other_regions);
   if (explore_state->thumb_gen != gfx_thumbnail_results_generation())
   {
      if (explore_state->thumb_pushed)
         memset(explore_state->thumb_pushed, 0, count);
      explore_state->thumb_gen = gfx_thumbnail_results_generation();
   }
   if (     !explore_state->thumb_pushed
         && !(explore_state->thumb_pushed = (uint8_t*)calloc(count, 1)))
      return;
   if (explore_state->thumb_pushed[i])
      return;
   cfg = playlist_get_config(playlist);
   task_push_pl_thumbnail_match(cfg, playlist,
         settings->paths.directory_thumbnails,
         settings->paths.path_content_database,
         settings->bools.playlist_allow_non_png,
         settings->bools.playlist_thumbnail_other_regions);
   explore_state->thumb_pushed[i] = gfx_thumbnail_results_hold(cfg->path,
         GFX_THUMBNAIL_RESULTS_HOLD_EXPLORE);
}

ssize_t menu_explore_set_playlist_thumbnail(unsigned type,
      gfx_thumbnail_path_data_t *thumbnail_path_data)
{
   const char *db_name;
   explore_entry_t* entry;
   ssize_t playlist_index = -1;
   playlist_t *playlist   = NULL;

   if (     !explore_state
         || (type < EXPLORE_TYPE_FIRSTITEM)
         || (explore_state->show_icons != EXPLORE_ICONS_CONTENT))
      return -1;

   if (type - EXPLORE_TYPE_FIRSTITEM >= explore_state->entries_size.count)
      return -1;
   entry = &explore_state->entries[type - EXPLORE_TYPE_FIRSTITEM];
   if (!entry->by[EXPLORE_BY_SYSTEM])
      return -1;

   db_name = entry->by[EXPLORE_BY_SYSTEM]->str;
   if (db_name && *db_name)
      playlist_index = menu_explore_get_entry_playlist_index(
            type, &playlist, NULL, NULL, NULL, NULL);

   if (playlist_index >= 0 && playlist)
   {
      menu_explore_push_thumbnail_match(playlist);
      gfx_thumbnail_set_system(thumbnail_path_data, db_name, playlist);
      gfx_thumbnail_set_content_playlist(thumbnail_path_data,
            playlist, playlist_index);
      return playlist_index;
   }

   gfx_thumbnail_set_content_playlist(thumbnail_path_data, NULL, 0);
   return -1;
}

bool menu_explore_is_content_list(void)
{
   struct menu_state *menu_st    = menu_state_get_ptr();
   menu_list_t *menu_list        = menu_st->entries.list;
   menu_rows_t *menu_stack       = MENU_LIST_GET(menu_list, 0);
   if (explore_state)
      return (explore_state->show_icons == EXPLORE_ICONS_CONTENT);
   return explore_get_view_path(menu_st, menu_list, menu_stack) != NULL;
}

void menu_explore_context_init(void)
{
   if (explore_state)
      explore_load_icons(explore_state);
}

void menu_explore_context_deinit(void)
{
   if (explore_state)
      explore_unload_icons(explore_state);
}

void menu_explore_free_state(explore_state_t *state)
{
   unsigned i;
   if (!state)
      return;
   for (i = 0; i != EXPLORE_CAT_COUNT; i++)
      RETRO_ARRAY_FREE(state->by[i], state->by_size[i]);

   RETRO_ARRAY_FREE(state->entries, state->entries_size);

   for (i = 0; i != state->playlists_size.count; i++)
      playlist_free(state->playlists[i]);
   RETRO_ARRAY_FREE(state->playlists, state->playlists_size);
   free(state->thumb_pushed);

   explore_unload_icons(state);
   free(state->seen);
   RETRO_ARRAY_FREE(state->icons, state->icons_size);

   ex_arena_free(&state->arena);
}

void menu_explore_free(void)
{
   if (!explore_state)
      return;

   menu_explore_free_state(explore_state);
   free(explore_state);
   explore_state = NULL;
   gfx_thumbnail_results_release(GFX_THUMBNAIL_RESULTS_HOLD_EXPLORE);
}

void menu_explore_set_state(explore_state_t *state)
{
   if (!state)
      return;

   if (explore_state)
      menu_explore_free();

   /* needs to be done now on the main thread */
   explore_load_icons(state);

   explore_state = state;
}
