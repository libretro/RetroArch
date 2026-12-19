/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>

#include <compat/strl.h>
#include <compat/strcasestr.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../configuration.h"
#include "../../msg_hash.h"
#include "../../command.h"
#include "../../paths.h"
#include "../../retroarch.h"
#include "../../runloop.h"
#include "../../cheat_manager.h"

#include "companion_cheats.h"

#ifdef HAVE_CHEATS

/* What a cheat was when the list was first seen here: taken on its
 * first change from here. Its text is the cheat's own, lent, until a
 * change from here replaces it; then the old text moves here. */
typedef struct companion_cheat_snap
{
   struct item_cheat c;
   bool own_desc;
   bool own_code;
   bool fresh;          /* added here: nothing to go back to */
} companion_cheat_snap_t;

static companion_cheat_snap_t *cc_snap = NULL;
static unsigned *cc_view               = NULL;
static size_t cc_snap_n                = 0;
static size_t cc_snap_cap              = 0;
static size_t cc_view_n                = 0;
static size_t cc_view_cap              = 0;
static unsigned cc_known_gen           = 0; /* the list as left here */
static unsigned cc_view_gen            = 0;
static unsigned cc_seen_gen            = 0;
static unsigned cc_seen_match_gen      = 0;
static char cc_filter[256]             = {0};
static bool cc_known                   = false;
static bool cc_view_built              = false;
static bool cc_hex                     = false;

static cheat_manager_t *cc_st(void)
{
   return &cheat_manager_state;
}

static bool cc_valid(size_t i)
{
   return cheat_manager_state.cheats && i < cheat_manager_state.size;
}

static void cc_snaps_drop(void)
{
   size_t i;
   for (i = 0; i < cc_snap_n; i++)
   {
      if (cc_snap[i].own_desc)
         free(cc_snap[i].c.desc);
      if (cc_snap[i].own_code)
         free(cc_snap[i].c.code);
   }
   cc_snap_n = 0;
}

/* A list changed elsewhere is a new one: what it was starts over */
static void cc_sync(void)
{
   if (!cc_known || cheat_manager_state.gen != cc_known_gen)
      cc_snaps_drop();
   cc_known     = true;
   cc_known_gen = cheat_manager_state.gen;
}

/* After a change from here: neither a new list nor news to tell */
static void cc_commit(void)
{
   cc_known_gen = cheat_manager_state.gen;
   cc_seen_gen  = cheat_manager_state.gen;
}

static companion_cheat_snap_t *cc_snap_of(unsigned uid)
{
   size_t i;
   for (i = 0; i < cc_snap_n; i++)
      if (cc_snap[i].c.uid == uid)
         return &cc_snap[i];
   return NULL;
}

static companion_cheat_snap_t *cc_snap_new(void)
{
   if (cc_snap_n == cc_snap_cap)
   {
      size_t cap = cc_snap_cap ? cc_snap_cap * 2 : 16;
      companion_cheat_snap_t *p = (companion_cheat_snap_t*)realloc(
            cc_snap, cap * sizeof(*p));
      if (!p)
         return NULL;
      cc_snap     = p;
      cc_snap_cap = cap;
   }
   memset(&cc_snap[cc_snap_n], 0, sizeof(*cc_snap));
   return &cc_snap[cc_snap_n++];
}

/* Before cheat @i changes from here */
static void cc_touch(size_t i)
{
   companion_cheat_snap_t *s;
   const struct item_cheat *c = &cheat_manager_state.cheats[i];
   if (cc_snap_of(c->uid) || !(s = cc_snap_new()))
      return;
   s->c = *c;
}

static void cc_mark_fresh(size_t i)
{
   companion_cheat_snap_t *s;
   if (cc_valid(i) && (s = cc_snap_new()))
   {
      s->c.uid = cheat_manager_state.cheats[i].uid;
      s->fresh = true;
   }
}

static bool cc_same_text(const char *a, const char *b)
{
   return a == b || !strcmp(a ? a : "", b ? b : "");
}

