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
#include "../../runloop.h"
#include "../../cheat_manager.h"

#include "companion_cheats.h"

#ifdef HAVE_CHEATS

/* --- Baseline ------------------------------------------------------- */

typedef struct companion_cheat_base
{
   struct item_cheat c;  /* desc and code are the baseline's own copies */
} companion_cheat_base_t;

static companion_cheat_base_t *cc_base  = NULL;
static unsigned cc_base_n               = 0;
/* For each cheat in the list, the baseline it came from; -1 for none */
static int *cc_base_of                  = NULL;
static unsigned cc_base_of_n            = 0;
/* What the list was as the companion last left it */
static unsigned cc_known_hash           = 0;
static bool     cc_known                = false;

static char *cc_strdup(const char *s)
{
   return strdup(s ? s : "");
}

static unsigned cc_hash_str(unsigned h, const char *s)
{
   if (s)
      for (; *s; s++)
         h = (h ^ (unsigned char)*s) * 16777619u;
   return (h ^ 0xffu) * 16777619u;
}

static unsigned cc_hash_u(unsigned h, unsigned v)
{
   return (h ^ v) * 16777619u;
}

/* The list's content, but for what a toggle changes */
static unsigned cc_hash(void)
{
   unsigned i;
   cheat_manager_t *st = &cheat_manager_state;
   unsigned h          = 2166136261u;
   h                   = cc_hash_u(h, st->size);
   for (i = 0; st->cheats && i < st->size; i++)
   {
      const struct item_cheat *c = &st->cheats[i];
      h = cc_hash_str(h, c->desc);
      h = cc_hash_str(h, c->code);
      h = cc_hash_u(h, c->handler);
      h = cc_hash_u(h, c->memory_search_size);
      h = cc_hash_u(h, c->cheat_type);
      h = cc_hash_u(h, c->value);
      h = cc_hash_u(h, c->address);
      h = cc_hash_u(h, c->address_mask);
      h = cc_hash_u(h, c->repeat_count);
      h = cc_hash_u(h, c->repeat_add_to_value);
      h = cc_hash_u(h, c->repeat_add_to_address);
      h = cc_hash_u(h, c->rumble_type);
      h = cc_hash_u(h, c->rumble_value);
      h = cc_hash_u(h, c->rumble_port);
      h = cc_hash_u(h, c->rumble_primary_strength);
      h = cc_hash_u(h, c->rumble_primary_duration);
      h = cc_hash_u(h, c->rumble_secondary_strength);
      h = cc_hash_u(h, c->rumble_secondary_duration);
      h = cc_hash_u(h, c->big_endian ? 1 : 0);
   }
   return h;
}

static void cc_base_free(void)
{
   unsigned i;
   for (i = 0; i < cc_base_n; i++)
   {
      free(cc_base[i].c.desc);
      free(cc_base[i].c.code);
   }
   free(cc_base);
   free(cc_base_of);
   cc_base      = NULL;
   cc_base_of   = NULL;
   cc_base_n    = 0;
   cc_base_of_n = 0;
}

/* Takes the list as it is for the baseline */
static void cc_base_take(void)
{
   unsigned i;
   cheat_manager_t *st = &cheat_manager_state;
   cc_base_free();
   if (st->cheats && st->size)
   {
      cc_base    = (companion_cheat_base_t*)calloc(st->size, sizeof(*cc_base));
      cc_base_of = (int*)malloc(st->size * sizeof(*cc_base_of));
      if (!cc_base || !cc_base_of)
      {
         cc_base_free();
         cc_known      = true;
         cc_known_hash = cc_hash();
         return;
      }
      for (i = 0; i < st->size; i++)
      {
         memcpy(&cc_base[i].c, &st->cheats[i], sizeof(struct item_cheat));
         cc_base[i].c.desc = cc_strdup(st->cheats[i].desc);
         cc_base[i].c.code = cc_strdup(st->cheats[i].code);
         cc_base_of[i]     = (int)i;
      }
      cc_base_n    = st->size;
      cc_base_of_n = st->size;
   }
   cc_known      = true;
   cc_known_hash = cc_hash();
}

/* The cheats from @old_n on are new: their values are their baseline */
static void cc_base_extend(unsigned old_n)
{
   unsigned i;
   cheat_manager_t *st = &cheat_manager_state;
   companion_cheat_base_t *b;
   int *of;
   if (     !cc_base_of || cc_base_of_n != old_n || old_n > st->size
         || !st->cheats)
   {
      cc_base_take();
      return;
   }
   b  = (companion_cheat_base_t*)realloc(cc_base,
         (cc_base_n + st->size - old_n) * sizeof(*b));
   if (!b)
   {
      cc_base_take();
      return;
   }
   cc_base = b;
   of = (int*)realloc(cc_base_of, st->size * sizeof(*of));
   if (!of)
   {
      cc_base_take();
      return;
   }
   cc_base_of = of;
   for (i = old_n; i < st->size; i++)
   {
      companion_cheat_base_t *nb = &cc_base[cc_base_n];
      memcpy(&nb->c, &st->cheats[i], sizeof(struct item_cheat));
      nb->c.desc    = cc_strdup(st->cheats[i].desc);
      nb->c.code    = cc_strdup(st->cheats[i].code);
      cc_base_of[i] = (int)cc_base_n++;
   }
   cc_base_of_n = st->size;
}

