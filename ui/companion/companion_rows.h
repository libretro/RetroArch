#ifndef COMPANION_ROWS_H
#define COMPANION_ROWS_H

#include <lists/dir_list.h>
#include "../../menu/menu_rows.h"
#include <retro_inline.h>

struct companion_row
{
   const char *text;
   int type;
};

struct companion_rows
{
   struct companion_row *rows;
   size_t size, capacity;
   struct menu_string_store *strings;
};

static INLINE struct companion_rows *companion_rows_new(void)
{
   return (struct companion_rows*)calloc(1, sizeof(struct companion_rows));
}

static INLINE void companion_rows_free(struct companion_rows *list)
{
   if (list)
   {
      menu_string_store_release(list->strings);
      free(list->rows);
      free(list);
   }
}

static INLINE bool companion_rows_append(struct companion_rows *list,
      const char *text, int type)
{
   struct companion_row *row;
   if (!list)
      return false;
   if (list->size == list->capacity)
   {
      size_t capacity = list->capacity ? list->capacity * 2 : 8;
      if (list->capacity > SIZE_MAX / sizeof(*row) / 2)
         return false;
      row = (struct companion_row*)realloc(list->rows, capacity * sizeof(*row));
      if (!row)
         return false;
      list->rows = row;
      list->capacity = capacity;
   }
   if (!list->strings && !(list->strings = menu_string_store_new(256)))
      return false;
   row = &list->rows[list->size];
   if (!(row->text = menu_string_store_dup(list->strings, text)))
      return false;
   row->type = type;
   list->size++;
   return true;
}

static INLINE bool companion_rows_emit(void *ctx, const char *path, int type)
{
   return companion_rows_append((struct companion_rows*)ctx, path, type);
}

static INLINE struct companion_rows *companion_rows_read(const char *dir,
      bool hidden, bool compressed)
{
   struct companion_rows *list = companion_rows_new();
   dir_list_iter_t *iter;
   if (!list)
      return NULL;
   iter = dir_list_iter_new_path_sink(dir, NULL, true, hidden, compressed,
         companion_rows_emit, list);
   if (!iter || dir_list_iter_step(iter, NULL, NULL) != 1)
   {
      companion_rows_free(list);
      list = NULL;
   }
   if (iter)
      dir_list_iter_free(iter);
   return list;
}

static INLINE int companion_row_compare(const void *a, const void *b)
{
   const struct companion_row *left  = (const struct companion_row*)a;
   const struct companion_row *right = (const struct companion_row*)b;
   if (left->type != right->type)
      return right->type - left->type;
   return dir_list_compare_paths(left->text, right->text, false);
}

static INLINE int companion_row_compare_stems(const void *a, const void *b)
{
   const struct companion_row *left  = (const struct companion_row*)a;
   const struct companion_row *right = (const struct companion_row*)b;
   if (left->type != right->type)
      return right->type - left->type;
   return dir_list_compare_paths(left->text, right->text, true);
}

#endif