static bool cc_same(const struct item_cheat *a, const struct item_cheat *b)
{
   return a->state                     == b->state
      && a->handler                   == b->handler
      && a->memory_search_size        == b->memory_search_size
      && a->cheat_type                == b->cheat_type
      && a->value                     == b->value
      && a->address                   == b->address
      && a->address_mask              == b->address_mask
      && a->big_endian                == b->big_endian
      && a->repeat_count              == b->repeat_count
      && a->repeat_add_to_value       == b->repeat_add_to_value
      && a->repeat_add_to_address     == b->repeat_add_to_address
      && a->rumble_type               == b->rumble_type
      && a->rumble_value              == b->rumble_value
      && a->rumble_port               == b->rumble_port
      && a->rumble_primary_strength   == b->rumble_primary_strength
      && a->rumble_primary_duration   == b->rumble_primary_duration
      && a->rumble_secondary_strength == b->rumble_secondary_strength
      && a->rumble_secondary_duration == b->rumble_secondary_duration
      && cc_same_text(a->desc, b->desc)
      && cc_same_text(a->code, b->code);
}

static bool cc_reset(size_t i)
{
   struct item_cheat *c = &cheat_manager_state.cheats[i];
   companion_cheat_snap_t *s = cc_snap_of(c->uid);
   unsigned idx              = c->idx;
   char *desc                = c->desc;
   char *code                = c->code;
   if (!s || s->fresh || cc_same(c, &s->c))
      return false;
   /* the text it had comes back from the snapshot, which lends it again */
   if (s->own_desc)
   {
      free(desc);
      desc        = s->c.desc;
      s->own_desc = false;
   }
   if (s->own_code)
   {
      free(code);
      code        = s->c.code;
      s->own_code = false;
   }
   *c          = s->c;
   c->desc     = desc;
   c->code     = code;
   c->idx      = idx;
   cheat_manager_state.gen++;
   return true;
}

/* @fmt as the menu words it, with @a and @b where its conversions
 * ask; a translation with other conversions is shown as it is */
static size_t cc_format(char *s, size_t len, const char *fmt,
      const char *want, unsigned a, unsigned b)
{
   const char *p;
   const char *w = want;
   for (p = fmt; (p = strchr(p, '%')); p += 2)
   {
      if (p[1] == '%')
         continue;
      if (!*w || p[1] != *w++)
         return strlcpy(s, fmt, len);
   }
   if (*w)
      return strlcpy(s, fmt, len);
   return (size_t)snprintf(s, len, fmt, a, b);
}

static bool cc_parse(const char *text, bool hex, unsigned *value)
{
   char *end;
   unsigned long v;
   while (text && (*text == ' ' || *text == '\t'))
      text++;
   if (string_is_empty(text))
      return false;
   errno = 0;
   v     = strtoul(text, &end, hex ? 16 : 0);
   while (*end == ' ' || *end == '\t')
      end++;
   /* "262 (0x106)": the number shown with its hexadecimal */
   if (*end == '(')
      end += strlen(end);
   if (errno || end == text || *end || v > 0xFFFFFFFFul)
      return false;
   *value = (unsigned)v;
   return true;
}

/* --- State ---------------------------------------------------------- */

bool companion_cheats_available(void)
{
   return true;
}

static void cc_view_fresh(void)
{
   size_t i;
   cheat_manager_t *st = cc_st();
   size_t n            = st->cheats ? st->size : 0;
   if (cc_view_built && cc_view_gen == st->gen)
      return;
   cc_view_built = true;
   cc_view_gen   = st->gen;
   cc_view_n     = n;
   if (!*cc_filter)
      return;
   if (n > cc_view_cap)
   {
      unsigned *p = (unsigned*)realloc(cc_view, n * sizeof(*p));
      if (!p)
      {
         cc_view_n = 0;
         return;
      }
      cc_view     = p;
      cc_view_cap = n;
   }
   cc_view_n = 0;
   for (i = 0; i < n; i++)
      if (st->cheats[i].desc && compat_strcasestr(st->cheats[i].desc, cc_filter))
         cc_view[cc_view_n++] = (unsigned)i;
}

size_t companion_cheats_view(const char *filter)
{
   if (filter && strcmp(filter, cc_filter))
   {
      strlcpy(cc_filter, filter, sizeof(cc_filter));
      cc_view_built = false;
   }
   cc_view_fresh();
   return cc_view_n;
}

size_t companion_cheats_view_cheat(size_t row)
{
   cc_view_fresh();
   if (row >= cc_view_n)
      return (size_t)-1;
   return *cc_filter ? cc_view[row] : row;
}

