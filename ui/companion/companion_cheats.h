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

#ifndef __COMPANION_CHEATS_H
#define __COMPANION_CHEATS_H

#include <stddef.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The Cheats window of the desktop companions: the cheat list the quick
 * menu's Cheats page shows, as state a frontend draws.
 *
 * Every cheat is addressed by its index in the list, as the menu
 * numbers them ("Cheat #n"). A filter gives the indices of the cheats
 * to show; the cheats themselves never move because of it.
 *
 * Reset: the first time the list is seen, and whenever it is not the
 * one the companion left (a load from the menu, say), a baseline of
 * every cheat is taken. Reset puts a cheat back to its baseline; a
 * cheat added afterwards has none. The baseline follows a cheat when
 * it is moved. */

/* False when this build has no cheats (no HAVE_CHEATS): the window
 * has nothing to show. */
bool companion_cheats_available(void);

/* --- The list ------------------------------------------------------- */

size_t companion_cheats_count(void);
/* Description of cheat @i, "" when it has none. */
const char *companion_cheats_desc(size_t i);
/* What the list's address column shows for cheat @i: its memory address
 * ("0x106") when the core's memory handler has one; for a cheat the
 * emulator handles, the first of its code (an address is somewhere in
 * it, the format being the emulator's). Returns the length. */
size_t companion_cheats_location(size_t i, char *s, size_t len);
bool companion_cheats_enabled(size_t i);
/* Switches cheat @i, applying the cheats when the "apply after
 * toggle" setting is on, as the menu does. */
void companion_cheats_set_enabled(size_t i, bool on);

/* Indices of the cheats whose description holds @text (any case);
 * every cheat when @text is empty. Fills @out with up to @max
 * indices and returns how many match. */
size_t companion_cheats_filter(const char *text, unsigned *out, size_t max);

/* --- Settings the page carries ----------------------------------- */

bool companion_cheats_apply_after_load(void);
void companion_cheats_set_apply_after_load(bool on);
bool companion_cheats_apply_after_toggle(void);
void companion_cheats_set_apply_after_toggle(bool on);
/* The Apply button: the menu's "Apply Changes". */
void companion_cheats_apply(void);

/* --- Manage ------------------------------------------------------- */

enum companion_cheats_manage
{
   COMPANION_CHEATS_LOAD_REPLACE = 0, /* with a file the user picks */
   COMPANION_CHEATS_LOAD_APPEND,      /* with a file the user picks */
   COMPANION_CHEATS_SAVE_AS,          /* with a name the user types */
   COMPANION_CHEATS_ADD_TOP,
   COMPANION_CHEATS_ADD_BOTTOM,
   COMPANION_CHEATS_DELETE_ALL,
   COMPANION_CHEATS_RELOAD_GAME,
   COMPANION_CHEATS_MANAGE_COUNT
};

/* The label the menu gives the action. */
const char *companion_cheats_manage_label(enum companion_cheats_manage what);
/* The folders a Load picker offers, as the menu offers them: the
 * user's cheat folder (when one is set) and the downloaded cheats.
 * @which 0 is the user folder, 1 the downloaded one; @dir gets the
 * folder, created when missing, and false is returned when there is
 * none. The extension to pick is "cht". */
bool companion_cheats_browse_dir(unsigned which, char *dir, size_t len);
/* Runs the action; @arg is the picked file or the typed name for the
 * actions that take one. True when it did what it names. The list
 * changed: read it again. */
bool companion_cheats_manage(enum companion_cheats_manage what,
      const char *arg);

/* The name of the cheat file the list is from, or was last saved to
 * ("" when it is from none): the "Current cheat" of the window. */
const char *companion_cheats_file(void);

/* --- One cheat's actions (its context menu) ------------------------- */

enum companion_cheats_row
{
   COMPANION_CHEATS_ROW_ADD_AFTER = 0,
   COMPANION_CHEATS_ROW_ADD_BEFORE,
   COMPANION_CHEATS_ROW_COPY_AFTER,
   COMPANION_CHEATS_ROW_COPY_BEFORE,
   COMPANION_CHEATS_ROW_REMOVE,
   COMPANION_CHEATS_ROW_COUNT
};

/* The label the menu gives the action. */
const char *companion_cheats_row_label(enum companion_cheats_row what);
/* Runs the action on cheat @i; true when it did. The list changed:
 * read it again. */
bool companion_cheats_row_action(enum companion_cheats_row what, size_t i);

/* --- Order -------------------------------------------------------- */

/* Moves cheat @from to position @to, the cheats between it and @to
 * shifting by one: the drag of a row. */
bool companion_cheats_move(size_t from, size_t to);

/* --- Editing one cheat ----------------------------------------------
 * The fields the menu's cheat details page has, in its order. A field
 * does not apply to every cheat: companion_cheats_field() says which
 * do. Edits are written to the cheat at once, as the menu's are when
 * the page is left. */

enum companion_cheat_field
{
   COMPANION_CHEAT_DESC = 0,
   COMPANION_CHEAT_HANDLER,
   COMPANION_CHEAT_CODE,             /* emulator handler only */
   COMPANION_CHEAT_SEARCH_SIZE,      /* the rest: core memory handler only */
   COMPANION_CHEAT_TYPE,
   COMPANION_CHEAT_VALUE,
   COMPANION_CHEAT_ADDRESS,
   COMPANION_CHEAT_BIT_POSITION,     /* only for sizes below 8 bits */
   COMPANION_CHEAT_BIG_ENDIAN,
   COMPANION_CHEAT_REPEAT_COUNT,
   COMPANION_CHEAT_REPEAT_ADD_ADDRESS,
   COMPANION_CHEAT_REPEAT_ADD_VALUE,
   COMPANION_CHEAT_RUMBLE_TYPE,
   COMPANION_CHEAT_RUMBLE_VALUE,
   COMPANION_CHEAT_RUMBLE_PORT,
   COMPANION_CHEAT_RUMBLE_PRIMARY_STRENGTH,
   COMPANION_CHEAT_RUMBLE_PRIMARY_DURATION,
   COMPANION_CHEAT_RUMBLE_SECONDARY_STRENGTH,
   COMPANION_CHEAT_RUMBLE_SECONDARY_DURATION,
   COMPANION_CHEAT_FIELD_COUNT
};