/* Before anything reads the list: a list that is not the one the
 * companion left is a new one, with a new baseline. */
static void cc_sync(void)
{
   if (!cc_known || cc_hash() != cc_known_hash
         || cc_base_of_n != cheat_manager_state.size)
      cc_base_take();
}

/* After the companion changed the list itself */
static void cc_commit(void)
{
   cc_known      = true;
   cc_known_hash = cc_hash();
}

static bool cc_valid(size_t i)
{
   cheat_manager_t *st = &cheat_manager_state;
   return st->cheats && i < st->size;
}

/* --- The list ------------------------------------------------------- */

bool companion_cheats_available(void)
{
   return true;
}

size_t companion_cheats_count(void)
{
   return cheat_manager_state.cheats ? cheat_manager_state.size : 0;
}

const char *companion_cheats_desc(size_t i)
{
   if (!cc_valid(i) || !cheat_manager_state.cheats[i].desc)
      return "";
   return cheat_manager_state.cheats[i].desc;
}

size_t companion_cheats_location(size_t i, char *s, size_t len)
{
   size_t n;
   const struct item_cheat *c;
   if (!s || !len)
      return 0;
   *s = '\0';
   if (!cc_valid(i))
      return 0;
   c = &cheat_manager_state.cheats[i];
   if (c->handler == CHEAT_HANDLER_TYPE_RETRO)
      return snprintf(s, len, "0x%X", c->address);
   if (string_is_empty(c->code))
      return 0;
   /* the first of the codes a "+" joins */
   n = strcspn(c->code, "+ ");
   if (n >= len)
      n = len - 1;
   memcpy(s, c->code, n);
   s[n] = '\0';
   return n;
}

bool companion_cheats_enabled(size_t i)
{
   return cc_valid(i) && cheat_manager_state.cheats[i].state;
}

void companion_cheats_set_enabled(size_t i, bool on)
{
   settings_t *settings = config_get_ptr();
   if (!cc_valid(i) || !settings
         || cheat_manager_state.cheats[i].state == on)
      return;
   cheat_manager_toggle_index(
         settings->bools.apply_cheats_after_toggle,
         settings->bools.notification_show_cheats_applied, (unsigned)i);
}

size_t companion_cheats_filter(const char *text, unsigned *out, size_t max)
{
   size_t i, n = 0;
   size_t count = companion_cheats_count();
   for (i = 0; i < count; i++)
   {
      if (    !string_is_empty(text)
            && !compat_strcasestr(companion_cheats_desc(i), text))
         continue;
      if (out && n < max)
         out[n] = (unsigned)i;
      n++;
   }
   return n < max || !out ? n : max;
}

/* --- Settings ------------------------------------------------------- */

bool companion_cheats_apply_after_load(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.apply_cheats_after_load;
}

void companion_cheats_set_apply_after_load(bool on)
{
   settings_t *settings = config_get_ptr();
   if (settings)
      settings->bools.apply_cheats_after_load = on;
}

bool companion_cheats_apply_after_toggle(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.apply_cheats_after_toggle;
}

void companion_cheats_set_apply_after_toggle(bool on)
{
   settings_t *settings = config_get_ptr();
   if (settings)
      settings->bools.apply_cheats_after_toggle = on;
}

void companion_cheats_apply(void)
{
   command_event(CMD_EVENT_CHEATS_APPLY, NULL);
}

/* --- Manage --------------------------------------------------------- */

const char *companion_cheats_manage_label(enum companion_cheats_manage what)
{
   switch (what)
   {
      case COMPANION_CHEATS_LOAD_REPLACE:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_FILE_LOAD);
      case COMPANION_CHEATS_LOAD_APPEND:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_FILE_LOAD_APPEND);
      case COMPANION_CHEATS_SAVE_AS:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_FILE_SAVE_AS);
      case COMPANION_CHEATS_ADD_TOP:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_TOP);
      case COMPANION_CHEATS_ADD_BOTTOM:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_BOTTOM);
      case COMPANION_CHEATS_DELETE_ALL:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_DELETE_ALL);
      case COMPANION_CHEATS_RELOAD_GAME:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_RELOAD_CHEATS);
      default:
         break;
   }
   return "";
}

bool companion_cheats_browse_dir(unsigned which, char *dir, size_t len)
{
   const char *d;
   settings_t *settings = config_get_ptr();
   if (dir && len)
      *dir = '\0';
   if (!settings || !dir)
      return false;
   if (which == 0 && !cheat_manager_user_dir_active(
            settings->paths.path_cheat_database,
            settings->paths.path_cheat_user))
      return false;
   d = cheat_manager_browse_dir(settings->paths.path_cheat_database,
         settings->paths.path_cheat_user, which == 0);
   if (string_is_empty(d))
      return false;
   strlcpy(dir, d, len);
   return true;
}