void companion_cheats_status(companion_cheats_status_t *out)
{
   settings_t *settings  = config_get_ptr();
   cheat_manager_t *st   = cc_st();
   const char *core_path = path_get(RARCH_PATH_CORE);
   cc_view_fresh();
   out->rows        = cc_view_n;
   out->matches     = (st->prev_memory_buf && st->matches) ? st->num_matches : 0;
   out->search_size = st->search_bit_size;
   out->flags       = 0;
   if (settings && settings->bools.apply_cheats_after_load)
      out->flags   |= COMPANION_CHEATS_F_APPLY_AFTER_LOAD;
   if (settings && settings->bools.apply_cheats_after_toggle)
      out->flags   |= COMPANION_CHEATS_F_APPLY_AFTER_TOGGLE;
   if (st->big_endian)
      out->flags   |= COMPANION_CHEATS_F_BIG_ENDIAN;
   if (cc_hex)
      out->flags   |= COMPANION_CHEATS_F_HEX;
   if (st->prev_memory_buf && st->matches)
      out->flags   |= COMPANION_CHEATS_F_SEARCHING;
   if (!*cc_filter)
      out->flags   |= COMPANION_CHEATS_F_MOVABLE;
   if (     core_path && *core_path
         && retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path))
      out->flags   |= COMPANION_CHEATS_F_CORE;
}

void companion_cheats_set_flag(unsigned flag, bool on)
{
   settings_t *settings = config_get_ptr();
   switch (flag)
   {
      case COMPANION_CHEATS_F_APPLY_AFTER_LOAD:
         if (settings)
            settings->bools.apply_cheats_after_load = on;
         break;
      case COMPANION_CHEATS_F_APPLY_AFTER_TOGGLE:
         if (settings)
            settings->bools.apply_cheats_after_toggle = on;
         break;
      case COMPANION_CHEATS_F_BIG_ENDIAN:
         cc_st()->big_endian = on;
         break;
      case COMPANION_CHEATS_F_HEX:
         cc_hex = on;
         break;
      default:
         break;
   }
}

unsigned companion_cheats_changes(void)
{
   unsigned what       = 0;
   cheat_manager_t *st = cc_st();
   if (st->gen != cc_seen_gen)
      what |= COMPANION_CHEATS_CHANGED_LIST;
   if (st->match_gen != cc_seen_match_gen)
      what |= COMPANION_CHEATS_CHANGED_MATCHES;
   cc_seen_gen       = st->gen;
   cc_seen_match_gen = st->match_gen;
   return what;
}

size_t companion_cheats_text(enum companion_cheats_text which,
      char *s, size_t len)
{
   cheat_manager_t *st = cc_st();
   unsigned n          = (st->prev_memory_buf && st->matches) ? st->num_matches : 0;
   const char *file;
   size_t _len;
   if (!s || !len)
      return 0;
   switch (which)
   {
      case COMPANION_CHEATS_TEXT_FILE:
         file = cheat_manager_get_current_file();
         _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_CURRENT), len);
         if (!string_is_empty(file) && _len + 1 < len)
         {
            s[_len++] = ' ';
            _len     += strlcpy(s + _len, path_basename(file), len - _len);
         }
         return _len;
      case COMPANION_CHEATS_TEXT_MATCHES:
         return cc_format(s, len, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_CHEATS_MATCHES), "u", n, 0);
      case COMPANION_CHEATS_TEXT_ADD_ALL:
         return cc_format(s, len, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CHEAT_ADD_MATCHES), "u", n, 0);
   }
   *s = '\0';
   return 0;
}

bool companion_cheats_row(size_t i, companion_cheats_row_t *row)
{
   size_t n;
   const struct item_cheat *c;
   companion_cheat_snap_t *s;
   if (!cc_valid(i))
      return false;
   cc_sync();
   c              = &cheat_manager_state.cheats[i];
   row->desc      = c->desc ? c->desc : "";
   row->code      = (c->handler != CHEAT_HANDLER_TYPE_RETRO && c->code) ? c->code : "";
   row->enabled   = c->state;
   s              = cc_snap_of(c->uid);
   row->can_reset = s && !s->fresh && !cc_same(c, &s->c);
   if (c->handler == CHEAT_HANDLER_TYPE_RETRO)
      snprintf(row->location, sizeof(row->location), "0x%X", c->address);
   else
   {
      /* the first of the codes a "+" joins */
      n = strcspn(row->code, "+ ");
      if (n >= sizeof(row->location))
         n = sizeof(row->location) - 1;
      memcpy(row->location, row->code, n);
      row->location[n] = '\0';
   }
   return true;
}

/* --- Actions -------------------------------------------------------- */

