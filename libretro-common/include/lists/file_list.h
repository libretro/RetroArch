/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (file_list.h).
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

#ifndef __LIBRETRO_SDK_FILE_LIST_H__
#define __LIBRETRO_SDK_FILE_LIST_H__

#include <stdint.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#include <stddef.h>
#include <stdlib.h>

#include <boolean.h>

struct item_file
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

typedef struct file_list
{
   struct item_file *list;

   size_t capacity;
   size_t size;
   /* Optional destructor for item_file::actiondata.  NULL means the
    * actiondata is a plain block and free() is enough, which is what
    * every user outside the menu wants.  The menu sets this because
    * its actiondata owns further allocations; without it every path
    * that can destroy a list -- and there are seven, spread across
    * menu_driver.c, xmb.c and ozone.c -- would have to know how to
    * take one apart.
    *
    * Every file_list_t in tree is either calloc()ed, memset() to zero,
    * embedded in a calloc()ed handle, or field-initialised in
    * menu_list_new(), so this defaults to NULL without any caller
    * change. */
   void (*actiondata_free)(void *actiondata);

   /* Optional destructor for item_file::userdata, on the same terms as
    * actiondata_free above.  NULL means the userdata is a plain block
    * and free() is enough.
    *
    * The menu drivers set this because their userdata -- an xmb_node_t
    * or an ozone_node_t -- owns further allocations.  Without it, the
    * two of them had to reach every list that could hold a node and
    * free it themselves before handing the list on, which is what
    * xmb_free_list_nodes() and ozone_free_list_nodes() exist for; any
    * path that reached file_list_free_userdata() without that pairing
    * -- file_list_pop() on the menu stack, among others -- free()d the
    * node and leaked the strings inside it. */
   void (*userdata_free)(void *userdata);

   /* Optional store for the list's strings: see file_list_set_strings().
    * NULL, as every file_list_t in tree is created, keeps one strdup()
    * per path, label and alt, as before. */
   struct file_list_strings *strings;
   /* Localised status message ID for the file browser, or zero. */
   unsigned browser_status;
   bool browser_sortable;
   /* Content preview rows can lend paths while sorting is unavailable. */
   bool browser_preview;
} file_list_t;

void *file_list_get_userdata_at_offset(const file_list_t *list,
      size_t index);

void *file_list_get_actiondata_at_offset(const file_list_t *list,
      size_t index);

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
void file_list_free(file_list_t *list);

bool file_list_deinitialize(file_list_t *list);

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
bool file_list_reserve(file_list_t *list, size_t nitems);

bool file_list_append(file_list_t *userdata, const char *path,
      const char *label, unsigned type, size_t current_directory_ptr,
      size_t entry_index);

/**
 * file_list_append_owned:
 *
 * As file_list_append(), but a non-empty @path is a heap string
 * (malloc/strdup) the list takes over instead of copying: on success
 * the list frees it with the entry.  On failure @path stays the
 * caller's. A non-empty path or label already in this list's string
 * store stays there, without another copy.
 **/
bool file_list_append_owned(file_list_t *list, char *path,
      const char *label, unsigned type, size_t current_directory_ptr,
      size_t entry_index);

bool file_list_insert(file_list_t *list,
      const char *path, const char *label,
      unsigned type, size_t directory_ptr,
      size_t entry_idx,
      size_t idx);

void file_list_pop(file_list_t *list, size_t *directory_ptr);

void file_list_clear(file_list_t *list);

/* Release each row's actiondata immediately before its strings.
 * Destructors must not depend on earlier rows. Userdata is untouched. */
void file_list_clear_with_actiondata(file_list_t *list);

void file_list_free_userdata(const file_list_t *list, size_t index);

void file_list_free_actiondata(const file_list_t *list, size_t idx);

/* Replace the alternate text with list-owned storage for len bytes.
 * Fill the returned bytes before using the row. The trailing NUL is
 * already set. Failure leaves the previous text intact. */
char *file_list_alloc_alt(file_list_t *list, size_t index, size_t len);

void file_list_set_alt_at_offset(file_list_t *list, size_t index,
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
 * outside file_list.c goes through here or through
 * file_list_set_label_at_offset().
 */
void file_list_free_label(file_list_t *list, size_t index);

void file_list_set_label_at_offset(file_list_t *list, size_t index,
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
bool file_list_add_static_strings(const char *s, size_t len);

/**
 * file_list_set_strings:
 * @list               : list to give a string store
 * @block_size         : bytes in its first block; 0 for the default
 *
 * Gives @list a store for its strings: from here every path, label and
 * alt it copies goes into blocks the list owns, one bump each, instead
 * of a strdup() each and a free() each when it is cleared.  For lists
 * built from many rows and cleared whole - a playlist, a database
 * view.  A string replaced or popped stays in its block until the list
 * is cleared; clearing keeps the largest block for the next build, and
 * file_list_free()/file_list_deinitialize() release them all.
 *
 * Strings in a registered static range, empty strings and paths handed
 * over by file_list_append_owned() are not copied in, and a string that
 * reached the list any other way is still free()d: only the store's own
 * bytes are skipped.  Moving the whole struct to another list moves the
 * store with it.  Do not use it on a list that is pushed and popped
 * without ever being cleared, such as a menu stack: popped strings
 * would pile up.  Calling it again on a list that has one is a no-op.
 *
 * @return false if the store could not be allocated; the list then
 * copies its strings as before.
 */
bool file_list_set_strings(file_list_t *list, size_t block_size);

/* Let the list borrow strings from a completed, immutable store.
 * The list's own store holds the reference for as long as its rows
 * or retained readers need it. Failure leaves normal copying in place. */
bool file_list_borrow_strings(file_list_t *list, struct file_list_strings *source);

/*
 * The store a list gets from file_list_set_strings(), for any owner of
 * many strings built at once and freed together - a parsed playlist.
 *
 * file_list_strings_new() makes one (@block_size 0 for the default),
 * with its creator holding it; file_list_strings_dup() copies a string
 * into it (NULL when no block could be had: copy it yourself), as does
 * file_list_strings_dup_len() for the first @len bytes of a string
 * (the source need not be terminated). Only
 * its holder adds to it, from one thread; file_list_strings_has() says
 * whether a pointer is in it, so its owner knows not to free() it.
 * Its strings are never freed or rewritten one by one: they live as
 * long as the store.
 *
 * file_list_strings_retain() lets another holder, on any thread, keep
 * reading its strings after their owner lets go;
 * file_list_strings_release() lets go, and the last one out frees the
 * blocks. One atomic each, no lock.
 */
struct file_list_strings *file_list_strings_new(size_t block_size);
/* Reserve @size bytes including the terminator. Fill once before sharing.
 * The store owns the result. Returns NULL on allocation failure. */
char *file_list_strings_alloc(struct file_list_strings *strings, size_t size);
const char *file_list_shared_label(file_list_t *list, const char *label);

char *file_list_strings_dup(struct file_list_strings *strings,
      const char *s);
char *file_list_strings_dup_len(struct file_list_strings *strings,
      const char *s, size_t len);
bool file_list_strings_has(const struct file_list_strings *strings,
      const char *s);
void file_list_strings_retain(struct file_list_strings *strings);
void file_list_strings_release(struct file_list_strings *strings);

void file_list_sort_on_alt(file_list_t *list);

void file_list_sort_on_type(file_list_t *list);

bool file_list_search(const file_list_t *list, const char *needle,
      size_t *index);

RETRO_END_DECLS

#endif
