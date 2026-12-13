/* Real archive members through the menu and incremental image tasks. */
#ifndef MEDIA_ARCHIVE_IMAGE_TEST_H
#define MEDIA_ARCHIVE_IMAGE_TEST_H
#include <file/archive_file.h>
#include "../../../menu/menu_dirwalk.h"

static uint32_t media_archive_upload_hash;
static uint32_t media_archive_hash(const void *pixels, size_t bytes)
{
   const uint8_t *p = (const uint8_t*)pixels;
   uint32_t hash = 2166136261U;
   size_t i;
   if (!p || !bytes) return 0;
   for (i = 0; i < 128; i++) hash = (hash ^ p[(bytes - 1) * i / 127]) * 16777619U;
   return hash;
}

static bool media_archive_wait(struct menu_state *menu_st,
      void (*draw)(struct menu_state*), uint32_t (*picture)(struct menu_state*),
      uint32_t expected, int comparison, uint32_t *hash)
{
   unsigned tick, stable = 0;
   uint32_t last = 0;
   for (tick = 0; tick < 3000; tick++)
   {
      task_queue_check(); draw(menu_st);
      *hash = picture(menu_st);
      if (*hash == UINT32_MAX) return false;
      if (*hash && (!comparison || (comparison > 0 ? *hash != expected : *hash == expected)))
      {
         stable = *hash == last ? stable + 1 : 0;
         if (stable >= 4) return true;
      }
      else stable = 0;
      last = *hash;
      retro_sleep(1);
   }
   return false;
}

static bool media_archive_images(struct menu_state *menu_st, const char *path,
      void (*draw)(struct menu_state*), uint32_t (*picture)(struct menu_state*))
{
   struct string_list *names = file_archive_get_file_list(path, "jpg|jpeg|png|bmp|tga|webp|gif");
   file_list_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   file_list_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   menu_entry_t entry;
   size_t i;
   uint32_t first = 0, second = 0, again = 0;
   bool ok = false;
   if (!names || names->size < 2) goto done;
   printf("archive images: %lu members\n", (unsigned long)names->size);
   if (gfx_thumbnail_set_content_image(menu_st->thumbnail_path_data, path, "movie.mp4")
         || gfx_thumbnail_set_content_image(menu_st->thumbnail_path_data, path, "music.flac"))
   { printf("FAIL: archived streams must retain their content load path\n"); goto done; }
   menu_dirwalk_cancel(); file_list_clear(list); file_list_clear(stack);
   if (!menu_entries_append(stack, "", MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR,
            MENU_ENUM_LABEL_LOAD_CONTENT_LIST, FILE_TYPE_DIRECTORY, 0, 0, NULL)
         || !menu_entries_append(stack, path, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR,
            MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN, FILE_TYPE_DIRECTORY, 0, 0, NULL)) goto done;
   for (i = 0; i < names->size; i++)
      if (!menu_entries_append(list, names->elems[i].data, "", MENU_ENUM_LABEL_FILE_BROWSER_IMAGE_OPEN_WITH_VIEWER,
               FILE_TYPE_IMAGEVIEWER, 0, 0, NULL)) goto done;
   menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE);
   menu_st->selection_ptr = 0;
   config_get_ptr()->uints.media_player_statusbars = 2;
   config_get_ptr()->uints.gfx_thumbnails = 0;
   if (menu_st->driver_ctx->populate_entries)
      menu_st->driver_ctx->populate_entries(menu_st->userdata, path,
            MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR, FILE_TYPE_DIRECTORY);
   draw(menu_st);
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, 0, NULL, true);
   menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 0, MENU_ACTION_OK);
   if (!media_archive_wait(menu_st, draw, picture, 0, 0, &first))
   { printf("FAIL: first ZIP member did not decode\n"); goto done; }
   printf("ok: first ZIP member rendered (%08x)\n", first);
   menu_st->scroll.steps = 1;
   menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 0, MENU_ACTION_DOWN);
   if (menu_st->selection_ptr != 1 || !media_archive_wait(menu_st, draw, picture, first, 1, &second))
   { printf("FAIL: next ZIP member did not replace the image\n"); goto done; }
   printf("ok: next ZIP member rendered (%08x)\n", second);
   menu_st->scroll.steps = 1;
   menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 1, MENU_ACTION_UP);
   if (menu_st->selection_ptr != 0 || !media_archive_wait(menu_st, draw, picture, first, -1, &again))
   { printf("FAIL: previous ZIP member was not restored\n"); goto done; }
   printf("ok: previous ZIP member restored exactly\n");
   menu_st->scroll.steps = 0;
   menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 0, MENU_ACTION_CANCEL);
   ok = true;
done:
   string_list_free(names);
   return ok;
}
#endif