const char *companion_cheats_action_label(enum companion_cheats_action what)
{
   static const unsigned labels[COMPANION_CHEATS_ACTION_COUNT] = {
      MENU_ENUM_LABEL_VALUE_CHEAT_FILE_LOAD,
      MENU_ENUM_LABEL_VALUE_CHEAT_FILE_LOAD_APPEND,
      MENU_ENUM_LABEL_VALUE_CHEAT_FILE_SAVE_AS,
      MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_TOP,
      MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_BOTTOM,
      MENU_ENUM_LABEL_VALUE_CHEAT_DELETE_ALL,
      MENU_ENUM_LABEL_VALUE_CHEAT_RELOAD_CHEATS,
      MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_AFTER,
      MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_BEFORE,
      MENU_ENUM_LABEL_VALUE_CHEAT_COPY_AFTER,
      MENU_ENUM_LABEL_VALUE_CHEAT_COPY_BEFORE,
      MENU_ENUM_LABEL_VALUE_CHEAT_DELETE,
      MENU_ENUM_LABEL_VALUE_QT_RESET,
      MENU_ENUM_LABEL_VALUE_CHEAT_STATE,
      MENU_ENUM_LABEL_VALUE_QT_MOVE_UP,
      MENU_ENUM_LABEL_VALUE_QT_MOVE_DOWN,
      MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_CHANGES
   };
   if ((unsigned)what >= COMPANION_CHEATS_ACTION_COUNT)
      return "";
   return msg_hash_to_str((enum msg_hash_enums)labels[what]);
}

bool companion_cheats_browse_dir(char *dir, size_t len)
{
   const char *d;
   settings_t *settings = config_get_ptr();
   if (!dir || !len)
      return false;
   *dir = '\0';
   if (!settings)
      return false;
   d = cheat_manager_browse_dir(settings->paths.path_cheat_database,
         settings->paths.path_cheat_user,
         cheat_manager_user_dir_active(settings->paths.path_cheat_database,
            settings->paths.path_cheat_user));
   if (string_is_empty(d))
      return false;
   strlcpy(dir, d, len);
   return true;
}

static bool cc_manage(enum companion_cheats_action what, const char *arg,
      settings_t *settings)
{
   bool ok = false;
   switch (what)
   {
      case COMPANION_CHEATS_LOAD_REPLACE:
      case COMPANION_CHEATS_LOAD_APPEND:
         if (string_is_empty(arg))
            return false;
         if (what == COMPANION_CHEATS_LOAD_REPLACE)
            cheat_manager_state_free();
         ok = cheat_manager_load(arg, what == COMPANION_CHEATS_LOAD_APPEND);
         break;
      case COMPANION_CHEATS_SAVE_AS:
         if (string_is_empty(arg))
            return false;
         /* a path from a save panel, or a name for the cheat folder */
         if (path_is_absolute(arg))
            return cheat_manager_save(arg, NULL, true);
         return cheat_manager_save_as(arg,
               settings->paths.path_cheat_database,
               settings->paths.path_cheat_user);
      case COMPANION_CHEATS_ADD_TOP:
         if ((ok = cheat_manager_insert(0, (unsigned)-1,
                     CHEAT_HANDLER_TYPE_EMU)))
            cc_mark_fresh(0);
         return ok;
      case COMPANION_CHEATS_ADD_BOTTOM:
         ok = cheat_manager_insert(cheat_manager_get_size(), (unsigned)-1,
               CHEAT_HANDLER_TYPE_EMU);
         if (ok)
            cc_mark_fresh(cheat_manager_get_size() - 1);
         return ok;
      case COMPANION_CHEATS_DELETE_ALL:
         cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
         return true;
      case COMPANION_CHEATS_RELOAD_GAME:
         cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
         cheat_manager_load_game_specific_cheats(
               settings->paths.path_cheat_database,
               settings->paths.path_cheat_user);
         ok = true;
         break;
      default:
         return false;
   }
   /* a new list is the baseline */
   cc_snaps_drop();
   if (ok && cheat_manager_state.size && settings->bools.apply_cheats_after_load)
      command_event(CMD_EVENT_CHEATS_APPLY, NULL);
   return ok;
}

