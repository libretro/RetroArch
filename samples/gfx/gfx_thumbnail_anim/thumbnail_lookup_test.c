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

/* gfx_thumbnail_update_path_cfg's order: label, file name, then the
 * match the thumbnail task stored. Fixtures in ./lookup-fixture. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <features/features_cpu.h>
#include <formats/image.h>
#include <streams/file_stream.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>

#include "../../../configuration.h"
#include "../../../gfx/gfx_thumbnail.h"
#include "../../../gfx/gfx_thumbnail_results.h"

#define LK_ROOT "lookup-fixture"
#define LK_SYS  "Nintendo - Nintendo Entertainment System"
#define LK_PL   "/pl/lookup.lpl"

static char lk_dir[PATH_MAX_LENGTH];
static unsigned lk_probes;

/* Count only checks from gfx_thumbnail.c, excluding the fixture itself. */
bool gt_lookup_path_is_valid(const char *path)
{
   lk_probes++;
   return path_is_valid(path);
}

static void lk_file(const char *name, bool present)
{
   char path[PATH_MAX_LENGTH];
   fill_pathname_join_special(path, lk_dir, name, sizeof(path));
   if (present)
      filestream_write_file(path, "png", 3);
   else
      filestream_delete(path);
}

static void lk_entry(gfx_thumbnail_path_data_t *pd, const char *label,
      const char *content_path)
{
   char stem[NAME_MAX_LENGTH];
   gfx_thumbnail_path_reset(pd);
   strlcpy(pd->system, LK_SYS, sizeof(pd->system));
   strlcpy(pd->content_db_name, LK_SYS, sizeof(pd->content_db_name));
   strlcpy(pd->content_path, content_path, sizeof(pd->content_path));
   strlcpy(pd->content_label, label, sizeof(pd->content_label));
   fill_pathname(stem, path_basename(content_path), "", sizeof(stem));
   gfx_thumbnail_fill_content_img(pd->content_img,
         sizeof(pd->content_img), label, false);
   gfx_thumbnail_fill_content_img(pd->content_img_full,
         sizeof(pd->content_img_full), stem, false);
   if (string_is_equal(pd->content_img, pd->content_img_full))
      pd->content_img_full[0] = '\0';
   gfx_thumbnail_fill_content_img(pd->content_img_short,
         sizeof(pd->content_img_short), label, true);
}

/* @want: the file shown, NULL for none */
static bool lk_shows(gfx_thumbnail_path_data_t *pd,
      const gfx_thumbnail_dir_config_t *cfg, const char *want)
{
   if (!gfx_thumbnail_update_path_cfg(pd, GFX_THUMBNAIL_RIGHT, cfg))
      return !want;
   if (!want)
      return !path_is_valid(pd->right_path);
   return    path_is_valid(pd->right_path)
          && string_is_equal(path_basename(pd->right_path), want);
}

static int lk_case(gfx_thumbnail_path_data_t *pd,
      const gfx_thumbnail_dir_config_t *cfg, const char *what,
      const char *want)
{
   if (lk_shows(pd, cfg, want))
   {
      printf("[ok]   lookup: %s\n", what);
      return 0;
   }
   printf("[FAIL] lookup: %s: got %s\n", what, pd->right_path);
   return 1;
}

