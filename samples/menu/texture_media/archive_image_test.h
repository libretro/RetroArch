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
   const char *member;
   struct file_archive_paths *names = file_archive_read_paths(path, "jpg|jpeg|png|bmp|tga|webp|gif");
   menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   struct menu_row_view entry;
   size_t i;
   uint32_t first = 0, second = 0, again = 0;
   bool ok = false;
   bool old_wrap = config_get_ptr()->bools.menu_navigation_wraparound_enable;
   static const struct {
      enum menu_action action;
      bool wrap;
      size_t row;
   } steps[] = {
      { MENU_ACTION_UP,   false, 0 },
      { MENU_ACTION_DOWN, false, 2 },
      { MENU_ACTION_DOWN, false, 2 },
      { MENU_ACTION_DOWN, true,  0 },
      { MENU_ACTION_UP,   true,  2 },
      { MENU_ACTION_UP,   false, 0 },
      { MENU_ACTION_DOWN, true,  2 }
   };
   if (!names || names->size < 2) goto done;
   printf("archive images: %lu members\n", (unsigned long)names->size);
   if (gfx_thumbnail_set_content_image(menu_st->thumbnail_path_data, path, "movie.mp4")
         || gfx_thumbnail_set_content_image(menu_st->thumbnail_path_data, path, "music.flac"))
   { printf("FAIL: archived streams must retain their content load path\n"); goto done; }
   menu_dirwalk_cancel(); menu_rows_clear(list); menu_rows_clear(stack);
   if (!menu_entries_append(stack, "", MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR,
            MENU_ENUM_LABEL_LOAD_CONTENT_LIST, FILE_TYPE_DIRECTORY, 0, 0, NULL)
         || !menu_entries_append(stack, path, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR,
            MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN, FILE_TYPE_DIRECTORY, 0, 0, NULL)) goto done;
   /* Model a mixed browser list around two real, decodable members. */
   for (i = 0, member = names->names; i < 2; i++, member += strlen(member) + 1)
   {
      if (!menu_entries_append(list, member, "", MENU_ENUM_LABEL_FILE_BROWSER_IMAGE_OPEN_WITH_VIEWER,
               FILE_TYPE_IMAGEVIEWER, 0, 0, NULL)) goto done;
      if (!menu_entries_append(list, i ? "broken.jpg" : "clip.webm", "",
               MSG_UNKNOWN, i ? FILE_TYPE_PLAIN : FILE_TYPE_MOVIE, 0, 0, NULL)) goto done;
   }
   if (!menu_entries_append(list, "..", "", MENU_ENUM_LABEL_PARENT_DIRECTORY,
            FILE_TYPE_PARENT_DIRECTORY, 0, 0, NULL)) goto done;
   menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE);
   config_get_ptr()->uints.media_player_statusbars = 2;
   config_get_ptr()->uints.gfx_thumbnails = 0;
   if (menu_st->driver_ctx->populate_entries)
      menu_st->driver_ctx->populate_entries(menu_st->userdata, path,
            MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR, FILE_TYPE_DIRECTORY);
   menu_st->selection_ptr = 0;
   draw(menu_st);
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, 0, NULL, true);
   menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 0, MENU_ACTION_OK);
   if (!media_archive_wait(menu_st, draw, picture, 0, 0, &first))
   { printf("FAIL: first ZIP member did not decode\n"); goto done; }
   for (i = 0; i < ARRAY_SIZE(steps); i++)
   {
      uint32_t expected = steps[i].row == 0 ? first : second;
      size_t current = menu_st->selection_ptr;
      config_get_ptr()->bools.menu_navigation_wraparound_enable = steps[i].wrap;
      menu_st->scroll.steps = 1;
      MENU_ENTRY_INITIALIZE(entry);
      menu_entry_get(&entry, 0, current, NULL, true);
      menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, current, steps[i].action);
      if (menu_st->selection_ptr != steps[i].row ||
            !media_archive_wait(menu_st, draw, picture, expected ? expected : first,
               expected ? -1 : 1, &again))
      {
         printf("FAIL: fullscreen step %u expected row %u, selected %u\n",
               (unsigned)i, (unsigned)steps[i].row, (unsigned)menu_st->selection_ptr);
         goto done;
      }
      if (!expected)
         second = again;
   }
   /* Some drivers handle the wheel directly instead of emitting Up/Down. */
   if (menu_st->driver_ctx->wheel_scroll &&
         menu_st->driver_ctx->wheel_scroll(menu_st->userdata, -1))
   {
      if (menu_st->selection_ptr != 0 ||
            !media_archive_wait(menu_st, draw, picture, first, -1, &again))
      { printf("FAIL: wheel up did not restore the first picture\n"); goto done; }
      if (!menu_st->driver_ctx->wheel_scroll(menu_st->userdata, 1) ||
            menu_st->selection_ptr != 2 ||
            !media_archive_wait(menu_st, draw, picture, second, -1, &again))
      { printf("FAIL: wheel down did not restore the second picture\n"); goto done; }
   }
   /* The CI fixture also contains a damaged JPEG. Visit it from each
    * neighbor, let decoding settle, then require the exact good pixels. */
   if (getenv("MEDIA_TEST_DAMAGED_IMAGE"))
   {
      for (i = 0, member = names->names; i < names->size;
            i++, member += strlen(member) + 1)
         if (string_is_equal_noncase(member, "broken.jpg"))
            break;
      if (i == names->size)
      { printf("FAIL: missing damaged JPEG fixture\n"); goto done; }
      list->list[3].type = FILE_TYPE_IMAGEVIEWER;
      for (i = 0; i < 2; i++)
      {
         enum menu_action action = i ? MENU_ACTION_UP : MENU_ACTION_DOWN;
         size_t neighbor = i ? 2 : 0;
         unsigned tick;
         MENU_ENTRY_INITIALIZE(entry);
         menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
         menu_st->driver_ctx->entry_action(menu_st->userdata, &entry,
               menu_st->selection_ptr, action);
         if (menu_st->selection_ptr != 3)
         { printf("FAIL: damaged JPEG was not selected\n"); goto done; }
         for (tick = 0; tick < 200; tick++)
         {
            uint32_t pixels;
            task_queue_check();
            draw(menu_st);
            pixels = picture(menu_st);
            if (tick >= 190 && pixels != 0 && pixels != UINT32_MAX)
            { printf("FAIL: damaged JPEG retained artwork\n"); goto done; }
            retro_sleep(1);
         }
         MENU_ENTRY_INITIALIZE(entry);
         menu_entry_get(&entry, 0, 3, NULL, true);
         menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 3, action);
         if (menu_st->selection_ptr != neighbor ||
               !media_archive_wait(menu_st, draw, picture, i ? second : first, -1, &again))
         { printf("FAIL: picture did not recover after damaged JPEG\n"); goto done; }
      }
      list->list[3].type = FILE_TYPE_PLAIN;
      printf("ok: damaged ZIP image clears and both neighbors recover\n");
   }
   /* Leave just the displayed picture eligible and try both boundaries. */
   list->list[0].type = FILE_TYPE_PLAIN;
   config_get_ptr()->bools.menu_navigation_wraparound_enable = true;
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, 2, NULL, true);
   for (i = 0; i < 2; i++)
   {
      menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 2,
            i ? MENU_ACTION_DOWN : MENU_ACTION_UP);
      if (menu_st->selection_ptr != 2 ||
            !media_archive_wait(menu_st, draw, picture, second, -1, &again))
      { printf("FAIL: navigation left the only fullscreen image\n"); goto done; }
   }
   menu_st->scroll.steps = 0;
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, 2, NULL, true);
   menu_st->driver_ctx->entry_action(menu_st->userdata, &entry, 2, MENU_ACTION_CANCEL);
   if (menu_st->selection_ptr != 2)
   { printf("FAIL: Back lost the last viewed image\n"); goto done; }
   printf("ok: fullscreen images skip other rows and honor wraparound in both directions\n");
   ok = true;
done:
   config_get_ptr()->bools.menu_navigation_wraparound_enable = old_wrap;
   free(names);
   return ok;
}
#endif