static bool cc_row_action(enum companion_cheats_action what, size_t i,
      settings_t *settings)
{
   unsigned at = (unsigned)i;
   if (!cc_valid(i))
      return false;
   switch (what)
   {
      case COMPANION_CHEATS_ADD_AFTER:
      case COMPANION_CHEATS_ADD_BEFORE:
      case COMPANION_CHEATS_COPY_AFTER:
      case COMPANION_CHEATS_COPY_BEFORE:
         if (what == COMPANION_CHEATS_ADD_AFTER || what == COMPANION_CHEATS_COPY_AFTER)
            at++;
         if (!cheat_manager_insert(at,
                  (what == COMPANION_CHEATS_COPY_AFTER
                   || what == COMPANION_CHEATS_COPY_BEFORE) ? (unsigned)i : (unsigned)-1,
                  CHEAT_HANDLER_TYPE_EMU))
            return false;
         cc_mark_fresh(at);
         return true;
      case COMPANION_CHEATS_REMOVE:
         return cheat_manager_remove(at);
      case COMPANION_CHEATS_RESET:
         return cc_reset(i);
      case COMPANION_CHEATS_TOGGLE:
         cc_touch(i);
         cheat_manager_toggle_index(settings->bools.apply_cheats_after_toggle,
               settings->bools.notification_show_cheats_applied, at);
         return true;
      case COMPANION_CHEATS_MOVE_UP:
         return at > 0 && cheat_manager_move(at, at - 1);
      case COMPANION_CHEATS_MOVE_DOWN:
         return cheat_manager_move(at, at + 1);
      default:
         break;
   }
   return false;
}

bool companion_cheats_action(enum companion_cheats_action what,
      size_t cheat, const char *arg)
{
   bool ok;
   settings_t *settings = config_get_ptr();
   if (!settings)
      return false;
   if (what == COMPANION_CHEATS_APPLY)
   {
      command_event(CMD_EVENT_CHEATS_APPLY, NULL);
      return true;
   }
   cc_sync();
   if (what <= COMPANION_CHEATS_MANAGE_LAST)
      ok = cc_manage(what, arg, settings);
   else
      ok = cc_row_action(what, cheat, settings);
   cc_commit();
   return ok;
}

bool companion_cheats_move(size_t from, size_t to)
{
   bool ok;
   if (*cc_filter || !cc_valid(from) || !cc_valid(to))
      return false;
   cc_sync();
   ok = cheat_manager_move((unsigned)from, (unsigned)to);
   cc_commit();
   return ok;
}

/* --- One cheat's fields --------------------------------------------- */

bool companion_cheats_field(size_t i, enum companion_cheat_field field,
      companion_cheat_field_info_t *info)
{
   companion_cheat_field_info_t f;
   const struct item_cheat *c;
   bool retro;
   unsigned size;
   if (!cc_valid(i))
      return false;
   c     = &cheat_manager_state.cheats[i];
   retro = c->handler == CHEAT_HANDLER_TYPE_RETRO;
   if (field == COMPANION_CHEAT_CODE ? retro
         : (field > COMPANION_CHEAT_CODE && !retro))
      return false;
   if (field == COMPANION_CHEAT_BIT_POSITION && c->memory_search_size >= 3)
      return false;
   if (!info)
      return field < COMPANION_CHEAT_FIELD_COUNT;
   memset(&f, 0, sizeof(f));
   f.kind = COMPANION_CHEAT_KIND_NUMBER;
   size   = cheat_manager_get_state_search_size(c->memory_search_size > 5
         ? 3 : c->memory_search_size);
   switch (field)
   {
      case COMPANION_CHEAT_DESC:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_DESC;
         f.kind  = COMPANION_CHEAT_KIND_TEXT;
         break;
      case COMPANION_CHEAT_HANDLER:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_HANDLER;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.min   = CHEAT_HANDLER_TYPE_EMU;
         f.max   = CHEAT_HANDLER_TYPE_RETRO;
         f.flags = COMPANION_CHEAT_FIELD_RELAYOUT;
         break;
      case COMPANION_CHEAT_CODE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_CODE;
         f.kind  = COMPANION_CHEAT_KIND_TEXT;
         break;
      case COMPANION_CHEAT_SEARCH_SIZE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_MEMORY_SEARCH_SIZE;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.max   = 5;
         f.flags = COMPANION_CHEAT_FIELD_RELAYOUT;
         break;
      case COMPANION_CHEAT_TYPE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_TYPE;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.min   = CHEAT_TYPE_DISABLED;
         f.max   = CHEAT_TYPE_RUN_NEXT_IF_GT;
         break;
      case COMPANION_CHEAT_VALUE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_VALUE;
         f.max   = size;
         break;
      case COMPANION_CHEAT_ADDRESS:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_ADDRESS;
         size    = cheat_manager_memory_size();
         f.max   = size ? size - 1 : 0xFFFFFFFFu;
         break;
      case COMPANION_CHEAT_BIT_POSITION:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_ADDRESS_BIT_POSITION;
         f.max   = 255;
         break;
      case COMPANION_CHEAT_BIG_ENDIAN:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_BIG_ENDIAN;
         f.kind  = COMPANION_CHEAT_KIND_BOOL;
         f.max   = 1;
         break;
      case COMPANION_CHEAT_REPEAT_COUNT:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_REPEAT_COUNT;
         f.min   = 1;
         f.max   = 2048;
         break;
      case COMPANION_CHEAT_REPEAT_ADD_ADDRESS:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_REPEAT_ADD_TO_ADDRESS;
         f.min   = 1;
         f.max   = 2048;
         break;
      case COMPANION_CHEAT_REPEAT_ADD_VALUE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_REPEAT_ADD_TO_VALUE;
         f.max   = 0xFFFF;
         break;
      case COMPANION_CHEAT_RUMBLE_TYPE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_TYPE;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.max   = RUMBLE_TYPE_END_LIST - 1;
         break;
      case COMPANION_CHEAT_RUMBLE_VALUE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_VALUE;
         f.max   = size;
         break;
      case COMPANION_CHEAT_RUMBLE_PORT:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_PORT;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.max   = 16;
         break;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_STRENGTH:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_PRIMARY_STRENGTH;
         f.max   = 65535;
         break;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_DURATION:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_PRIMARY_DURATION;
         f.max   = 5000;
         break;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_STRENGTH:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_SECONDARY_STRENGTH;
         f.max   = 65535;
         break;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_DURATION:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_SECONDARY_DURATION;
         f.max   = 5000;
         break;
      default:
         return false;
   }
   *info = f;
   return true;
}

