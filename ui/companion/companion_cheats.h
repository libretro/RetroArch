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
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* The Cheats window of the desktop companions, as state a frontend
 * draws: the cheat list, one cheat's fields, and the cheat search.
 *
 * Cheats are addressed by their index in the list. The view is the
 * rows the filter lets through; companion_cheats_view_cheat() gives the
 * cheat of a row. Text is lent: valid until the list next changes.
 *
 * Reset puts a cheat back to what it was when the list was first seen
 * here; a change made elsewhere (the menu, a load) starts over. */

enum companion_cheats_flag
{
   COMPANION_CHEATS_F_APPLY_AFTER_LOAD   = 1 << 0,
   COMPANION_CHEATS_F_APPLY_AFTER_TOGGLE = 1 << 1,
   COMPANION_CHEATS_F_BIG_ENDIAN         = 1 << 2, /* of the search */
   COMPANION_CHEATS_F_HEX                = 1 << 3, /* search values */
   /* read only */
   COMPANION_CHEATS_F_CORE               = 1 << 4, /* a core runs */
   COMPANION_CHEATS_F_SEARCHING          = 1 << 5,
   COMPANION_CHEATS_F_MOVABLE            = 1 << 6  /* no filter */
};

typedef struct companion_cheats_status
{
   size_t rows;          /* of the view */
   size_t matches;
   unsigned flags;       /* COMPANION_CHEATS_F_* */
   unsigned search_size; /* 0..5: 1, 2, 4 bits, 1, 2, 4 bytes */
} companion_cheats_status_t;

typedef struct companion_cheats_row
{
   const char *desc;
   const char *code;     /* "" for a cheat of the core's memory */
   char location[32];    /* its address, or the start of its code */
   bool enabled;
   bool can_reset;
} companion_cheats_row_t;

enum companion_cheats_text
{
   COMPANION_CHEATS_TEXT_FILE = 0, /* "Current cheat: name" */
   COMPANION_CHEATS_TEXT_MATCHES,  /* "n matches" */
   COMPANION_CHEATS_TEXT_ADD_ALL   /* "Add n Matches to the List" */
};

enum companion_cheats_action
{
   /* the list's: Manage */
   COMPANION_CHEATS_LOAD_REPLACE = 0, /* @arg: the file */
   COMPANION_CHEATS_LOAD_APPEND,      /* @arg: the file */
   COMPANION_CHEATS_SAVE_AS,          /* @arg: a path, or a name */
   COMPANION_CHEATS_ADD_TOP,
   COMPANION_CHEATS_ADD_BOTTOM,
   COMPANION_CHEATS_DELETE_ALL,
   COMPANION_CHEATS_RELOAD_GAME,
   /* one cheat's: its menu */
   COMPANION_CHEATS_ADD_AFTER,
   COMPANION_CHEATS_ADD_BEFORE,
   COMPANION_CHEATS_COPY_AFTER,
   COMPANION_CHEATS_COPY_BEFORE,
   COMPANION_CHEATS_REMOVE,
   /* one cheat's: its buttons */
   COMPANION_CHEATS_RESET,
   COMPANION_CHEATS_TOGGLE,
   COMPANION_CHEATS_MOVE_UP,
   COMPANION_CHEATS_MOVE_DOWN,
   COMPANION_CHEATS_APPLY,
   COMPANION_CHEATS_ACTION_COUNT
};
#define COMPANION_CHEATS_MANAGE_LAST COMPANION_CHEATS_RELOAD_GAME
#define COMPANION_CHEATS_ROW_FIRST   COMPANION_CHEATS_ADD_AFTER
#define COMPANION_CHEATS_ROW_LAST    COMPANION_CHEATS_REMOVE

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
   COMPANION_CHEAT_KIND_TEXT = 0,    /* typed text */
   COMPANION_CHEAT_KIND_NUMBER,      /* typed number, min..max */
   COMPANION_CHEAT_KIND_CHOICE,      /* one of min..max, labelled */
   COMPANION_CHEAT_KIND_BOOL
};