static int lk_pending_sets(gfx_thumbnail_path_data_t *pd)
{
   extern void (*gt_set_cb)(struct texture_image*, int, void*);
   extern const char *gt_set_paths[2];
   extern void *gt_set_users[2];
   extern bool gt_set_capture;
   gfx_thumbnail_t tiles[4] = {0};
   unsigned i, pass;
   int bad = 0;
   if (cpu_features_get_core_amount() < 2)
      return 0;
   lk_file("A longer label for the shared thumbnail group.png", true);
   task_queue_init(true, NULL);
   for (pass = 0; pass < 3; pass++)
   {
      gt_set_capture = pass == 2;
      for (i = 0; i < 4; i++)
      {
         lk_entry(pd, i == 2 ? "A longer label for the shared thumbnail group"
               : "Tetris", "/roms/t.nes");
         gfx_thumbnail_request(pd, GFX_THUMBNAIL_RIGHT, NULL, 0, &tiles[i],
               (i == 1 || i == 2) ? 128 : 0, false);
      }
      if (!pass)
         gfx_thumbnail_cancel_pending_requests();
      else
         gfx_thumbnail_flush_requests();
      if (gt_set_capture && task_queue_is_threaded() && !gt_set_cb)
         bad = 1;
      if (gt_set_cb)
      {
         strlcpy(pd->right_path, "reused.png", sizeof(pd->right_path));
         for (i = 0; i < 2; i++)
         {
            if (strcmp(path_basename(gt_set_paths[i]), i
                     ? "A longer label for the shared thumbnail group.png" : "Tetris.png"))
               bad = 1;
            gt_set_cb(NULL, -1, gt_set_users[i]);
         }
         gt_set_cb = NULL;
      }
      for (i = 0; i < 4; i++)
      {
         if (pass && tiles[i].status != GFX_THUMBNAIL_STATUS_MISSING)
            bad = 1;
         gfx_thumbnail_reset(&tiles[i]);
      }
   }
   gt_set_capture = false;
   if (task_queue_is_threaded())
   {
      /* The 65th request flushes a full pending frame. Reject the
       * submitted sets, then cancel the new frame independently. */
      gfx_thumbnail_t *grid = (gfx_thumbnail_t*)calloc(65, sizeof(*grid));
      if (grid)
      {
         for (i = 0; i < 65; i++)
         {
            lk_entry(pd, i % 4 ? "Tetris"
                  : "A longer label for the shared thumbnail group", "/roms/t.nes");
            gfx_thumbnail_request(pd, GFX_THUMBNAIL_RIGHT, NULL, 0,
                  &grid[i], 0, false);
         }
         if (grid[0].status != GFX_THUMBNAIL_STATUS_MISSING
               || grid[63].status != GFX_THUMBNAIL_STATUS_MISSING
               || grid[64].status != GFX_THUMBNAIL_STATUS_PENDING)
            bad = 1;
         gfx_thumbnail_cancel_pending_requests();
         for (i = 0; i < 65; i++)
            gfx_thumbnail_reset(&grid[i]);
         free(grid);
      }
      else
         bad = 1;
   }
   task_queue_deinit();
   lk_file("A longer label for the shared thumbnail group.png", false);
   lk_entry(pd, "Tetris", "/roms/t.nes");
   printf("[%s] pending thumbnail cancellation, rejection and split delivery\n",
         bad ? "FAIL" : "ok");
   return bad;
}