static unsigned *cc_field_ptr(struct item_cheat *c,
      enum companion_cheat_field field)
{
   switch (field)
   {
      case COMPANION_CHEAT_HANDLER:                   return &c->handler;
      case COMPANION_CHEAT_SEARCH_SIZE:               return &c->memory_search_size;
      case COMPANION_CHEAT_TYPE:                      return &c->cheat_type;
      case COMPANION_CHEAT_VALUE:                     return &c->value;
      case COMPANION_CHEAT_ADDRESS:                   return &c->address;
      case COMPANION_CHEAT_BIT_POSITION:              return &c->address_mask;
      case COMPANION_CHEAT_REPEAT_COUNT:              return &c->repeat_count;
      case COMPANION_CHEAT_REPEAT_ADD_ADDRESS:        return &c->repeat_add_to_address;
      case COMPANION_CHEAT_REPEAT_ADD_VALUE:          return &c->repeat_add_to_value;
      case COMPANION_CHEAT_RUMBLE_TYPE:               return &c->rumble_type;
      case COMPANION_CHEAT_RUMBLE_VALUE:              return &c->rumble_value;
      case COMPANION_CHEAT_RUMBLE_PORT:               return &c->rumble_port;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_STRENGTH:   return &c->rumble_primary_strength;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_DURATION:   return &c->rumble_primary_duration;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_STRENGTH: return &c->rumble_secondary_strength;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_DURATION: return &c->rumble_secondary_duration;
      default:
         break;
   }
   return NULL;
}

unsigned companion_cheats_field_value(size_t i,
      enum companion_cheat_field field)
{
   unsigned *p;
   if (!cc_valid(i))
      return 0;
   if (field == COMPANION_CHEAT_BIG_ENDIAN)
      return cheat_manager_state.cheats[i].big_endian ? 1 : 0;
   p = cc_field_ptr(&cheat_manager_state.cheats[i], field);
   return p ? *p : 0;
}

const char *companion_cheats_field_text(size_t i,
      enum companion_cheat_field field, char *s, size_t len)
{
   unsigned v;
   companion_cheat_field_info_t info;
   if (s && len)
      *s = '\0';
   if (!companion_cheats_field(i, field, &info))
      return "";
   if (info.kind == COMPANION_CHEAT_KIND_TEXT)
   {
      const char *t = field == COMPANION_CHEAT_CODE
         ? cheat_manager_state.cheats[i].code
         : cheat_manager_state.cheats[i].desc;
      return t ? t : "";
   }
   if (!s || !len)
      return "";
   v = companion_cheats_field_value(i, field);
   if (info.kind == COMPANION_CHEAT_KIND_NUMBER)
      snprintf(s, len, "%u (0x%X)", v, v);
   else if (info.kind == COMPANION_CHEAT_KIND_CHOICE)
      strlcpy(s, companion_cheats_field_choice(field, v), len);
   return s;
}