/* Puts a new cheat at @pos, as the menu's Add New does (the new one is
 * made last, then moved). @copy_of is the cheat it is a copy of, or
 * -1 for an empty one. */
static bool cc_insert(unsigned pos, int copy_of)
{
   unsigned i;
   struct item_cheat tmp;
   struct item_cheat dup;
   cheat_manager_t *st = &cheat_manager_state;
   if (copy_of >= 0)
   {
      if (!cc_valid((size_t)copy_of))
         return false;
      /* before the list is reallocated, which may move it */
      memcpy(&dup, &st->cheats[copy_of], sizeof(dup));
      dup.desc = cc_strdup(st->cheats[copy_of].desc);
      dup.code = cc_strdup(st->cheats[copy_of].code);
      if (!dup.desc || !dup.code)
      {
         free(dup.desc);
         free(dup.code);
         return false;
      }
   }
   if (!cheat_manager_realloc(cheat_manager_get_size() + 1,
            copy_of >= 0 ? CHEAT_HANDLER_TYPE_RETRO : CHEAT_HANDLER_TYPE_EMU))
   {
      if (copy_of >= 0)
      {
         free(dup.desc);
         free(dup.code);
      }
      return false;
   }
   if (pos > st->size - 1)
      pos = st->size - 1;
   memcpy(&tmp, &st->cheats[st->size - 1], sizeof(tmp));
   for (i = st->size - 1; i > pos; i--)
   {
      memcpy(&st->cheats[i], &st->cheats[i - 1], sizeof(tmp));
      st->cheats[i].idx = i;
   }
   if (copy_of >= 0)
   {
      free(tmp.desc);
      free(tmp.code);
      memcpy(&tmp, &dup, sizeof(tmp));
   }
   memcpy(&st->cheats[pos], &tmp, sizeof(tmp));
   st->cheats[pos].idx = pos;
   /* the baseline of the others stays theirs; the new one has none */
   if (cc_base_of && cc_base_of_n + 1 == st->size)
   {
      int *p = (int*)realloc(cc_base_of, st->size * sizeof(*p));
      if (p)
      {
         cc_base_of = p;
         for (i = st->size - 1; i > pos; i--)
            cc_base_of[i] = cc_base_of[i - 1];
         cc_base_of[pos] = -1;
         cc_base_of_n    = st->size;
      }
   }
   return true;
}

/* Takes cheat @at out of the list: moved last, where the shrinking
 * list frees it */
static bool cc_remove(unsigned at)
{
   unsigned i;
   struct item_cheat tmp;
   cheat_manager_t *st = &cheat_manager_state;
   if (!cc_valid(at))
      return false;
   memcpy(&tmp, &st->cheats[at], sizeof(tmp));
   for (i = at; i + 1 < st->size; i++)
   {
      memcpy(&st->cheats[i], &st->cheats[i + 1], sizeof(tmp));
      st->cheats[i].idx = i;
      if (cc_base_of && i + 1 < cc_base_of_n)
         cc_base_of[i] = cc_base_of[i + 1];
   }
   memcpy(&st->cheats[st->size - 1], &tmp, sizeof(tmp));
   if (cc_base_of_n == st->size)
      cc_base_of_n--;
   /* a list that goes to no cheat at all is "failed" for the realloc,
    * which frees it: that is what was asked for */
   return cheat_manager_realloc(st->size - 1, CHEAT_HANDLER_TYPE_RETRO)
      || !cheat_manager_state.cheats;
}

bool companion_cheats_manage(enum companion_cheats_manage what,
      const char *arg)
{
   bool ok              = false;
   settings_t *settings = config_get_ptr();
   cheat_manager_alloc_if_empty();
   cc_sync();
   switch (what)
   {
      case COMPANION_CHEATS_LOAD_REPLACE:
         if (string_is_empty(arg))
            return false;
         cheat_manager_state_free();
         ok = cheat_manager_load(arg, false);
         cc_base_take();
         break;
      case COMPANION_CHEATS_LOAD_APPEND:
         if (string_is_empty(arg))
            return false;
         {
            unsigned old_n = cheat_manager_get_size();
            ok = cheat_manager_load(arg, true);
            if (ok)
               cc_base_extend(old_n);
         }
         break;
      case COMPANION_CHEATS_SAVE_AS:
         if (string_is_empty(arg) || !settings)
            return false;
         return cheat_manager_save_as(arg,
               settings->paths.path_cheat_database,
               settings->paths.path_cheat_user);
      case COMPANION_CHEATS_ADD_TOP:
         ok = cc_insert(0, -1);
         break;
      case COMPANION_CHEATS_ADD_BOTTOM:
         ok = cc_insert(cheat_manager_get_size(), -1);
         break;
      case COMPANION_CHEATS_DELETE_ALL:
         ok = cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
         cc_base_take();
         break;
      case COMPANION_CHEATS_RELOAD_GAME:
         if (!settings)
            return false;
         cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
         cheat_manager_load_game_specific_cheats(
               settings->paths.path_cheat_database,
               settings->paths.path_cheat_user);
         cc_base_take();
         ok = true;
         break;
      default:
         break;
   }
   cc_commit();
   if (ok && cheat_manager_state.size
         && (what == COMPANION_CHEATS_LOAD_REPLACE
            || what == COMPANION_CHEATS_LOAD_APPEND
            || what == COMPANION_CHEATS_RELOAD_GAME)
         && companion_cheats_apply_after_load())
      companion_cheats_apply();
   return ok;
}

