/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#ifndef __MENU_ENTRIES_H__
#define __MENU_ENTRIES_H__

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include <encodings/utf.h>
#include <retro_inline.h>
#include "menu_rows.h"

#include "menu_setting.h"
#include "menu_input.h"
#include "menu_displaylist.h"

RETRO_BEGIN_DECLS

#define MENU_LABEL_MAX_LENGTH 1024

#define MENU_SEARCH_FILTER_MAX_TERMS  8
#define MENU_SEARCH_FILTER_MAX_LENGTH 64

#define MENU_ENTRY_INITIALIZE(entry) \
   entry.path               = ""; \
   entry.path_buffer        = NULL; \
   entry.label              = ""; \
   entry.rich_label         = NULL; \
   entry.sublabel           = ""; \
   entry.sublabel_buffer    = NULL; \
   entry.value              = ""; \
   entry.value_buffer       = NULL; \
   entry.enum_idx           = MSG_UNKNOWN; \
   entry.entry_idx          = 0; \
   entry.idx                = 0; \
   entry.type               = 0; \
   entry.dropdown_id        = MSG_UNKNOWN; \
   entry.file_metadata      = false; \
   entry.bind_key           = 0; \
   entry.setting_type       = 0; \
   entry.spacing            = 0; \
   entry.flags              = 0

enum menu_list_type
{
   MENU_LIST_PLAIN = 0,
   MENU_LIST_HORIZONTAL,
   MENU_LIST_TABS
};

enum menu_entry_flags
{
   MENU_ENTRY_FLAG_PATH_ENABLED       = (1 << 0),
   MENU_ENTRY_FLAG_LABEL_ENABLED      = (1 << 1),
   MENU_ENTRY_FLAG_VALUE_ENABLED      = (1 << 3),
   MENU_ENTRY_FLAG_CHECKED            = (1 << 5),
   MENU_ENTRY_FLAG_BASELINE_ENABLED   = (1 << 6),
   MENU_ENTRY_FLAG_BASELINE_DIFFERS   = (1 << 7)
};

typedef struct menu_ctx_list
{
   const char  *path;
   /* Borrowed from the menu stack, not owned; see
    * menu_entries_append(). */
   const char  *fullpath;
   const char  *label;
   menu_rows_t *list;
   void        *entry;
   size_t idx;
   size_t list_size;
   unsigned entry_type;
   unsigned action;
   enum menu_list_type type;
} menu_ctx_list_t;

typedef struct menu_search_terms
{
   /* The selection each term was entered at, restored when
    * that term is removed */
   size_t selection[MENU_SEARCH_FILTER_MAX_TERMS];
   uint8_t size;
   uint8_t term_bytes[MENU_SEARCH_FILTER_MAX_TERMS];
   bool settings_scope;
   char terms[MENU_SEARCH_FILTER_MAX_TERMS][MENU_SEARCH_FILTER_MAX_LENGTH];
} menu_search_terms_t;

/* Record the byte count after clipping at a UTF-8 boundary. */
static INLINE void menu_search_set_term(menu_search_terms_t *search,
      size_t index, const char *term)
{
   search->term_bytes[index] = (uint8_t)utf8cpy(search->terms[index],
         MENU_SEARCH_FILTER_MAX_LENGTH, term, MENU_SEARCH_FILTER_MAX_LENGTH);
}

/* Scratch for consumers that need both a represented path and a value. */
struct menu_row_text
{
   char path[NAME_MAX_LENGTH];
   char value[NAME_MAX_LENGTH];
};

/* Consumer-owned output for generated text and row metadata.
 * Draw callers may also borrow the resolver's returned path. */
struct menu_row_view
{
   const char *path;
   const char *value;
   /* Optional NAME_MAX_LENGTH outputs. Metadata-only callers omit both. */
   char *path_buffer;
   char *value_buffer;
   const char *label; /* Borrowed until the list changes. */
   /* Optional writable title storage, MENU_LABEL_MAX_LENGTH bytes. */
   char *rich_label;
   const char *sublabel;
   /* Supply MENU_LABEL_MAX_LENGTH bytes to request a sublabel.
    * Read sublabel afterwards: live draws may borrow catalog text. */
   char *sublabel_buffer;
   size_t entry_idx;
   unsigned idx;
   unsigned type;
   unsigned spacing;
   enum msg_hash_enums enum_idx;
   uint8_t setting_type;
   uint8_t flags;
   bool file_metadata;
   uint8_t dropdown_count;
   uint32_t bind_key; /* Draw-only symbol bytes: keyboard, mouse, axis. */
   enum msg_hash_enums dropdown_id;
   unsigned dropdown_value;
   float shader_fraction; /* Negative for fixed shader rows. */
};

/* An action can replace the source list while its callback still uses
 * the label. Only these callers need a stable copy. */
void menu_entry_keep_label(struct menu_row_view *entry,
      char storage[MENU_LABEL_MAX_LENGTH]);