bool companion_cheats_field_set_value(size_t i,
      enum companion_cheat_field field, unsigned value)
{
   unsigned *p;
   struct item_cheat *c;
   companion_cheat_field_info_t f;
   if (!companion_cheats_field(i, field, &f) || f.kind == COMPANION_CHEAT_KIND_TEXT)
      return false;
   cc_sync();
   cc_touch(i);
   c = &cheat_manager_state.cheats[i];
   if (value < f.min)
      value = f.min;
   if (value > f.max)
      value = f.max;
   if (field == COMPANION_CHEAT_BIG_ENDIAN)
      c->big_endian = value != 0;
   else if ((p = cc_field_ptr(c, field)))
      *p = value;
   /* a smaller size narrows what the others may hold */
   if (field == COMPANION_CHEAT_SEARCH_SIZE)
   {
      unsigned max = cheat_manager_get_state_search_size(value);
      if (c->value > max)
         c->value = max;
      if (c->rumble_value > max)
         c->rumble_value = max;
      if (value >= 3)
         c->address_mask = 0;
   }
   cheat_manager_state.gen++;
   cc_commit();
   return true;
}

bool companion_cheats_field_set_text(size_t i,
      enum companion_cheat_field field, const char *text)
{
   char **dst;
   char *copy;
   unsigned v;
   companion_cheat_snap_t *s;
   companion_cheat_field_info_t f;
   if (!companion_cheats_field(i, field, &f))
      return false;
   if (f.kind != COMPANION_CHEAT_KIND_TEXT)
      return cc_parse(text, false, &v)
         && companion_cheats_field_set_value(i, field, v);
   cc_sync();
   dst = field == COMPANION_CHEAT_CODE
      ? &cheat_manager_state.cheats[i].code
      : &cheat_manager_state.cheats[i].desc;
   if (cc_same_text(*dst, text))
      return true;
   if (!(copy = strdup(text ? text : "")))
      return false;
   cc_touch(i);
   /* a lent text the snapshot still holds moves to it */
   s = cc_snap_of(cheat_manager_state.cheats[i].uid);
   if (     s && !s->fresh && field == COMPANION_CHEAT_CODE
         && !s->own_code && s->c.code == *dst)
      s->own_code = true;
   else if (s && !s->fresh && field == COMPANION_CHEAT_DESC
         && !s->own_desc && s->c.desc == *dst)
      s->own_desc = true;
   else
      free(*dst);
   *dst = copy;
   cheat_manager_state.gen++;
   cc_commit();
   return true;
}

const char *companion_cheats_field_choice(enum companion_cheat_field field,
      unsigned value)
{
   unsigned base;
   switch (field)
   {
      case COMPANION_CHEAT_HANDLER:
         base = MENU_ENUM_LABEL_CHEAT_HANDLER_TYPE_EMU;
         break;
      case COMPANION_CHEAT_SEARCH_SIZE:
         base = MENU_ENUM_LABEL_CHEAT_MEMORY_SIZE_1;
         break;
      case COMPANION_CHEAT_TYPE:
         base = MENU_ENUM_LABEL_CHEAT_TYPE_DISABLED;
         break;
      case COMPANION_CHEAT_RUMBLE_TYPE:
         base = MENU_ENUM_LABEL_RUMBLE_TYPE_DISABLED;
         break;
      case COMPANION_CHEAT_RUMBLE_PORT:
         base = MENU_ENUM_LABEL_RUMBLE_PORT_0;
         break;
      default:
         return "";
   }
   return msg_hash_to_str((enum msg_hash_enums)(base + value));
}

/* --- The search ------------------------------------------------------- */

bool companion_cheats_search_start(void)
{
   return cheat_manager_search_start();
}

bool companion_cheats_search_set_size(unsigned size)
{
   if (size > 5)
      return false;
   cheat_manager_state.search_bit_size = size;
   return cheat_manager_search_start();
}

bool companion_cheats_search_uses_value(enum companion_cheats_search what)
{
   return what == COMPANION_CHEATS_SEARCH_EXACT
      || what == COMPANION_CHEATS_SEARCH_EQPLUS
      || what == COMPANION_CHEATS_SEARCH_EQMINUS;
}