const char *companion_cheats_file(void)
{
   const char *file = cheat_manager_get_current_file();
   return string_is_empty(file) ? "" : path_basename(file);
}

/* --- One cheat's actions -------------------------------------------- */

const char *companion_cheats_row_label(enum companion_cheats_row what)
{
   switch (what)
   {
      case COMPANION_CHEATS_ROW_ADD_AFTER:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_AFTER);
      case COMPANION_CHEATS_ROW_ADD_BEFORE:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_NEW_BEFORE);
      case COMPANION_CHEATS_ROW_COPY_AFTER:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_COPY_AFTER);
      case COMPANION_CHEATS_ROW_COPY_BEFORE:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_COPY_BEFORE);
      case COMPANION_CHEATS_ROW_REMOVE:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_DELETE);
      default:
         break;
   }
   return "";
}

bool companion_cheats_row_action(enum companion_cheats_row what, size_t i)
{
   bool ok;
   if (!cc_valid(i))
      return false;
   cc_sync();
   switch (what)
   {
      case COMPANION_CHEATS_ROW_ADD_AFTER:
         ok = cc_insert((unsigned)i + 1, -1);
         break;
      case COMPANION_CHEATS_ROW_ADD_BEFORE:
         ok = cc_insert((unsigned)i, -1);
         break;
      case COMPANION_CHEATS_ROW_COPY_AFTER:
         ok = cc_insert((unsigned)i + 1, (int)i);
         break;
      case COMPANION_CHEATS_ROW_COPY_BEFORE:
         ok = cc_insert((unsigned)i, (int)i);
         break;
      case COMPANION_CHEATS_ROW_REMOVE:
         ok = cc_remove((unsigned)i);
         break;
      default:
         return false;
   }
   cc_commit();
   return ok;
}

/* --- Order ---------------------------------------------------------- */

bool companion_cheats_move(size_t from, size_t to)
{
   size_t i;
   struct item_cheat tmp;
   int tmp_base;
   cheat_manager_t *st = &cheat_manager_state;
   if (!cc_valid(from) || !cc_valid(to))
      return false;
   cc_sync();
   if (from == to)
      return true;
   memcpy(&tmp, &st->cheats[from], sizeof(tmp));
   tmp_base = (cc_base_of && from < cc_base_of_n) ? cc_base_of[from] : -1;
   if (from < to)
      for (i = from; i < to; i++)
      {
         memcpy(&st->cheats[i], &st->cheats[i + 1], sizeof(tmp));
         if (cc_base_of && i + 1 < cc_base_of_n)
            cc_base_of[i] = cc_base_of[i + 1];
      }
   else
      for (i = from; i > to; i--)
      {
         memcpy(&st->cheats[i], &st->cheats[i - 1], sizeof(tmp));
         if (cc_base_of && i < cc_base_of_n)
            cc_base_of[i] = cc_base_of[i - 1];
      }
   memcpy(&st->cheats[to], &tmp, sizeof(tmp));
   if (cc_base_of && to < cc_base_of_n)
      cc_base_of[to] = tmp_base;
   for (i = 0; i < st->size; i++)
      st->cheats[i].idx = (unsigned)i;
   cc_commit();
   return true;
}

/* --- Editing -------------------------------------------------------- */

static bool cc_is_retro(size_t i)
{
   return cheat_manager_state.cheats[i].handler == CHEAT_HANDLER_TYPE_RETRO;
}

