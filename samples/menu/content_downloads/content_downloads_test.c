/* Lanes for menu/menu_content_downloads.c: the Content Downloader's
 * "[#]" marker must show for an entry that finished downloading even
 * when the file is gone, because auto-extract unpacked the archive and
 * deleted it (the DOOM case: "Doom (Shareware).zip" unpacks to Doom/).
 * Each lane works in a scratch folder under this directory. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "../../../menu/menu_content_downloads.h"

static int checks   = 0;
static int failures = 0;

#define CHECK(cond, name) \
   do \
   { \
      checks++; \
      if (cond) \
         printf("  ok   %s\n", name); \
      else \
      { \
         failures++; \
         printf("  FAIL %s\n", name); \
      } \
   } while (0)

#define DIR_NAME "cd_scratch"

static void reset(void)
{
   char path[256];
   const char *names[] = { "prboom.wad", MENU_CONTENT_DOWNLOADS_RECORD };
   size_t i;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      snprintf(path, sizeof(path), DIR_NAME "/%s", names[i]);
      filestream_delete(path);
   }
   path_mkdir(DIR_NAME);
}

/* True when entry @i of @list carries the "[#]" label. */
static bool marked(menu_rows_t *list, size_t i)
{
   const char *label = list->list[i].label;
   return label && !strcmp(label, "[#]");
}

/* True when a list holding only @name gets it marked. */
static bool present(const char *name)
{
   bool ret;
   menu_rows_t list;
   memset(&list, 0, sizeof(list));
   menu_rows_append(&list, name, NULL, 0, 0, 0);
   menu_content_downloads_mark(&list, 1, DIR_NAME);
   ret = marked(&list, 0);
   menu_rows_deinitialize(&list);
   return ret;
}

static int record_lines(void)
{
   int n = 0;
   char *p;
   char *record = menu_content_downloads_load(DIR_NAME);
   if (!record)
      return 0;
   for (p = record; *p; p++)
      if (*p == '\n')
         n++;
   free(record);
   return n;
}

int main(void)
{
   printf("[on disk]\n");
   reset();
   filestream_write_file(DIR_NAME "/prboom.wad", "x", 1);
   CHECK(present("prboom.wad"), "a file in the folder is marked");
   CHECK(!present("doom1.wad"), "a file never downloaded is not");

   printf("[archive unpacked and deleted]\n");
   reset();
   CHECK(menu_content_downloads_add(DIR_NAME, "Doom (Shareware).zip"),
         "recorded");
   CHECK(present("Doom (Shareware).zip"),
         "a recorded archive is marked with no file on disk");
   CHECK(!present("Doom.zip"), "a shorter name is not matched");
   CHECK(!present("(Shareware).zip"), "a suffix of a name is not matched");
   CHECK(!present("Doom (Shareware).zip.bak"), "a longer name is not matched");

   printf("[record]\n");
   reset();
   CHECK(menu_content_downloads_load(DIR_NAME) == NULL, "no record yet");
   menu_content_downloads_add(DIR_NAME, "a.zip");
   menu_content_downloads_add(DIR_NAME, "b.zip");
   menu_content_downloads_add(DIR_NAME, "a.zip");
   CHECK(record_lines() == 2, "each name once");
   CHECK(present("a.zip") && present("b.zip"), "both names marked");
   CHECK(!menu_content_downloads_add(DIR_NAME, "bad\nname.zip"),
         "a name with a line break is refused");
   CHECK(!present("bad") && !present("name.zip"),
         "and nothing of it is recorded");

   printf("[a list is marked]\n");
   reset();
   {
      menu_rows_t list;
      memset(&list, 0, sizeof(list));
      menu_rows_append(&list, "never.zip",    NULL, 0, 0, 0);
      menu_rows_append(&list, "prboom.wad",   NULL, 0, 0, 0);
      menu_rows_append(&list, "recorded.zip", NULL, 0, 0, 0);
      menu_rows_append(&list, "beyond.zip",   NULL, 0, 0, 0);
      menu_content_downloads_add(DIR_NAME, "recorded.zip");
      menu_content_downloads_add(DIR_NAME, "beyond.zip");
      filestream_write_file(DIR_NAME "/prboom.wad", "x", 1);
      /* The fallback entry a list appends after its own lines is past
       * @count, and is left alone. */
      menu_content_downloads_mark(&list, 3, DIR_NAME);
      CHECK(!marked(&list, 0), "an entry never downloaded is not marked");
      CHECK(marked(&list, 1), "an entry on disk is marked");
      CHECK(marked(&list, 2), "a recorded entry is marked");
      CHECK(!marked(&list, 3), "an entry past the count is not touched");
      menu_content_downloads_mark(&list, 3, NULL);
      CHECK(marked(&list, 1), "no folder leaves the list as it was");
      menu_rows_deinitialize(&list);
   }

   printf("[names equal but for case]\n");
   reset();
   {
      menu_rows_t list;
      memset(&list, 0, sizeof(list));
      menu_rows_append(&list, "a.zip",    NULL, 0, 0, 0);
      menu_rows_append(&list, "DOOM.zip", NULL, 0, 0, 0);
      menu_rows_append(&list, "Doom.zip", NULL, 0, 0, 0);
      menu_rows_append(&list, "doom.zip", NULL, 0, 0, 0);
      menu_rows_append(&list, "z.zip",    NULL, 0, 0, 0);
      /* The search lands on the middle one: one is before it, one after */
      menu_content_downloads_add(DIR_NAME, "DOOM.zip");
      menu_content_downloads_add(DIR_NAME, "doom.zip");
      menu_content_downloads_mark(&list, 5, DIR_NAME);
      CHECK(marked(&list, 1) && marked(&list, 3), "both names recorded are marked");
      CHECK(!marked(&list, 2), "the other spelling is not");
      menu_rows_deinitialize(&list);
   }

   reset();
   printf("%d checks, %d failures\n", checks, failures);
   return failures ? 1 : 0;
}