/* The value box as a number held to the size's range; false when it
 * is not one */
static bool cc_search_value(const char *text, unsigned *value)
{
   unsigned max = cheat_manager_get_state_search_size(
         cheat_manager_state.search_bit_size > 5
         ? 3 : cheat_manager_state.search_bit_size);
   if (!cc_parse(text, cc_hex, value))
      return false;
   if (*value > max)
      *value = max;
   return true;
}

bool companion_cheats_search_ready(enum companion_cheats_search what,
      const char *text)
{
   unsigned v;
   cheat_manager_t *st = cc_st();
   if (!st->prev_memory_buf || !st->matches)
      return false;
   return !companion_cheats_search_uses_value(what) || cc_search_value(text, &v);
}

size_t companion_cheats_search_label(enum companion_cheats_search what,
      const char *text, char *s, size_t len)
{
   static const unsigned labels[COMPANION_CHEATS_SEARCH_COUNT] = {
      MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_LT_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_LTE_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_GT_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_GTE_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_EQ_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_NEQ_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_EQPLUS_VAL,
      MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS_VAL
   };
   unsigned v = 0;
   if (!s || !len)
      return 0;
   if ((unsigned)what >= COMPANION_CHEATS_SEARCH_COUNT)
   {
      *s = '\0';
      return 0;
   }
   if (!companion_cheats_search_uses_value(what))
      return strlcpy(s, msg_hash_to_str((enum msg_hash_enums)labels[what]), len);
   cc_search_value(text, &v);
   return cc_format(s, len, msg_hash_to_str((enum msg_hash_enums)labels[what]),
         "uX", v, v);
}

bool companion_cheats_search_run(enum companion_cheats_search what,
      const char *text)
{
   unsigned value      = 0;
   cheat_manager_t *st = cc_st();
   if (!companion_cheats_search_ready(what, text))
      return false;
   if (companion_cheats_search_uses_value(what))
      cc_search_value(text, &value);
   switch (what)
   {
      case COMPANION_CHEATS_SEARCH_EXACT:
         st->search_exact_value = value;
         cheat_manager_search_exact(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_LT:
         cheat_manager_search_lt(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_LTE:
         cheat_manager_search_lte(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_GT:
         cheat_manager_search_gt(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_GTE:
         cheat_manager_search_gte(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_EQ:
         cheat_manager_search_eq(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_NEQ:
         cheat_manager_search_neq(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_EQPLUS:
         st->search_eqplus_value = value;
         cheat_manager_search_eqplus(NULL, 0, true);
         break;
      case COMPANION_CHEATS_SEARCH_EQMINUS:
         st->search_eqminus_value = value;
         cheat_manager_search_eqminus(NULL, 0, true);
         break;
      default:
         return false;
   }
   cc_seen_match_gen = st->match_gen;
   return true;
}

size_t companion_cheats_match_text(size_t ordinal, unsigned column,
      char *s, size_t len)
{
   unsigned address, mask, curr, prev;
   if (!s || !len)
      return 0;
   *s = '\0';
   if (!cheat_manager_match_get((unsigned)ordinal, &address, &mask,
            &curr, &prev))
      return 0;
   if (column == 0)
      return (size_t)snprintf(s, len, "%06X", address);
   return (size_t)snprintf(s, len, cc_hex ? "%X" : "%u",
         column == 1 ? curr : prev);
}

bool companion_cheats_match_add(size_t ordinal)
{
   bool ok;
   unsigned address, mask, curr;
   cheat_manager_t *st = cc_st();
   if (!cheat_manager_match_get((unsigned)ordinal, &address, &mask,
            &curr, NULL))
      return false;
   cc_sync();
   if ((ok = cheat_manager_add_new_code(st->search_bit_size, address, mask,
               st->big_endian, curr)))
      cc_mark_fresh(st->size - 1);
   cc_commit();
   return ok;
}

bool companion_cheats_match_remove(size_t ordinal)
{
   return cheat_manager_match_remove((unsigned)ordinal);
}

size_t companion_cheats_match_add_all(void)
{
   unsigned i, old_n;
   cc_sync();
   old_n = cheat_manager_get_size();
   cheat_manager_add_matches(NULL, NULL, 0, 0, 0);
   for (i = old_n; i < cheat_manager_get_size(); i++)
      cc_mark_fresh(i);
   cc_commit();
   return cheat_manager_get_size() - old_n;
}

#endif