bool companion_cheats_field(size_t i, enum companion_cheat_field field,
      companion_cheat_field_info_t *info)
{
   companion_cheat_field_info_t f;
   const struct item_cheat *c;
   if (!cc_valid(i))
      return false;
   c = &cheat_manager_state.cheats[i];
   memset(&f, 0, sizeof(f));
   f.kind = COMPANION_CHEAT_KIND_NUMBER;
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
         break;
      case COMPANION_CHEAT_CODE:
         if (cc_is_retro(i))
            return false;
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_CODE;
         f.kind  = COMPANION_CHEAT_KIND_TEXT;
         break;
      default:
         if (!cc_is_retro(i))
            return false;
         break;
   }
   switch (field)
   {
      case COMPANION_CHEAT_SEARCH_SIZE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_MEMORY_SEARCH_SIZE;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.max   = 5;
         break;
      case COMPANION_CHEAT_TYPE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_TYPE;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.min   = CHEAT_TYPE_DISABLED;
         f.max   = CHEAT_TYPE_RUN_NEXT_IF_GT;
         break;
      case COMPANION_CHEAT_VALUE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_VALUE;
         f.max   = cheat_manager_get_state_search_size(c->memory_search_size);
         f.hex   = true;
         break;
      case COMPANION_CHEAT_ADDRESS:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_ADDRESS;
         if (!cheat_manager_state.memory_initialized)
            cheat_manager_initialize_memory(NULL, 0, true);
         f.max   = cheat_manager_state.total_memory_size
            ? cheat_manager_state.total_memory_size - 1 : 0xffffffffu;
         f.hex   = true;
         break;
      case COMPANION_CHEAT_BIT_POSITION:
         if (c->memory_search_size >= 3)
            return false;
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_ADDRESS_BIT_POSITION;
         f.max   = 255;
         f.hex   = true;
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
         f.max   = 0xffff;
         f.hex   = true;
         break;
      case COMPANION_CHEAT_RUMBLE_TYPE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_TYPE;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.max   = RUMBLE_TYPE_END_LIST - 1;
         break;
      case COMPANION_CHEAT_RUMBLE_VALUE:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_VALUE;
         f.max   = cheat_manager_get_state_search_size(c->memory_search_size);
         f.hex   = true;
         break;
      case COMPANION_CHEAT_RUMBLE_PORT:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_PORT;
         f.kind  = COMPANION_CHEAT_KIND_CHOICE;
         f.max   = 16;
         break;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_STRENGTH:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_PRIMARY_STRENGTH;
         f.max   = 65535;
         f.hex   = true;
         break;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_DURATION:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_PRIMARY_DURATION;
         f.max   = 5000;
         break;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_STRENGTH:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_SECONDARY_STRENGTH;
         f.max   = 65535;
         f.hex   = true;
         break;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_DURATION:
         f.label = MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_SECONDARY_DURATION;
         f.max   = 5000;
         break;
      default:
         break;
   }
   if (info)
      *info = f;
   return true;
}

const char *companion_cheats_field_text(size_t i,
      enum companion_cheat_field field)
{
   const char *s;
   if (!cc_valid(i))
      return "";
   s = field == COMPANION_CHEAT_CODE
      ? cheat_manager_state.cheats[i].code
      : cheat_manager_state.cheats[i].desc;
   return s ? s : "";
}

bool companion_cheats_field_set_text(size_t i,
      enum companion_cheat_field field, const char *text)
{
   char **dst;
   char *copy;
   if (!cc_valid(i) || !companion_cheats_field(i, field, NULL)
         || (field != COMPANION_CHEAT_DESC && field != COMPANION_CHEAT_CODE))
      return false;
   if (!(copy = strdup(text ? text : "")))
      return false;
   dst = field == COMPANION_CHEAT_CODE
      ? &cheat_manager_state.cheats[i].code
      : &cheat_manager_state.cheats[i].desc;
   free(*dst);
   *dst = copy;
   cc_commit();
   return true;
}

