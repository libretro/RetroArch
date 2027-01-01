/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (menu_rows.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef RARCH_MENU_ROWS_H
#define RARCH_MENU_ROWS_H

#include <stdint.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

#include <stddef.h>
#include <stdlib.h>

#include <boolean.h>

struct menu_row
{
   void *userdata;
   void *actiondata;
   char *path;
   char *label;
   char *alt;
   size_t entry_idx;
   /* An index into the list this item belongs to, so 32 bits covers
    * any list that fits in memory. Sitting next to 'type' it costs
    * nothing the padding was not already taking: one of these exists
    * per menu row, and a playlist view has one row per entry. */
   uint32_t directory_ptr;
   unsigned type;
};

typedef struct menu_rows
{
   struct menu_row *list;

   size_t capacity;
   size_t size;
   /* Driver-owned fields can have nested allocations. With no
    * destructor installed, release the field with free(). */
   void (*actiondata_free)(void *actiondata);
   void (*userdata_free)(void *userdata);
   struct menu_string_store *strings;
   /* Localised status message ID for the file browser, or zero. */
   unsigned browser_status;
   bool browser_sortable;
   /* Content preview rows can lend paths while sorting is unavailable. */
   bool browser_preview;
   /* Collect titles and identifiers without binding driver callbacks. */
   bool quick_sort_scan;
} menu_rows_t;

static INLINE void *menu_rows_get_userdata_at_offset(const menu_rows_t *list, size_t idx)
{
   if (!list || idx >= list->size)
      return NULL;
   return list->list[idx].userdata;
}

static INLINE void *menu_rows_get_actiondata_at_offset(const menu_rows_t *list, size_t idx)
{
   if (!list || idx >= list->size)
      return NULL;
   return list->list[idx].actiondata;
}

/**
 * @brief frees the list
 *
 * NOTE: This function will also free() the entries actiondata
 * and userdata fields if they are non-null. If you store complex
 * or non-contiguous data there, make sure you free it's fields
 * before calling this function or you might get a memory leak.
 *
 * @param list List to be freed
 */
void menu_rows_free(menu_rows_t *list);

bool menu_rows_deinitialize(menu_rows_t *list);

/**
 * @brief makes the list big enough to contain at least nitems
 *
 * This function will not change the capacity if nitems is smaller
 * than the current capacity.
 *
 * @param list The list to open for input
 * @param nitems Number of items to reserve space for
 * @return whether or not the operation succeeded
 */
bool menu_rows_reserve(menu_rows_t *list, size_t nitems);

bool menu_rows_append(menu_rows_t *userdata, const char *path,
      const char *label, unsigned type, size_t current_directory_ptr,
      size_t entry_index);

/**
 * menu_rows_append_owned:
 *
 * As menu_rows_append(), but a non-empty @path is a heap string
 * (malloc/strdup) the list takes over instead of copying: on success
 * the list frees it with the entry.  On failure @path stays the
 * caller's. A non-empty path or label already in this list's string
 * store stays there, without another copy.
 **/
bool menu_rows_append_owned(menu_rows_t *list, char *path,
      const char *label, unsigned type, size_t current_directory_ptr,
      size_t entry_index);

bool menu_rows_insert(menu_rows_t *list,
      const char *path, const char *label,
      unsigned type, size_t directory_ptr,
      size_t entry_idx,
      size_t idx);

void menu_rows_pop(menu_rows_t *list, size_t *directory_ptr);

void menu_rows_clear(menu_rows_t *list);

/* Release each row's actiondata immediately before its strings.
 * Destructors must not depend on earlier rows. Userdata is untouched. */
void menu_rows_clear_with_actiondata(menu_rows_t *list);

void menu_rows_free_userdata(const menu_rows_t *list, size_t index);

void menu_rows_free_actiondata(const menu_rows_t *list, size_t idx);

/* Replace the alternate text with list-owned storage for len bytes.
 * Fill the returned bytes before using the row. The trailing NUL is
 * already set. Failure leaves the previous text intact. */
char *menu_rows_alloc_alt(menu_rows_t *list, size_t index, size_t len);

void menu_rows_set_alt_at_offset(menu_rows_t *list, size_t index,
      const char *alt);

/**
 * @brief sets the label of the entry at the given offset
 *
 * The previous label (if any) is freed and replaced with a copy of
 * the supplied string.
 *
 * @param list The list containing the entry
 * @param index Offset of the entry whose label should be set
 * @param label Label to copy into the entry
 */
/**
 * Releases entry @index's label and clears the slot.
 *
 * The label may be a shared empty string rather than an allocation of
 * its own, so free()ing it directly is not safe; relabelling from
 * outside menu_rows.c goes through here or through
 * menu_rows_set_label_at_offset().
 */
void menu_rows_free_label(menu_rows_t *list, size_t index);

void menu_rows_set_label_at_offset(menu_rows_t *list, size_t index,
      const char *label);

/**
 * Registers [@s, @s + @len) as immutable storage that outlives every
 * list.  An entry path, label or alt that points into a registered
 * range is kept by pointer rather than copied, and never freed.
 *
 * Only exact, read-only objects qualify: a range covering storage that
 * is ever rewritten would change entries under their lists.  Register
 * before any other thread uses a file list; a range is never removed.
 * Registering the same start again is a no-op.
 *
 * @return false if the range is empty or the registry is full, in
 * which case strings in it are copied as before.
 */
bool menu_rows_add_static_strings(const char *s, size_t len);

/**
 * menu_rows_set_strings:
 * @list               : list to give a string store
 * @block_size         : bytes in its first block; 0 for the default
 *
 * Gives @list a store for its strings: from here every path, label and
 * alt it copies goes into blocks the list owns, one bump each, instead
 * of a strdup() each and a free() each when it is cleared.  For lists
 * built from many rows and cleared whole - a playlist, a database
 * view.  A string replaced or popped stays in its block until the list
 * is cleared; clearing keeps the largest block for the next build, and
 * menu_rows_free()/menu_rows_deinitialize() release them all.
 *
 * Strings in a registered static range, empty strings and paths handed
 * over by menu_rows_append_owned() are not copied in, and a string that
 * reached the list any other way is still free()d: only the store's own
 * bytes are skipped.  Moving the whole struct to another list moves the
 * store with it.  Do not use it on a list that is pushed and popped
 * without ever being cleared, such as a menu stack: popped strings
 * would pile up.  Calling it again on a list that has one is a no-op.
 *
 * @return false if the store could not be allocated; the list then
 * copies its strings as before.
 */
bool menu_rows_set_strings(menu_rows_t *list, size_t block_size);

/* Let the list borrow strings from a completed, immutable store.
 * The list's own store holds the reference for as long as its rows
 * or retained readers need it. Failure leaves normal copying in place. */
bool menu_rows_borrow_strings(menu_rows_t *list, struct menu_string_store *source);

/*
 * The store a list gets from menu_rows_set_strings(), for any owner of
 * many strings built at once and freed together - a parsed playlist.
 *
 * menu_string_store_new() makes one (@block_size 0 for the default),
 * with its creator holding it; menu_string_store_dup() copies a string
 * into it (NULL when no block could be had: copy it yourself), as does
 * menu_string_store_dup_len() for the first @len bytes of a string
 * (the source need not be terminated). Only
 * its holder adds to it, from one thread; menu_string_store_has() says
 * whether a pointer is in it, so its owner knows not to free() it.
 * Its strings are never freed or rewritten one by one: they live as
 * long as the store.
 *
 * menu_string_store_retain() lets another holder, on any thread, keep
 * reading its strings after their owner lets go;
 * menu_string_store_release() lets go, and the last one out frees the
 * blocks. One atomic each, no lock.
 */
struct menu_string_store *menu_string_store_new(size_t block_size);
/* Like menu_string_store_new(), with a lower maximum growth size. */
struct menu_string_store *menu_string_store_new_limited(size_t block_size,
      size_t max_block_size);
/* Reserve @size bytes including the terminator. Fill once before sharing.
 * The store owns the result. Returns NULL on allocation failure. */
char *menu_string_store_alloc(struct menu_string_store *strings, size_t size);
const char *menu_rows_shared_label(menu_rows_t *list, const char *label);

/* Cap shared-block growth when this store has a single owner.
 * Returns false while retained readers share its blocks. */
bool menu_string_store_limit_growth(struct menu_string_store *strings,
      size_t max_block_size);

char *menu_string_store_dup(struct menu_string_store *strings,
      const char *s);
char *menu_string_store_dup_len(struct menu_string_store *strings,
      const char *s, size_t len);
bool menu_string_store_has(const struct menu_string_store *strings,
      const char *s);
/* Start with a NULL hint and use it only during one walk of the same
 * retained store. The reader owns the hint. */
struct menu_string_store_block;
bool menu_string_store_has_cached(const struct menu_string_store *strings,
      const char *s, const struct menu_string_store_block **hint);

/* Freeze the current walk blocks and continue in a new head. The
 * returned snapshot is borrowed from the updated store. NULL leaves
 * the original store writable and the preview must copy its names. */
struct menu_string_store *menu_string_store_freeze_prefix(
      struct menu_string_store **store);
void menu_string_store_retain(struct menu_string_store *strings);
void menu_string_store_release(struct menu_string_store *strings);

void menu_rows_sort_on_alt(menu_rows_t *list);

bool menu_rows_search(const menu_rows_t *list, const char *needle,
      size_t *index);

RETRO_END_DECLS

#endif