/* A change to the field changes which fields apply: build them again */
#define COMPANION_CHEAT_FIELD_RELAYOUT 1u

typedef struct companion_cheat_field_info
{
   unsigned label;     /* enum msg_hash_enums */
   unsigned kind;      /* enum companion_cheat_field_kind */
   unsigned min;
   unsigned max;
   unsigned flags;     /* COMPANION_CHEAT_FIELD_* */
} companion_cheat_field_info_t;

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

/* What companion_cheats_changes() reports */
#define COMPANION_CHEATS_CHANGED_LIST    1u
#define COMPANION_CHEATS_CHANGED_MATCHES 2u

#ifdef HAVE_CHEATS

bool companion_cheats_available(void);
void companion_cheats_status(companion_cheats_status_t *st);
void companion_cheats_set_flag(unsigned flag, bool on);
/* What changed elsewhere since the last call: the window draws again */
unsigned companion_cheats_changes(void);
size_t companion_cheats_text(enum companion_cheats_text which,
      char *s, size_t len);

/* The rows of the cheats whose description holds @filter (any case);
 * NULL keeps the filter it has. Returns how many rows. */
size_t companion_cheats_view(const char *filter);
size_t companion_cheats_view_cheat(size_t row);
bool companion_cheats_row(size_t cheat, companion_cheats_row_t *row);

const char *companion_cheats_action_label(enum companion_cheats_action what);
/* True when it did what it names: the list changed, draw it again */
bool companion_cheats_action(enum companion_cheats_action what,
      size_t cheat, const char *arg);
/* Cheat @from to place @to: the drag of a row */
bool companion_cheats_move(size_t from, size_t to);
/* Where a Load or Save picker starts */
bool companion_cheats_browse_dir(char *dir, size_t len);

/* One cheat's fields, those that apply to it in the menu's order */
bool companion_cheats_field(size_t cheat, enum companion_cheat_field field,
      companion_cheat_field_info_t *info);
/* TEXT: its text, lent; NUMBER: written to @s, "262 (0x106)" */
const char *companion_cheats_field_text(size_t cheat,
      enum companion_cheat_field field, char *s, size_t len);
/* TEXT as typed; NUMBER as "262", "0x106" or "262 (0x106)" */
bool companion_cheats_field_set_text(size_t cheat,
      enum companion_cheat_field field, const char *text);
unsigned companion_cheats_field_value(size_t cheat,
      enum companion_cheat_field field);
/* Held to the field's range */
bool companion_cheats_field_set_value(size_t cheat,
      enum companion_cheat_field field, unsigned value);
const char *companion_cheats_field_choice(enum companion_cheat_field field,
      unsigned value);

/* The search: @text is the value box, read as the HEX flag says */
bool companion_cheats_search_start(void);
bool companion_cheats_search_set_size(unsigned size);
/* Whether the comparison takes a value, and whether it can run */
bool companion_cheats_search_uses_value(enum companion_cheats_search what);
bool companion_cheats_search_ready(enum companion_cheats_search what,
      const char *text);
size_t companion_cheats_search_label(enum companion_cheats_search what,
      const char *text, char *s, size_t len);
bool companion_cheats_search_run(enum companion_cheats_search what,
      const char *text);

/* Match @ordinal, in address order: @column 0 its address, 1 its value
 * now, 2 at the last search. The value is read from the core. */
size_t companion_cheats_match_text(size_t ordinal, unsigned column,
      char *s, size_t len);
/* A cheat on the match, with its value now */
bool companion_cheats_match_add(size_t ordinal);
/* The matches after it move up by one */
bool companion_cheats_match_remove(size_t ordinal);
size_t companion_cheats_match_add_all(void);

#else

static INLINE bool companion_cheats_available(void)
{
   return false;
}

static INLINE unsigned companion_cheats_changes(void)
{
   return 0;
}

#endif

RETRO_END_DECLS

#endif