static unsigned *cc_field_ptr(size_t i, enum companion_cheat_field field)
{
   struct item_cheat *c = &cheat_manager_state.cheats[i];
   switch (field)
   {
      case COMPANION_CHEAT_HANDLER:                  return &c->handler;
      case COMPANION_CHEAT_SEARCH_SIZE:              return &c->memory_search_size;
      case COMPANION_CHEAT_TYPE:                     return &c->cheat_type;
      case COMPANION_CHEAT_VALUE:                    return &c->value;
      case COMPANION_CHEAT_ADDRESS:                  return &c->address;
      case COMPANION_CHEAT_BIT_POSITION:             return &c->address_mask;
      case COMPANION_CHEAT_REPEAT_COUNT:             return &c->repeat_count;
      case COMPANION_CHEAT_REPEAT_ADD_ADDRESS:       return &c->repeat_add_to_address;
      case COMPANION_CHEAT_REPEAT_ADD_VALUE:         return &c->repeat_add_to_value;
      case COMPANION_CHEAT_RUMBLE_TYPE:              return &c->rumble_type;
      case COMPANION_CHEAT_RUMBLE_VALUE:             return &c->rumble_value;
      case COMPANION_CHEAT_RUMBLE_PORT:              return &c->rumble_port;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_STRENGTH:  return &c->rumble_primary_strength;
      case COMPANION_CHEAT_RUMBLE_PRIMARY_DURATION:  return &c->rumble_primary_duration;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_STRENGTH:return &c->rumble_secondary_strength;
      case COMPANION_CHEAT_RUMBLE_SECONDARY_DURATION:return &c->rumble_secondary_duration;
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
   p = cc_field_ptr(i, field);
   return p ? *p : 0;
}

bool companion_cheats_field_set_value(size_t i,
      enum companion_cheat_field field, unsigned value)
{
   unsigned *p;
   companion_cheat_field_info_t f;
   if (!cc_valid(i) || !companion_cheats_field(i, field, &f))
      return false;
   if (value < f.min)
      value = f.min;
   if (value > f.max)
      value = f.max;
   if (field == COMPANION_CHEAT_BIG_ENDIAN)
      cheat_manager_state.cheats[i].big_endian = value != 0;
   else if ((p = cc_field_ptr(i, field)))
      *p = value;
   else
      return false;
   /* A smaller search size narrows what the others may hold */
   if (field == COMPANION_CHEAT_SEARCH_SIZE)
   {
      unsigned max = cheat_manager_get_state_search_size(value);
      struct item_cheat *c = &cheat_manager_state.cheats[i];
      if (c->value > max)
         c->value = max;
      if (c->rumble_value > max)
         c->rumble_value = max;
      if (value >= 3)
         c->address_mask = 0;
   }
   cc_commit();
   return true;
}

const char *companion_cheats_field_choice(
      enum companion_cheat_field field, unsigned value)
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

/* --- Search ----------------------------------------------------------- */

/* Only the pointer matters to the start: it is how the menu says "a
 * search starts" */
static rarch_setting_t cc_search_flag;

static void cc_search_meta(unsigned size, unsigned *bytes, unsigned *mask,
      unsigned *bits)
{
   static const unsigned b[6] = { 1, 1, 1, 1, 2, 4 };
   static const unsigned n[6] = { 1, 2, 4, 8, 8, 8 };
   static const unsigned m[6] = { 0x01, 0x03, 0x0F, 0xFF, 0xFFFF, 0xFFFFFFFFu };
   if (size > 5)
      size = 3;
   *bytes = b[size];
   *bits  = n[size];
   *mask  = m[size];
}

bool companion_cheats_search_active(void)
{
   cheat_manager_t *st = &cheat_manager_state;
   return st->prev_memory_buf && st->matches && st->num_memory_buffers
      && st->memory_regions;
}

bool companion_cheats_search_start(void)
{
   cheat_manager_initialize_memory(&cc_search_flag, 0, true);
   return companion_cheats_search_active();
}

unsigned companion_cheats_search_size(void)
{
   return cheat_manager_state.search_bit_size;
}

bool companion_cheats_search_set_size(unsigned size)
{
   if (size > 5)
      return false;
   cheat_manager_state.search_bit_size = size;
   return companion_cheats_search_start();
}

unsigned companion_cheats_search_max_value(void)
{
   return cheat_manager_get_state_search_size(
         cheat_manager_state.search_bit_size > 5
         ? 3 : cheat_manager_state.search_bit_size);
}

bool companion_cheats_search_big_endian(void)
{
   return cheat_manager_state.big_endian;
}

void companion_cheats_search_set_big_endian(bool on)
{
   cheat_manager_state.big_endian = on;
}

size_t companion_cheats_search_count(void)
{
   return companion_cheats_search_active()
      ? cheat_manager_state.num_matches : 0;
}

bool companion_cheats_search_uses_value(enum companion_cheats_search what)
{
   return what == COMPANION_CHEATS_SEARCH_EXACT
      || what == COMPANION_CHEATS_SEARCH_EQPLUS
      || what == COMPANION_CHEATS_SEARCH_EQMINUS;
}

size_t companion_cheats_search_label(enum companion_cheats_search what,
      unsigned value, char *s, size_t len)
{
   unsigned label;
   switch (what)
   {
      case COMPANION_CHEATS_SEARCH_EXACT:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_LT:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_LT_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_LTE:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_LTE_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_GT:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_GT_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_GTE:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_GTE_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_EQ:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_EQ_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_NEQ:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_NEQ_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_EQPLUS:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_EQPLUS_VAL;
         break;
      case COMPANION_CHEATS_SEARCH_EQMINUS:
         label = MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS_VAL;
         break;
      default:
         if (s && len)
            *s = '\0';
         return 0;
   }
   if (!s || !len)
      return 0;
   /* the menu's wording holds "%u (%X)" for the comparisons with a value */
   if (companion_cheats_search_uses_value(what))
      return snprintf(s, len, msg_hash_to_str((enum msg_hash_enums)label),
            value, value);
   return strlcpy(s, msg_hash_to_str((enum msg_hash_enums)label), len);
}

bool companion_cheats_search_run(enum companion_cheats_search what,
      unsigned value)
{
   cheat_manager_t *st = &cheat_manager_state;
   unsigned max        = companion_cheats_search_max_value();
   if (!companion_cheats_search_active())
      return false;
   if (value > max)
      value = max;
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
   return true;
}

/* The item of @bytes at @address as a number */
static unsigned cc_item(const uint8_t *p, unsigned bytes, bool big_endian)
{
   unsigned i;
   unsigned v = 0;
   for (i = 0; i < bytes; i++)
      v |= big_endian
         ? (unsigned)p[i] << (8 * (bytes - 1 - i))
         : (unsigned)p[i] << (8 * i);
   return v;
}

/* Where the core holds @bytes at @address, NULL if not all in one region */
static const uint8_t *cc_core_at(unsigned address, unsigned bytes)
{
   unsigned r;
   unsigned start      = 0;
   cheat_manager_t *st = &cheat_manager_state;
   for (r = 0; r < st->num_memory_buffers; r++)
   {
      unsigned len = st->memory_regions[r].size;
      if (address - start < len)
         return bytes <= len - (address - start)
            ? st->memory_regions[r].base + (address - start) : NULL;
      start += len;
   }
   return NULL;
}

size_t companion_cheats_search_matches(size_t first,
      companion_cheats_match_t *out, size_t max)
{
   unsigned idx, bytes, mask, bits, part;
   size_t n     = 0;
   size_t given = 0;
   cheat_manager_t *st = &cheat_manager_state;
   if (!out || !max || !companion_cheats_search_active())
      return 0;
   cc_search_meta(st->search_bit_size, &bytes, &mask, &bits);
   for (idx = 0; idx < st->total_memory_size; idx += bytes)
   {
      const uint8_t *core;
      unsigned curr, prev;
      if (!st->matches[idx])
         continue;
      if (!(core = cc_core_at(idx, bytes)))
         continue;
      curr = cc_item(core, bytes, st->big_endian);
      prev = cc_item(st->prev_memory_buf + idx, bytes, st->big_endian);
      for (part = 0; part < 8 / bits; part++)
      {
         unsigned shift = part * bits;
         unsigned hit   = bits < 8
            ? st->matches[idx] & (mask << shift) : st->matches[idx];
         if (!hit)
            continue;
         if (n++ < first)
            continue;
         out[given].address = idx;
         out[given].mask    = bits < 8 ? (mask << shift) : 0xFF;
         out[given].curr    = curr;
         out[given].prev    = prev;
         if (++given == max)
            return given;
      }
   }
   return given;
}

bool companion_cheats_search_add(const companion_cheats_match_t *match)
{
   bool ok;
   unsigned old_n;
   cheat_manager_t *st = &cheat_manager_state;
   if (!match)
      return false;
   cheat_manager_alloc_if_empty();
   cc_sync();
   old_n = cheat_manager_get_size();
   ok    = cheat_manager_add_new_code(st->search_bit_size, match->address,
         match->mask, st->big_endian, match->curr);
   if (ok)
      cc_base_extend(old_n);
   cc_commit();
   return ok;
}

size_t companion_cheats_search_add_all(void)
{
   unsigned old_n;
   cheat_manager_alloc_if_empty();
   cc_sync();
   old_n = cheat_manager_get_size();
   cheat_manager_add_matches(NULL, NULL, 0, 0, 0);
   if (cheat_manager_get_size() != old_n)
      cc_base_extend(old_n);
   cc_commit();
   return cheat_manager_get_size() - old_n;
}

bool companion_cheats_search_remove(const companion_cheats_match_t *match)
{
   unsigned bytes, mask, bits;
   cheat_manager_t *st = &cheat_manager_state;
   if (!match || !companion_cheats_search_active()
         || match->address >= st->total_memory_size
         || !st->matches[match->address])
      return false;
   cc_search_meta(st->search_bit_size, &bytes, &mask, &bits);
   if (bits < 8)
      st->matches[match->address] &= (~match->mask) & 0xFF;
   else
      memset(st->matches + match->address, 0, bytes);
   if (st->num_matches > 0)
      st->num_matches--;
   return true;
}

bool companion_cheats_parse_number(const char *text, unsigned *value)
{
   char *end;
   unsigned long v;
   if (string_is_empty(text))
      return false;
   errno = 0;
   v     = strtoul(text, &end, 0);
   while (*end == ' ')
      end++;
   if (errno || end == text || *end || v > 0xFFFFFFFFul)
      return false;
   if (value)
      *value = (unsigned)v;
   return true;
}

size_t companion_cheats_format_value(char *s, size_t len, unsigned value,
      bool hex)
{
   return snprintf(s, len, hex ? "%X" : "%u", value);
}

/* --- Reset ---------------------------------------------------------- */

static const companion_cheat_base_t *cc_base_for(size_t i)
{
   int b;
   if (!cc_base_of || i >= cc_base_of_n)
      return NULL;
   b = cc_base_of[i];
   if (b < 0 || (unsigned)b >= cc_base_n)
      return NULL;
   return &cc_base[b];
}

bool companion_cheats_can_reset(size_t i)
{
   const struct item_cheat *b, *c;
   const companion_cheat_base_t *base;
   if (!cc_valid(i))
      return false;
   cc_sync();
   if (!(base = cc_base_for(i)))
      return false;
   b = &base->c;
   c = &cheat_manager_state.cheats[i];
   return     c->state != b->state
      || strcmp(c->desc ? c->desc : "", b->desc ? b->desc : "")
      || strcmp(c->code ? c->code : "", b->code ? b->code : "")
      || c->handler               != b->handler
      || c->memory_search_size    != b->memory_search_size
      || c->cheat_type            != b->cheat_type
      || c->value                 != b->value
      || c->address               != b->address
      || c->address_mask          != b->address_mask
      || c->big_endian            != b->big_endian
      || c->repeat_count          != b->repeat_count
      || c->repeat_add_to_value   != b->repeat_add_to_value
      || c->repeat_add_to_address != b->repeat_add_to_address
      || c->rumble_type           != b->rumble_type
      || c->rumble_value          != b->rumble_value
      || c->rumble_port           != b->rumble_port
      || c->rumble_primary_strength   != b->rumble_primary_strength
      || c->rumble_primary_duration   != b->rumble_primary_duration
      || c->rumble_secondary_strength != b->rumble_secondary_strength
      || c->rumble_secondary_duration != b->rumble_secondary_duration;
}

bool companion_cheats_reset(size_t i)
{
   char *desc, *code;
   struct item_cheat *c;
   const struct item_cheat *b;
   const companion_cheat_base_t *base;
   if (!cc_valid(i))
      return false;
   cc_sync();
   if (!(base = cc_base_for(i)))
      return false;
   b    = &base->c;
   c    = &cheat_manager_state.cheats[i];
   desc = cc_strdup(b->desc);
   code = cc_strdup(b->code);
   if (!desc || !code)
   {
      free(desc);
      free(code);
      return false;
   }
   free(c->desc);
   free(c->code);
   memcpy(c, b, sizeof(*c));
   c->desc = desc;
   c->code = code;
   c->idx  = (unsigned)i;
   cc_commit();
   return true;
}

#else /* !HAVE_CHEATS */

bool companion_cheats_available(void) { return false; }
size_t companion_cheats_count(void) { return 0; }
const char *companion_cheats_desc(size_t i) { (void)i; return ""; }
size_t companion_cheats_location(size_t i, char *s, size_t l) { (void)i; if (s && l) *s = '\0'; return 0; }
bool companion_cheats_enabled(size_t i) { (void)i; return false; }
void companion_cheats_set_enabled(size_t i, bool on) { (void)i; (void)on; }
size_t companion_cheats_filter(const char *t, unsigned *o, size_t m) { (void)t; (void)o; (void)m; return 0; }
bool companion_cheats_apply_after_load(void) { return false; }
void companion_cheats_set_apply_after_load(bool on) { (void)on; }
bool companion_cheats_apply_after_toggle(void) { return false; }
void companion_cheats_set_apply_after_toggle(bool on) { (void)on; }
void companion_cheats_apply(void) { }
const char *companion_cheats_manage_label(enum companion_cheats_manage w) { (void)w; return ""; }
bool companion_cheats_browse_dir(unsigned w, char *d, size_t l) { (void)w; if (d && l) *d = '\0'; return false; }
bool companion_cheats_manage(enum companion_cheats_manage w, const char *a) { (void)w; (void)a; return false; }
const char *companion_cheats_file(void) { return ""; }
const char *companion_cheats_row_label(enum companion_cheats_row w) { (void)w; return ""; }
bool companion_cheats_row_action(enum companion_cheats_row w, size_t i) { (void)w; (void)i; return false; }
bool companion_cheats_move(size_t f, size_t t) { (void)f; (void)t; return false; }
bool companion_cheats_field(size_t i, enum companion_cheat_field f, companion_cheat_field_info_t *n) { (void)i; (void)f; (void)n; return false; }
const char *companion_cheats_field_text(size_t i, enum companion_cheat_field f) { (void)i; (void)f; return ""; }
bool companion_cheats_field_set_text(size_t i, enum companion_cheat_field f, const char *t) { (void)i; (void)f; (void)t; return false; }
unsigned companion_cheats_field_value(size_t i, enum companion_cheat_field f) { (void)i; (void)f; return 0; }
bool companion_cheats_field_set_value(size_t i, enum companion_cheat_field f, unsigned v) { (void)i; (void)f; (void)v; return false; }
const char *companion_cheats_field_choice(enum companion_cheat_field f, unsigned v) { (void)f; (void)v; return ""; }
bool companion_cheats_search_active(void) { return false; }
bool companion_cheats_search_start(void) { return false; }
unsigned companion_cheats_search_size(void) { return 0; }
bool companion_cheats_search_set_size(unsigned s) { (void)s; return false; }
unsigned companion_cheats_search_max_value(void) { return 0; }
bool companion_cheats_search_big_endian(void) { return false; }
void companion_cheats_search_set_big_endian(bool on) { (void)on; }
size_t companion_cheats_search_count(void) { return 0; }
bool companion_cheats_search_uses_value(enum companion_cheats_search w) { (void)w; return false; }
size_t companion_cheats_search_label(enum companion_cheats_search w, unsigned v, char *s, size_t l) { (void)w; (void)v; if (s && l) *s = '\0'; return 0; }
bool companion_cheats_search_run(enum companion_cheats_search w, unsigned v) { (void)w; (void)v; return false; }
size_t companion_cheats_search_matches(size_t f, companion_cheats_match_t *o, size_t m) { (void)f; (void)o; (void)m; return 0; }
bool companion_cheats_search_add(const companion_cheats_match_t *m) { (void)m; return false; }
size_t companion_cheats_search_add_all(void) { return 0; }
bool companion_cheats_search_remove(const companion_cheats_match_t *m) { (void)m; return false; }
bool companion_cheats_parse_number(const char *t, unsigned *v) { (void)t; (void)v; return false; }
size_t companion_cheats_format_value(char *s, size_t l, unsigned v, bool h) { (void)v; (void)h; if (s && l) *s = '\0'; return 0; }
bool companion_cheats_can_reset(size_t i) { (void)i; return false; }
bool companion_cheats_reset(size_t i) { (void)i; return false; }

#endif