/* Only real message IDs are stored here. MSG_DUMMY forces enum width. */
typedef char menu_cbs_id_range_check[(MSG_LAST <= 0xffffu) ? 1 : -1];

typedef struct menu_file_list_cbs
{
   rarch_setting_t *setting;
   int (*action_deferred_push)(menu_displaylist_info_t *info);
   int (*action_select)(struct menu_row_view *entry, size_t idx);
   int (*action_get_title)(const char *path, const char *label,
         unsigned type, char *s, size_t len);
   int (*action_ok)(const char *path, const char *label, unsigned type,
         size_t idx, size_t entry_idx);
   int (*action_cancel)(const char *path, const char *label, unsigned type,
         size_t idx);
   int (*action_scan)(const char *path, const char *label, unsigned type,
         size_t idx);
   int (*action_start)(const char *path, const char *label, unsigned type,
         size_t idx, size_t entry_idx);
   /* @payload holds one or more local paths, one drop. 0 accepts,
    * -1 refuses. action_drag only reports a hover; it must not act
    * on @payload. */
   int (*action_drag)(const char *path, const char *label, unsigned type,
         size_t idx, size_t entry_idx, const char *first_path, size_t count);
   int (*action_drop)(const char *path, const char *label, unsigned type,
         size_t idx, size_t entry_idx, const char *first_path, size_t count);
   int (*action_info)(unsigned type,  const char *label);
   int (*action_left)(unsigned type, const char *label, bool wraparound);
   int (*action_right)(unsigned type, const char *label, bool wraparound);
   int (*action_label)(menu_rows_t *list,
         unsigned type, unsigned i,
         const char *label, const char *path,
         char *s, size_t len);
   int (*action_sublabel)(menu_rows_t *list,
         unsigned type, unsigned i,
         const char *label, const char *path,
         char *s, size_t len);
   size_t (*action_get_value)(menu_rows_t* list,
         unsigned *w, unsigned type, unsigned i,
         const char *label, char *s, size_t len,
         const char *path,
         char *s2, size_t len2);
   /* Lazily allocated; NULL until a search term is actually pushed.
    * Held by value this was 520 of the struct's 656 bytes, carried by
    * every entry of every list, while only one cbs in the whole menu
    * can ever be asked for it -- menu_entries_search_get_terms_internal()
    * reads it from the top entry of the menu stack and nowhere else.
    * Freed by menu_entries_cbs_free(), which menu_rows_t dispatches to
    * through its actiondata_free hook. */
   /* Stack frames own search terms. File rows instead keep the compact
    * display value of the sort key, never a pointer into a finished walk. */
   union
   {
      menu_search_terms_t *search;
      uint32_t file_value;
      size_t binding_refs; /* shared playlist and dropdown rows */
   } data;
   uint16_t enum_idx;
   /* Description ID for the table-driven sublabel handler. */
   uint16_t sublabel_enum;
   unsigned shared_binding : 1;
   unsigned checked : 1;
   unsigned action_ok_full_path : 1;
   unsigned file_refs : 7; /* shared metadata rows use data.file_value */
   unsigned file_unit : 4; /* 0 = stack/ordinary, 1 = date, 2..8 = B..EiB */
   unsigned file_extension_state : 2; /* enum menu_file_browser_extension_state */
   unsigned file_stem_len : 16; /* bytes in the immutable row path, 0 if uncached */
} menu_file_list_cbs_t;

/* Type in the active selection list, or zero for a missing row. */
unsigned menu_entries_get_type(size_t index);

#ifdef HAVE_LIBRETRODB
bool menu_entries_explore_is_quick_menu(void);
#endif

size_t menu_entries_get_title(char *s, size_t len);

void menu_entries_get_core_title(char *title_msg, size_t title_msg_len);

void menu_entries_get_last_stack(const char **path, const char **label,
      unsigned *file_type, enum msg_hash_enums *enum_idx, size_t *entry_idx);

void menu_entries_pop_stack(size_t *ptr, size_t idx, bool animate);

void menu_entries_flush_stack(const char *needle, unsigned final_type);

void menu_entries_prepend(menu_rows_t *list,
      const char *path, const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type, size_t directory_ptr, size_t entry_idx);

/* Playlist bindings are shared. Keep per-game data on the list entry. */
bool menu_entries_append_playlist(menu_rows_t *list,
      const char *title, const char *content_path, size_t entry_idx);

/* Setting dropdowns only. Pass selected for any row that will be
 * checked. Other rows may share callbacks and must not mutate them. */
bool menu_entries_append_option(menu_rows_t *list,
      const char *path, const char *label, unsigned type,
      size_t directory_ptr, size_t entry_idx, bool selected);

bool menu_entries_append_named_setting(menu_rows_t *list, const char *path,
      const char *name, unsigned type, rarch_setting_t *resolved);

bool menu_entries_append(menu_rows_t *list,
      const char *path, const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type, size_t directory_ptr, size_t entry_idx,
      rarch_setting_t *setting);