int gt_thumbnail_lookup_test(void)
{
   gfx_thumbnail_dir_config_t cfg;
   int bad                       = 0;
   gfx_thumbnail_path_data_t *pd = gfx_thumbnail_path_init();

   if (!pd)
      return 1;
   {
      char system[32];
      if (gfx_thumbnail_system_name(system, sizeof(system),
               "A.B.rdb|Other.rdb") != 3 || strcmp(system, "A.B")
            || gfx_thumbnail_system_name(system, 5, "A.Beta.rdb") != 1
            || strcmp(system, "A")
            || gfx_thumbnail_system_name(system, sizeof(system), "|Other.rdb")
            || *system
            || gfx_thumbnail_system_name(system, 3, "MAME 2003") != 4
            || strcmp(system, "MA"))
         bad = 1;
   }
   {
      extern void *gt_playlist_entry;
      extern const char *gt_playlist_path;
      struct playlist_entry entry = {0};
      playlist_t *pl = (playlist_t*)&entry;
      entry.path     = "/roms/A&B (USA).nes";
      entry.db_name  = LK_SYS;
      gt_playlist_entry = &entry;
      if (!gfx_thumbnail_set_content_playlist(pd, pl, 0)
            || strcmp(pd->content_label, "A&B (USA)")
            || strcmp(pd->content_img, "A_B (USA).png")
            || strcmp(pd->content_img_short, "A_B.png")
            || *pd->content_img_full)
         bad = 1;
      entry.label = "Other";
      if (!gfx_thumbnail_set_content_playlist(pd, pl, 0)
            || *pd->content_img_short
            || strcmp(pd->content_img_full, "A_B (USA).png"))
         bad = 1;
      entry.label = "X?Y (Japan) (Rev 1)";
      if (!gfx_thumbnail_set_content_playlist(pd, pl, 0)
            || strcmp(pd->content_img_short, "X_Y.png")
            || strcmp(pd->content_img, "X_Y (Japan) (Rev 1).png"))
         bad = 1;
      entry.label = "";
      if (!gfx_thumbnail_set_content_playlist(pd, pl, 0)
            || *pd->content_img_full)
         bad = 1;
      gt_playlist_path = "/lists/Game.v2.lpl";
      if (!gfx_thumbnail_set_system(pd, "Game.v2", pl)
            || pd->playlist_right_mode != 1
            || !gfx_thumbnail_set_system(pd, "Game", pl)
            || pd->playlist_right_mode != PLAYLIST_THUMBNAIL_MODE_DEFAULT)
         bad = 1;
      gt_playlist_path = NULL;
      if (gfx_thumbnail_set_content_playlist(pd, pl, 1)
            || gfx_thumbnail_set_content_playlist(pd, NULL, 0))
         bad = 1;
      gfx_thumbnail_path_reset(pd);
      gt_playlist_entry = NULL;
   }
   {
      char label[PATH_MAX_LENGTH + 8];
      char expected[sizeof(pd->content_img)];
      memset(label, 'x', sizeof(label) - 1);
      label[sizeof(label) - 1] = '\0';
      if (!gfx_thumbnail_set_content(pd, label)
            || strlen(pd->content_label) != NAME_MAX_LENGTH - 1
            || strlen(pd->content_path) != PATH_MAX_LENGTH - 1
            || memcmp(pd->content_path, label, PATH_MAX_LENGTH - 1))
         bad = 1;
      gfx_thumbnail_fill_content_img(expected, sizeof(expected),
            pd->content_label, false);
      if (strcmp(pd->content_img, expected)
            || !gfx_thumbnail_set_content(pd, "A&B")
            || strcmp(pd->content_path, "A&B"))
         bad = 1;
   }
   {
      static const char *const paths[] = {
         "", ".", ".w", ".we", ".web", ".webp", "clip..WeBp",
         "media/clip.webp", "clip.webp2", "dir.webp/clip", NULL
      };
      char image_name[NAME_MAX_LENGTH + 8];
      size_t i;
      for (i = 0; gfx_thumbnail_image_exts[i].len; i++)
      {
         const struct gfx_thumbnail_extension *ext = &gfx_thumbnail_image_exts[i];
         if (ext->len >= sizeof(ext->suffix) || ext->suffix[ext->len]
               || strlen(ext->suffix) != ext->len
               || !gfx_thumbnail_name_allowed(ext->suffix, true)
               || gfx_thumbnail_name_allowed(ext->suffix, false) != (i == 0))
            bad = 1;
      }
      for (i = 0; paths[i]; i++)
         if (image_texture_get_type_len(paths[i], strlen(paths[i]))
               != image_texture_get_type(paths[i]))
            bad = 1;
      if (image_texture_get_type_ext(NULL) != IMAGE_TYPE_NONE
            || image_texture_get_type_ext("") != IMAGE_TYPE_NONE
            || image_texture_get_type_ext("WeBp") != IMAGE_TYPE_WEBP
            || image_texture_get_type_ext(".webp") != IMAGE_TYPE_NONE
            || image_texture_get_type("clip.") != IMAGE_TYPE_NONE
            || image_texture_get_type("clip.w") != IMAGE_TYPE_NONE
            || image_texture_get_type("clip.we") != IMAGE_TYPE_NONE
            || image_texture_get_type("clip.WeBp") != IMAGE_TYPE_WEBP
            || image_texture_get_type("clip.webp2") != IMAGE_TYPE_NONE
            || image_texture_get_type("dir.webp/clip") != IMAGE_TYPE_NONE)
         bad = 1;
      if (!gfx_thumbnail_set_content_image_path(pd, "media/clip.part.webp")
            || strcmp(pd->content_path, "media/clip.part.webp")
            || strcmp(pd->content_label, "clip.part")
            || strcmp(pd->content_img, "clip.part.webp"))
         bad = 1;
      if (!gfx_thumbnail_set_content_image(pd, "media", "clip.part.webp")
            || strcmp(pd->content_label, "clip.part")
            || strcmp(pd->content_img, "clip.part.webp"))
         bad = 1;
      memset(image_name, 'x', sizeof(image_name));
      memcpy(image_name, "clip.", 5);
      memcpy(image_name + sizeof(image_name) - 6, ".webp", 6);
      if (!gfx_thumbnail_set_content_image(pd, "media", image_name)
            || strcmp(pd->content_label, "clip"))
         bad = 1;
   }
   {
      char name[16];
      gfx_thumbnail_fill_content_img(name, sizeof(name), "A&B? (USA)", true);
      if (strcmp(name, "A_B_.png"))
         bad = 1;
      gfx_thumbnail_fill_content_img(name, 5, "A&B?C (USA)", true);
      if (strcmp(name, "A_B_"))
         bad = 1;
      gfx_thumbnail_fill_content_img(name, sizeof(name), "Tetris", true);
      if (*name)
         bad = 1;
   }
   {
      char dir[8];
      size_t n = NAME_MAX_LENGTH + 5;
      memset(pd->content_path, 'a', n);
      strlcpy(pd->content_path + n, "/system/game.rom", sizeof(pd->content_path) - n);
      if (gfx_thumbnail_get_content_dir(pd, dir, 4) != 6 || strcmp(dir, "sys"))
         bad = 1;
      pd->content_path[n - 1] = 'z';
      strlcpy(pd->content_path + n, "/game.rom", sizeof(pd->content_path) - n);
      if (gfx_thumbnail_get_content_dir(pd, NULL, 0) != NAME_MAX_LENGTH - 1)
         bad = 1;
      strlcpy(pd->content_path, "one//game.rom", sizeof(pd->content_path));
      if (gfx_thumbnail_get_content_dir(pd, dir, sizeof(dir)) || *dir)
         bad = 1;
   }
   fill_pathname_join_special(lk_dir, LK_ROOT, LK_SYS, sizeof(lk_dir));
   fill_pathname_join_special(lk_dir, lk_dir, "Named_Boxarts", sizeof(lk_dir));
   path_mkdir(lk_dir);
   lk_file("Tetris.png", true);
   lk_file("Tetris (USA).png", true);
   lk_file("Duck Hunt (USA).jpg", true);

   memset(&cfg, 0, sizeof(cfg));
   strlcpy(cfg.dir_thumbnails, LK_ROOT, sizeof(cfg.dir_thumbnails));
   cfg.gfx_thumbnails = 3; /* Named_Boxarts */

   {
      extern void *gt_settings;
      static settings_t settings;
      gfx_thumbnail_t th = {0};
      gfx_thumbnail_dir_config_t snapshot;
      gt_settings = &settings;
      settings.uints.gfx_thumbnails = 3;
      strlcpy(settings.paths.directory_thumbnails, LK_ROOT,
            sizeof(settings.paths.directory_thumbnails));
      gfx_thumbnail_dir_config_capture(&snapshot);
      lk_entry(pd, "Tetris", "/roms/t.nes");
      if (!gfx_thumbnail_update_path(pd, GFX_THUMBNAIL_RIGHT)
            || !path_is_valid(pd->right_path))
         bad = 1;
      lk_probes = 0;
      gfx_thumbnail_request(pd, GFX_THUMBNAIL_RIGHT, NULL, 0, &th, 0, false);
      if (lk_probes != 1)
      {
         printf("[FAIL] lookup: %u checks for a label hit\n", lk_probes);
         bad = 1;
      }
      gfx_thumbnail_reset(&th);
      {
         extern int gt_still_capture;
         extern retro_task_callback_t gt_still_cb;
         extern void *gt_still_ud;
         extern const char *gt_still_path;
         unsigned i;
         settings.uints.menu_left_thumbnails = 3;
         settings.uints.menu_icon_thumbnails = 3;
         gt_still_capture = 1;
         for (i = 0; i < 2; i++)
         {
            enum gfx_thumbnail_id id = i ? GFX_THUMBNAIL_ICON : GFX_THUMBNAIL_LEFT;
            strlcpy(pd->right_path, "stale.png", sizeof(pd->right_path));
            strlcpy(pd->left_path, "stale.png", sizeof(pd->left_path));
            gt_still_cb = NULL;
            gfx_thumbnail_request(pd, id, NULL, 0, &th, 0, false);
            if (!gt_still_cb || !string_is_equal(path_basename(gt_still_path), "Tetris.png"))
            {
               printf("[FAIL] lookup: wrong thumbnail slot %u\n", (unsigned)id);
               bad = 1;
            }
            if (gt_still_cb)
               gt_still_cb(NULL, NULL, gt_still_ud, NULL);
            gfx_thumbnail_reset(&th);
         }
         gt_still_capture = 0;
      }
      bad |= lk_pending_sets(pd);
      lk_entry(pd, "Absent", "/roms/Absent.nes");
      lk_probes = 0;
      gfx_thumbnail_request(pd, GFX_THUMBNAIL_RIGHT, NULL, 0, &th, 0, false);
      if (lk_probes != 1)
      {
         printf("[FAIL] lookup: %u checks for a missing label\n", lk_probes);
         bad = 1;
      }
      gfx_thumbnail_reset(&th);
      settings.bools.playlist_allow_non_png = true;
      lk_file("Absent.jpg", true);
      lk_probes = 0;
      gfx_thumbnail_request(pd, GFX_THUMBNAIL_RIGHT, NULL, 0, &th, 0, false);
      if (lk_probes != 2 || !string_is_equal(path_basename(pd->right_path), "Absent.jpg"))
      {
         printf("[FAIL] lookup: expected JPEG after PNG miss\n");
         bad = 1;
      }
      gfx_thumbnail_reset(&th);
      lk_file("Absent.jpg", false);
      strlcpy(settings.paths.directory_thumbnails, LK_ROOT "/absent",
            sizeof(settings.paths.directory_thumbnails));
      lk_probes = 0;
      gfx_thumbnail_request(pd, GFX_THUMBNAIL_RIGHT, NULL, 0, &th, 0, false);
      if (lk_probes != 1)
      {
         printf("[FAIL] lookup: %u file checks in absent directory\n", lk_probes);
         bad = 1;
      }
      gfx_thumbnail_reset(&th);
      settings.bools.playlist_allow_non_png = false;
      lk_entry(pd, "Tetris", "/roms/t.nes");
      settings.paths.directory_thumbnails[0] = '\0';
      if (gfx_thumbnail_update_path(pd, GFX_THUMBNAIL_RIGHT))
         bad = 1;
      bad |= lk_case(pd, &snapshot, "worker keeps the captured directory",
            "Tetris.png");
      gt_settings = NULL;
   }

   lk_entry(pd, "Tetris", "/roms/" LK_SYS "/t.nes");
   strlcpy(pd->system, "history", sizeof(pd->system));
   pd->content_db_name[0] = '\0';
   bad |= lk_case(pd, &cfg, "history uses the parent directory", "Tetris.png");
   strlcpy(pd->system, "favorites", sizeof(pd->system));
   bad |= lk_case(pd, &cfg, "favorites use the parent directory", "Tetris.png");
   strlcpy(pd->content_path, "t.nes", sizeof(pd->content_path));
   bad |= lk_case(pd, &cfg, "no parent directory gives no match", NULL);

   lk_file("Game.v2.jpeg", true);
   lk_file("Game.v2.bmp", true);
   lk_entry(pd, "Game.v2", "/roms/test.nes");
   bad |= lk_case(pd, &cfg, "alternate formats can be disabled", NULL);
   cfg.playlist_allow_non_png = true;
   bad |= lk_case(pd, &cfg, "dotted label prefers JPEG over BMP", "Game.v2.jpeg");
   lk_entry(pd, "Other", "/roms/Game.v2.nes");
   bad |= lk_case(pd, &cfg, "file name accepts JPEG", "Game.v2.jpeg");
   lk_file("Game.v2.jpeg", false);
   cfg.playlist_use_filename = true;
   lk_entry(pd, "Other", "/roms/Game.v2 (USA).nes");
   bad |= lk_case(pd, &cfg, "title falls back to BMP", "Game.v2.bmp");
   lk_file("Game.v2.bmp", false);
   cfg.playlist_allow_non_png = false;
   lk_entry(pd, "Game.v2", "/roms/Game.v2 (USA).nes");
   lk_probes = 0;
   bad |= lk_case(pd, &cfg, "short name repeats the missing label", NULL);
   if (lk_probes != 2)
   {
      printf("[FAIL] lookup: %u checks for two distinct names\n", lk_probes);
      bad = 1;
   }
   cfg.playlist_use_filename = false;

   lk_entry(pd, "Tetris (USA) (Tengen) (Unl)", "/roms/Tetris (Tengen).nes");
   bad |= lk_case(pd, &cfg, "the Tengen entry gets no untagged box", NULL);

   {
      size_t rec;
      gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
      rec = gfx_thumbnail_results_add(t, "/roms/t.nes", "Tetris (USA)", "",
            LK_SYS);
      gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
            "Tetris.png");
      rec = gfx_thumbnail_results_add(t, "/roms/Tetris (USA).nes",
            "Tetris [!]", "", LK_SYS);
      gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
            "Tetris.png");
      rec = gfx_thumbnail_results_add(t, "/roms/tet-u.nes", "Tetris (U) [!]",
            "", LK_SYS);
      gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
            "Tetris (USA).png");
      rec = gfx_thumbnail_results_add(t, "/roms/gone.nes", "Gone (U)", "",
            LK_SYS);
      gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
            "Gone (USA).png");
      rec = gfx_thumbnail_results_add(t, "/roms/dh.nes", "Duck Hunt (U)", "",
            LK_SYS);
      gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
            "Duck Hunt (USA).jpg");
      gfx_thumbnail_results_sort(t);
      gfx_thumbnail_results_open(LK_PL);
      gfx_thumbnail_results_install(LK_PL, t, NULL, true);
   }
   cfg.use_results = true;

   lk_entry(pd, "Tetris (USA)", "/roms/t.nes");
   bad |= lk_case(pd, &cfg, "the label comes before a stored match",
         "Tetris (USA).png");
   lk_entry(pd, "Tetris [!]", "/roms/Tetris (USA).nes");
   bad |= lk_case(pd, &cfg, "then the file name", "Tetris (USA).png");
   lk_entry(pd, "Tetris (U) [!]", "/roms/tet-u.nes");
   bad |= lk_case(pd, &cfg, "then the stored match", "Tetris (USA).png");
   cfg.playlist_use_filename = true;
   strlcpy(pd->content_img_full, "Missing (USA).png", sizeof(pd->content_img_full));
   bad |= lk_case(pd, &cfg, "stored match after a short title miss",
         "Tetris (USA).png");
   cfg.playlist_use_filename = false;
   lk_entry(pd, "Gone (U)", "/roms/gone.nes");
   bad |= lk_case(pd, &cfg, "a stored match whose file is gone shows nothing",
         NULL);
   lk_entry(pd, "Duck Hunt (U)", "/roms/dh.nes");
   bad |= lk_case(pd, &cfg, "a stored .jpg needs non-PNG thumbnails", NULL);
   cfg.playlist_allow_non_png = true;
   bad |= lk_case(pd, &cfg, "a stored .jpg with non-PNG thumbnails on",
         "Duck Hunt (USA).jpg");
   cfg.playlist_allow_non_png = false;
   cfg.use_results = false;
   lk_entry(pd, "Tetris (U) [!]", "/roms/tet-u.nes");
   bad |= lk_case(pd, &cfg, "a worker's config never reads the store", NULL);

   lk_file("GAME, THE.png", true);
   lk_entry(pd, "GAME, THE (UNDUB)", "/roms/GAME, THE (UNDUB).nes");
   bad |= lk_case(pd, &cfg, "short custom names stay opt-in", NULL);
   cfg.playlist_use_filename = true;
   bad |= lk_case(pd, &cfg, "filename matching accepts the untagged custom image",
         "GAME, THE.png");
   lk_entry(pd, "A different label", "/roms/GAME, THE (UNDUB).nes");
   bad |= lk_case(pd, &cfg, "shortening uses the filename, not its label",
         "GAME, THE.png");
   lk_file("GAME, THE (UNDUB).png", true);
   bad |= lk_case(pd, &cfg, "the full filename still comes before its short name",
         "GAME, THE (UNDUB).png");
   lk_file("GAME, THE (UNDUB).png", false);
   lk_file("GAME, THE.png", false);
   lk_file("GAME, THE.jpg", true);
   bad |= lk_case(pd, &cfg, "a shortened filename does not enable other image types", NULL);
   cfg.playlist_allow_non_png = true;
   bad |= lk_case(pd, &cfg, "short filenames respect the non-PNG setting",
         "GAME, THE.jpg");
   cfg.playlist_allow_non_png = false;
   lk_file("GAME, THE.jpg", false);
   lk_file("GAME, THE.png", true);
   lk_entry(pd, "GAME, THE (UNDUB)", "/roms/Another Name.nes");
   bad |= lk_case(pd, &cfg, "filename matching never shortens a different label", NULL);
   cfg.playlist_use_filename = false;
   lk_entry(pd, "A different label", "/roms/GAME, THE (UNDUB).nes");
   pd->playlist_use_filename = true;
   bad |= lk_case(pd, &cfg, "per-playlist filename matching uses the same fallback",
         "GAME, THE.png");
   gfx_thumbnail_path_reset(pd);
   if (pd->playlist_use_filename)
      bad = 1;
   lk_file("GAME, THE.png", false);

   gfx_thumbnail_results_deinit();
   lk_file("Tetris.png", false);
   lk_file("Tetris (USA).png", false);
   lk_file("Duck Hunt (USA).jpg", false);
   free(pd);
   return bad;
}
