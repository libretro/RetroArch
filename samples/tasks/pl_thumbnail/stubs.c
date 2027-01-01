/* Frontend stubs for playlist and single-entry thumbnail tasks. */
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <queues/message_queue.h>

#include "../../../configuration.h"
#include "../../../playlist.h"
#include "../../../gfx/gfx_thumbnail.h"

static settings_t settings;
settings_t *config_get_ptr(void) { return &settings; }

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}

void gfx_thumbnail_path_reset(gfx_thumbnail_path_data_t *pd)
{ memset(pd, 0, sizeof(*pd)); }

bool stub_use_filename;
extern bool stub_thumbnails_resolve;
bool gfx_thumbnail_set_system(gfx_thumbnail_path_data_t *path_data,
      const char *system, playlist_t *playlist)
{ (void)path_data; (void)system; (void)playlist; return stub_thumbnails_resolve; }
bool gfx_thumbnail_set_content_playlist(gfx_thumbnail_path_data_t *path_data,
      playlist_t *playlist, size_t idx)
{
   (void)playlist;
   path_data->playlist_use_filename = stub_use_filename;
   if (idx == 997)
      memcpy(path_data->content_db_name, "Grid", sizeof("Grid"));
   /* The batched lane ends with a broken row that clears the label. */
   if (idx == 999)
   {
      path_data->content_label[0] = '\0';
      return false;
   }
   if (idx == 998)
      memcpy(path_data->content_label, "Last", sizeof("Last"));
   else
      memcpy(path_data->content_label, "Entry", sizeof("Entry"));
   return stub_thumbnails_resolve;
}
bool gfx_thumbnail_update_path_cfg(gfx_thumbnail_path_data_t *path_data,
      enum gfx_thumbnail_id thumbnail_id,
      const gfx_thumbnail_dir_config_t *cfg)
{ (void)path_data; (void)thumbnail_id; (void)cfg; return false; }
size_t gfx_thumbnail_get_content_dir(gfx_thumbnail_path_data_t *path_data,
      char *s, size_t len)
{
   static const char dir[] = "Nintendo - Wii U";
   if (strcmp(path_data->system, "favorites") || len < sizeof(dir))
      return 0;
   memcpy(s, dir, sizeof(dir));
   return sizeof(dir) - 1;
}

bool playlist_config_copy(const playlist_config_t *src, playlist_config_t *dst)
{ *dst = *src; return true; }
void playlist_update_thumbnail_name_flag(playlist_t *playlist, size_t idx,
     enum playlist_thumbnail_name_flags thumbnail_flags)
{ (void)playlist; (void)idx; (void)thumbnail_flags; }
char stub_entry_path[32];
enum playlist_thumbnail_name_flags playlist_get_next_thumbnail_name_flag(
      playlist_t *playlist, size_t idx)
{
   (void)playlist;
   (void)idx;
   if (stub_use_filename)
   {
      stub_use_filename = false;
      return PLAYLIST_THUMBNAIL_FLAG_FULL_NAME;
   }
   return *stub_entry_path ? PLAYLIST_THUMBNAIL_FLAG_STD_NAME
         : PLAYLIST_THUMBNAIL_FLAG_NONE;
}
char *playlist_get_conf_path(playlist_t *playlist)
{ (void)playlist; return stub_entry_path; }