enum companion_cheat_field_kind
{
   COMPANION_CHEAT_KIND_TEXT = 0,    /* desc, code */
   COMPANION_CHEAT_KIND_CHOICE,      /* one of min..max, labelled */
   COMPANION_CHEAT_KIND_NUMBER,      /* min..max */
   COMPANION_CHEAT_KIND_BOOL
};

typedef struct companion_cheat_field_info
{
   unsigned label;     /* enum msg_hash_enums: the field's name */
   unsigned kind;      /* enum companion_cheat_field_kind */
   unsigned min;
   unsigned max;
   bool     hex;       /* shown as hexadecimal too */
} companion_cheat_field_info_t;

/* True when @field applies to cheat @i, with what it takes in @info. */
bool companion_cheats_field(size_t i, enum companion_cheat_field field,
      companion_cheat_field_info_t *info);
/* Text of a TEXT field: borrowed, valid until the next edit. */
const char *companion_cheats_field_text(size_t i,
      enum companion_cheat_field field);
bool companion_cheats_field_set_text(size_t i,
      enum companion_cheat_field field, const char *text);
/* Value of a CHOICE, NUMBER or BOOL field. */
unsigned companion_cheats_field_value(size_t i,
      enum companion_cheat_field field);
/* Held to the field's range; false when it does not apply. */
bool companion_cheats_field_set_value(size_t i,
      enum companion_cheat_field field, unsigned value);
/* The label of choice @value of a CHOICE field. */
const char *companion_cheats_field_choice(
      enum companion_cheat_field field, unsigned value);

/* --- Search ----------------------------------------------------------
 * "Start or continue cheat search": the memory of the running core is
 * compared against what it held at the last search, and the addresses
 * that still match are kept. The match list is what the menu's search
 * page walks one match at a time; a frontend shows it as a table. */

enum companion_cheats_search
{
   COMPANION_CHEATS_SEARCH_EXACT = 0,  /* equal to the entered value */
   COMPANION_CHEATS_SEARCH_LT,         /* the rest: against the last search */
   COMPANION_CHEATS_SEARCH_LTE,
   COMPANION_CHEATS_SEARCH_GT,
   COMPANION_CHEATS_SEARCH_GTE,
   COMPANION_CHEATS_SEARCH_EQ,
   COMPANION_CHEATS_SEARCH_NEQ,
   COMPANION_CHEATS_SEARCH_EQPLUS,     /* equal to before + the entered value */
   COMPANION_CHEATS_SEARCH_EQMINUS,    /* equal to before - the entered value */
   COMPANION_CHEATS_SEARCH_COUNT
};

typedef struct companion_cheats_match
{
   unsigned address;
   unsigned mask;   /* what a cheat on it needs, as the menu makes it */
   unsigned curr;   /* now */
   unsigned prev;   /* at the last search */
} companion_cheats_match_t;

/* True once a search was started on the core's memory. */
bool companion_cheats_search_active(void);
/* Starts it, or starts it over with every address a match. False when
 * the core has no memory to search. */
bool companion_cheats_search_start(void);

/* The size of what is searched: 0..5 for 1, 2 and 4 bits, then 1, 2
 * and 4 bytes (the labels are companion_cheats_field_choice() of
 * COMPANION_CHEAT_SEARCH_SIZE). A new size starts the search over. */
unsigned companion_cheats_search_size(void);
bool companion_cheats_search_set_size(unsigned size);
/* The largest value the size holds. */
unsigned companion_cheats_search_max_value(void);
bool companion_cheats_search_big_endian(void);
void companion_cheats_search_set_big_endian(bool on);

/* How many addresses match. */
size_t companion_cheats_search_count(void);
/* Whether the comparison takes the entered value. */
bool companion_cheats_search_uses_value(enum companion_cheats_search what);
/* The comparison's name as the menu words it, with @value in it where
 * it takes one. */
size_t companion_cheats_search_label(enum companion_cheats_search what,
      unsigned value, char *s, size_t len);
/* Compares, keeping the addresses that match; @value is held to the
 * size's range. False when no search is started. */
bool companion_cheats_search_run(enum companion_cheats_search what,
      unsigned value);

/* The matches from the @first-th, up to @max of them, in address order;
 * returns how many it gave. */
size_t companion_cheats_search_matches(size_t first,
      companion_cheats_match_t *out, size_t max);
/* A cheat on the match. */
bool companion_cheats_search_add(const companion_cheats_match_t *match);
/* A cheat on every match: the menu's limit is 100 cheats; returns
 * how many it added. */
size_t companion_cheats_search_add_all(void);
/* The match is not one any more. */
bool companion_cheats_search_remove(const companion_cheats_match_t *match);

/* Text to a number: decimal, or hexadecimal with 0x. False for
 * anything else. */
bool companion_cheats_parse_number(const char *text, unsigned *value);
size_t companion_cheats_format_value(char *s, size_t len, unsigned value,
      bool hex);

/* --- Reset ---------------------------------------------------------- */

/* True when cheat @i has a baseline to go back to, and differs
 * from it. */
bool companion_cheats_can_reset(size_t i);
bool companion_cheats_reset(size_t i);

RETRO_END_DECLS

#endif