/* Return the number of action rows appended (zero or one). */
unsigned menu_entries_append_action(menu_rows_t *list,
      enum msg_hash_enums value, const char *label, enum msg_hash_enums id);

/* Return the number of information rows appended (zero or one). */
unsigned menu_entries_append_info(menu_rows_t *list, const char *path,
      enum msg_hash_enums id, size_t entry_idx);

/* Select the new row only on success. Unchecked rows may share
 * callbacks and must not mutate them. Return zero or one added row. */
unsigned menu_entries_append_dropdown(menu_rows_t *list,
      const char *path, const char *label, enum msg_hash_enums id,
      unsigned type, size_t directory_ptr, size_t entry_idx, bool selected);

/* Nonempty path already belongs to this list's string store. */
unsigned menu_entries_append_dropdown_stored(menu_rows_t *list,
      char *path, const char *label, enum msg_hash_enums id,
      unsigned type, size_t directory_ptr, size_t entry_idx, bool selected);

/* Shared rows detach for individual hints. owned_path transfers on success.
 * A nonzero badge packs the unit into the top four bits and the displayed
 * size or calendar date into the remaining 28 bits. */
bool menu_entries_append_file(menu_rows_t *list, const char *path,
      char *owned_path, enum msg_hash_enums id, unsigned type, bool share,
      unsigned stem_len, unsigned badge);

/* As menu_entries_append(), but a non-empty heap @path is handed to
 * the list rather than copied; on false it stays the caller's. A path
 * already in the list's own or borrowed string store stays there. */
bool menu_entries_append_owned(menu_rows_t *list,
      char *path, const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type, size_t directory_ptr,
      size_t entry_idx, rarch_setting_t *setting);

bool menu_entries_clear(menu_rows_t *list);

bool menu_entries_search_pop(size_t *selection);

menu_search_terms_t *menu_entries_search_get_terms(void);

/* menu_rows_t::actiondata_free hook for menu-owned lists. */
void menu_entries_cbs_free(void *actiondata);

void menu_entries_file_hint_pair(struct menu_row *item, struct menu_row *first);

/* Convenience function: Appends list of current
 * search terms to specified string */
void menu_entries_search_append_terms_string(char *s, size_t len);

/* Accept the byte count from strlcpy or utf8cpy. A truncated
 * strlcpy result leaves no room for search terms. */
void menu_entries_search_append_terms_len(char *s, size_t len, size_t used);

/* Searches current menu list for specified 'needle'
 * string. If string is found, returns true and sets
 * 'idx' to the matching list entry index. */
bool menu_entries_list_search(const char *needle, size_t *idx);

/* Menu entry interface -
 *
 * This provides an abstraction of the currently displayed
 * menu.
 *
 * It is organized into an event-based system where the UI companion
 * calls this functions and RetroArch responds by changing the global
 * state (including arranging for these functions to return different
 * values).
 *
 * Its only interaction back to the UI is to arrange for
 * notify_list_loaded on the UI companion.
 */
/* A remembered @selection for @list: @selection while it is inside the
 * list, or while the list is a placeholder ("Loading", Explore
 * initialising) that a finished background read replaces, since it
 * belongs to the full list; otherwise the list's last entry. */
size_t menu_entries_restorable_selection(const menu_rows_t *list,
      size_t selection);

void menu_entry_get(struct menu_row_view *entry, size_t stack_idx,
      size_t i, void *userdata, bool use_representation);

/* Borrow a standard file badge and its column count. The standard
 * parent row returns an empty badge. NULL requires the value callback. */
const char *menu_cbs_get_file_badge(const struct menu_row *item, unsigned *width);

/* Resolve a live row and return its display path. This may borrow the
 * list's string instead of filling entry->path. Consume before the next
 * entry or list mutation. Actions and snapshots must use menu_entry_get. */
const char *menu_entry_get_draw(struct menu_row_view *entry, size_t i, menu_rows_t *list);

void menu_entry_get_dropdown_preview(struct menu_row_view *entry, size_t i, const menu_rows_t *list);

/* Resolve only the visible title. An empty rich label requests the
 * represented path. Consume before reusing the view or changing the list. */
const char *menu_entry_title(struct menu_row_view *entry, size_t i,
      menu_rows_t *list, char title[MENU_LABEL_MAX_LENGTH], char path[NAME_MAX_LENGTH]);

/* Caption-only draw of a list whose paths are already display text.
 * Borrows the live path unless PATH_ENABLED requests generated text.
 * Consume before the next entry or list mutation, as with get_draw. */
const char *menu_entry_get_caption(struct menu_row_view *entry, size_t i, menu_rows_t *list);

size_t menu_file_browser_stem_length(const char *path, menu_file_list_cbs_t *cbs);

int menu_entry_action(
      struct menu_row_view *entry, size_t i, enum menu_action action);

/* Main thread only, outside platform event dispatch:
 * a drop may reinitialise the drivers. */
int menu_entry_drag(size_t i, const char *first_path, size_t count);

int menu_entry_drop(size_t i, const char *first_path, size_t count);

RETRO_END_DECLS

#endif
