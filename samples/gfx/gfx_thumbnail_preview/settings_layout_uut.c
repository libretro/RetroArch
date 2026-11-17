/* Compiled with UUT_CFLAGS so settings_t here has the exact layout
 * gfx/gfx_thumbnail.c sees.  The stub pokes its config blob through
 * these exports, keeping the offset tied to configuration.h by the
 * compiler rather than by hand. */
#include <stddef.h>

#include "configuration.h"

const size_t settings_layout_sizeof = sizeof(settings_t);
const size_t settings_layout_preview_audio_off =
      offsetof(settings_t, bools.menu_thumbnail_preview_audio);
const size_t settings_layout_preview_threads_off =
      offsetof(settings_t, uints.menu_thumbnail_preview_threads);
const size_t settings_layout_gfx_thumbnails_off =
      offsetof(settings_t, uints.gfx_thumbnails);
const size_t settings_layout_dir_thumbnails_off =
      offsetof(settings_t, paths.directory_thumbnails);
const size_t settings_layout_sort_states_off =
      offsetof(settings_t, bools.sort_savestates_enable);
const size_t settings_layout_sort_states_by_content_off =
      offsetof(settings_t, bools.sort_savestates_by_content_enable);

/* The menu, runloop and playlist entry gfx_savestate_thumbnail_get_path
 * reads when the menu is on a playlist entry and no core is running,
 * laid into the stubs' blobs with the UUT's own struct layouts. Returns
 * the entry the stub playlist hands out, or NULL when a blob is too
 * small for its struct. */
#include <string.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <file/file_path.h>
#include "menu/menu_driver.h"
#include "runloop.h"
#include "playlist.h"

const void *layout_savestate_entry_setup(void *menu_blob, size_t menu_size,
      void *runloop_blob, size_t runloop_size,
      const char *savestate_dir, const char *entry_path)
{
   static menu_handle_t         handle;
   static struct playlist_entry entry;
   static char                  path[256];
   struct menu_state *menu_st  = (struct menu_state*)menu_blob;
   runloop_state_t *runloop_st = (runloop_state_t*)runloop_blob;

   if (     menu_size    < sizeof(*menu_st)
         || runloop_size < sizeof(*runloop_st))
      return NULL;

   memset(&handle, 0, sizeof(handle));
   memset(&entry, 0, sizeof(entry));
   strlcpy(path, entry_path, sizeof(path));
   entry.path           = path;
   menu_st->driver_data = &handle;
   runloop_st->flags   &= ~RUNLOOP_FLAG_CORE_RUNNING;
   strlcpy(runloop_st->savestate_dir, savestate_dir,
         sizeof(runloop_st->savestate_dir));
   return &entry;
}

/* The core loaded, whose name states sort by */
int layout_savestate_core_set(void *runloop_blob, size_t runloop_size,
      const char *core)
{
   if (runloop_size < sizeof(runloop_state_t))
      return 0;
   ((runloop_state_t*)runloop_blob)->system.info.library_name = core;
   return 1;
}

/* runloop.c's runloop_archive_kept_name(): folders that climb and the
 * archive's name are one folder's, a "_" for each ".", "/", "\\" and "#",
 * then their checksum */
void runloop_archive_kept_name(char *s, size_t len, const char *path)
{
   const char *part  = path_get_archive_delim(path) + 1;
   bool climbs       = !strncmp(part, "../", 3) || strstr(part, "/../");
   char *arc;
   strlcpy(s, path, len);
   s[part - 1 - path] = '\0';
   arc = (char*)path_basename(s);
   strlcpy(arc, climbs ? path + (arc - s) : part, len - (arc - s));
   if (climbs)
   {
      char *end    = strrchr(arc, '/');
      uint32_t crc = encoding_crc32(0, (const uint8_t*)arc, end - arc);
      for (; arc < end; arc++)
         if (strchr("./\\#", *arc))
            *arc = '_';
      snprintf(end, len - (end - s), "_%08lx/%s", (unsigned long)crc,
            path_basename_nocompression(path));
   }
   path_remove_extension(s);
}

void layout_savestate_options(bool block, bool by_folder, bool by_core)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings = config_get_ptr();
   runloop_st->system.info.block_extract = block;
   runloop_st->system.info.library_name = "TestCore";
   settings->bools.sort_savestates_by_content_enable = by_folder;
   settings->bools.sort_savestates_enable = by_core;
}
