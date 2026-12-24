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

#include <compat/posix_string.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_content_downloads.h"

char *menu_content_downloads_load(const char *dir)
{
   char path[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0;

   if (!dir || !*dir)
      return NULL;
   fill_pathname_join_special(path, dir, MENU_CONTENT_DOWNLOADS_RECORD,
         sizeof(path));
   if (!path_is_valid(path) || !filestream_read_file(path, &buf, &len))
      return NULL;
   /* filestream_read_file() NUL-terminates what it returns. */
   return (char*)buf;
}

/* True when @name is one whole line of @record. */
static bool content_downloads_has(const char *record, const char *name)
{
   size_t len = strlen(name);
   const char *p;

   if (!record || !len)
      return false;
   for (p = record; (p = strstr(p, name)); p++)
      if (     (p == record || p[-1] == '\n')
            && (p[len] == '\n' || p[len] == '\0'))
         return true;
   return false;
}

bool menu_content_downloads_add(const char *dir, const char *name)
{
   char path[PATH_MAX_LENGTH];
   RFILE *file;
   char *record;
   bool ret = false;

   /* One name per line, so a name may not carry a line break. */
   if (     !dir || !*dir || !name || !*name
         || strchr(name, '\n') || strchr(name, '\r'))
      return false;

   record = menu_content_downloads_load(dir);
   if (content_downloads_has(record, name))
   {
      free(record);
      return true;
   }
   free(record);

   fill_pathname_join_special(path, dir, MENU_CONTENT_DOWNLOADS_RECORD,
         sizeof(path));
   /* UPDATE_EXISTING cannot create the file, so the first name opens
    * it plain. */
   if ((file = filestream_open(path,
               path_is_valid(path)
             ? RETRO_VFS_FILE_ACCESS_WRITE
             | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING
             : RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      size_t len = strlen(name);
      filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END);
      ret =    filestream_write(file, name, len) == (int64_t)len
            && filestream_write(file, "\n", 1)   == 1;
      ret = filestream_close(file) == 0 && ret;
   }
   return ret;
}

/* The order menu_rows_sort_on_alt() leaves a list in */
static int content_downloads_cmp(const void *key, const void *elem)
{
   const struct menu_row *e = (const struct menu_row*)elem;
   return strcasecmp((const char*)key, e->alt ? e->alt : e->path);
}

static void content_downloads_mark_name(menu_rows_t *list, size_t count,
      const char *name)
{
   size_t i;
   const struct menu_row *hit;

   if (!*name || !(hit = (const struct menu_row*)bsearch(name,
               list->list, count, sizeof(list->list[0]),
               content_downloads_cmp)))
      return;

   /* The sort ignores case; the name has to match exactly, and
    * may sit anywhere in a run of names equal but for case */
   i = (size_t)(hit - list->list);
   while (i > 0 && !content_downloads_cmp(name, &list->list[i - 1]))
      i--;
   for (; i < count && !content_downloads_cmp(name, &list->list[i]); i++)
      if (list->list[i].path && string_is_equal(list->list[i].path, name))
         menu_rows_set_label_at_offset(list, i, "[#]");
}

void menu_content_downloads_mark(menu_rows_t *list, size_t count,
      const char *dir)
{
   struct RDIR *rdir;
   char *record;

   if (!list || !dir || !*dir)
      return;
   if (count > list->size)
      count = list->size;
   if (!count)
      return;

   /* One read of the folder rather than a stat() of every entry: a
    * category lists hundreds of files and most folders hold none of
    * them, or do not exist at all, and on Android a stat through SAF is
    * a round trip each. */
   if ((rdir = retro_opendir_include_hidden(dir, true)))
   {
      while (retro_readdir(rdir) > 0)
      {
         const char *name = retro_dirent_get_name(rdir);
         if (name)
            content_downloads_mark_name(list, count, name);
      }
      retro_closedir(rdir);
   }

   if ((record = menu_content_downloads_load(dir)))
   {
      char *line = record;
      while (line)
      {
         char *end = strchr(line, '\n');
         if (end)
            *end++ = '\0';
         content_downloads_mark_name(list, count, line);
         line = end;
      }
      free(record);
   }
}
