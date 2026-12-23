/* Shipping pix16, shared media sessions and real codecs. */
#include "../../../menu/drivers/pix16.c"
#include "../../../retroarch.h"
#include "../../../audio/audio_driver.h"
#include "../../../tasks/task_content.h"
#include "../../../frontend/frontend.h"
#include "../../../driver.h"
#include "../../../menu/menu_dirwalk.h"
#include "../../../gfx/gfx_surface.h"
#include "../../../gfx/gfx_anim_preview.h"
#include <time/rtime.h>
#include <retro_timers.h>
#include "../texture_media/archive_image_test.h"
static unsigned failures, uploads;
static bool native_gpu;
static uint32_t background[320 * 240];
#define CHECK(label, condition) do { bool ok = (condition) != 0; \
   printf("%s: %s\n", ok ? "ok" : "FAIL", label); if (!ok) failures++; } while (0)
static uintptr_t memory_load(void *data, void *image, bool threaded, enum texture_filter_type filter)
{
   const struct texture_image *img = (const struct texture_image*)image;
   (void)data; (void)threaded; (void)filter;
   if (img) media_archive_upload_hash = media_archive_hash(img->pixels, (size_t)img->width * img->height * 4);
   return img && img->pixels && img->width && img->height ? ++uploads : 0;
}
static void memory_free(void *data, bool threaded, uintptr_t texture)
{ (void)data; (void)threaded; (void)texture; }
static void render(struct menu_state *menu_st)
{
   video_driver_state_t *video = video_state_get_ptr();
   unsigned pos = menu_st->input_state.pointer.pos;
   unsigned dims = native_gpu ? video_driver_get_ui_dims() : VIDEO_SCALE_PACK(640, 480);
   menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
         VIDEO_POS_X(pos) * PIX16_FB_WIDTH / VIDEO_SCALE_W(dims),
         VIDEO_POS_Y(pos) * PIX16_FB_HEIGHT / VIDEO_SCALE_H(dims));
   menu_st->current_time_us = native_gpu ? cpu_features_get_time_usec() : menu_st->current_time_us + 1000;
   gfx_animation_update(menu_st->current_time_us, false, 1.0f, video_driver_get_ui_dims());
   menu_st->driver_ctx->render(menu_st->userdata, dims, false);
   menu_st->input_state.pointer.pos = pos;
   if (native_gpu)
   {
      menu_st->driver_ctx->set_texture(menu_st->userdata);
      if (video->poke && video->poke->set_texture_enable)
         video->poke->set_texture_enable(video->data, true, false);
      video_driver_frame(background, 320, 240, 320 * sizeof(uint32_t));
   }
   else
      menu_media_controls_frame(&((pix16_t*)menu_st->userdata)->media, false);
   if (config_get_ptr()->bools.audio_enable) audio_driver_menu_sample(false);
}

static bool media_current_target(struct menu_state *menu_st,
      gfx_media_target_t *target)
{
   pix16_t *pix = (pix16_t*)menu_st->userdata;
   *target = pix->media.controls.target;
   return target->user && target->state;
}

#include "framebuffer_test.h"
#include "pointer_test.h"
#include "keyboard_hotkeys_test.h"
#include "../texture_media/native_media_capture.h"
#include "../texture_media/statusbars_test.h"
#include "../texture_media/subtitle_media_test.h"
#include "../texture_media/audio_media_test.h"
typedef pix16_t test_viewer_t;
static gfx_thumbnail_t *test_thumbnail(test_viewer_t *pix) { return &pix->media_image; }
static bool test_showing(test_viewer_t *pix) { return pix->media_active; }
static int test_release(test_viewer_t *pix, unsigned x, unsigned y)
{
   return pix16_pointer_up(pix, x * PIX16_FB_WIDTH / VIDEO_SCALE_W(pix->media_dims),
         y * PIX16_FB_HEIGHT / VIDEO_SCALE_H(pix->media_dims), 0,
         MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
}
#include "../texture_media/external_settings_test.h"
/* The archive fixture starts with an image, a movie and a nested image.
 * Exercise the browser before the navigation test opens the viewer. */
static void pix16_archive_draw(struct menu_state *menu_st)
{
   static bool checked;
   pix16_t *pix = (pix16_t*)menu_st->userdata;
   if (!checked)
   {
      unsigned row, i;
      checked = true;
      config_get_ptr()->bools.menu_pix16_screen_asked = true;
      pix->screen_asked = true;
      pix->screen_prompt = false;
      pix->boot_active = false;
      pix->flags &= ~PIX16_FLAG_BOOT_PENDING;
      for (row = 0; row <= 2; row++)
      {
         menu_st->selection_ptr = row;
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         render(menu_st);
         if (row == 1)
         {
            CHECK("archive movie clears the image preview", !pix->preview);
            continue;
         }
         for (i = 0; i < 1000; i++)
         {
            task_queue_check();
            render(menu_st);
            if (pix->preview && (pix->preview->image || pix->preview->ready))
               break;
            retro_sleep(1);
         }
         CHECK("archive image preview before opening", i < 1000 && !pix->media_active
               && path_contains_compressed_file(pix->preview->path));
      }
      menu_st->selection_ptr = 0;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }
   render(menu_st);
}

static uint32_t pix16_archive_picture(struct menu_state *menu_st)
{
   uint32_t hash = 0;
   pix16_t *pix = (pix16_t*)menu_st->userdata;
   if (retro_atomic_load_acquire_int(&pix->media_image.status) == GFX_THUMBNAIL_STATUS_MISSING) return UINT32_MAX;
   if (!pix->media_active || !pix->media_image.texture) return 0;
   if (native_gpu) return media_native_capture(&hash, -1) ? hash : 0;
   return media_archive_upload_hash;
}
static bool ready(struct menu_state *menu_st)
{
   pix16_t *pix = (pix16_t*)menu_st->userdata;
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      task_queue_check(); render(menu_st);
      if (pix->media_active && pix->media_image.texture
            && ((!pix->media_image.anim_player && !pix->media_image.music_player) || pix->media.controls.target.user)) return true;
      retro_sleep(1);
   }
   return false;
}
#if defined(_WIN32) && !defined(__WINRT__)
int frontend_win32_main(int argc, char *argv[], int (*entry)(int, char *[], void *));
static int pix16_media_test_main(int argc, char **argv, void *unused);
int main(int argc, char **argv)
{
   return frontend_win32_main(argc, argv, pix16_media_test_main);
}
static int pix16_media_test_main(int argc, char **argv, void *unused)
#else
int main(int argc, char **argv)
#endif
{
   struct menu_state *menu_st;
   pix16_t *pix;
   video_driver_state_t *video;
   const video_poke_interface_t *old_poke = NULL;
   video_poke_interface_t poke;
   menu_rows_t *list, *stack;
   struct menu_row_view entry;
   gfx_media_playback_state_t state;
   char directory[DIR_MAX_LENGTH];
   char *args[5];
   bool image, music;
   unsigned preview_dims = 0;
   uintptr_t still = 0;
   unsigned tick;
   {
      char scratch[NAME_MAX_LENGTH];
      const char *plain = "Custom";
      if (pix16_system_base(plain, scratch) != plain
            || strcmp(pix16_system_base("Custom.v2.lpl", scratch), "Custom.v2")
            || strcmp(pix16_system_base("genesis.lpl", scratch), "Sega - Mega Drive - Genesis")
            || !pix16_is_arcade_builtin("SNK - Neo Geo.lpl")
            || pix16_is_arcade_builtin("Genesis.lpl")
            || !pix16_same_system("Arcade - Capcom.lpl", "Capcom.lpl", "Capcom", "Capcom"))
      {
         fprintf(stderr, "Pix16 playlist name resolution failed\n");
         return 1;
      }
   }
   setvbuf(stdout, NULL, _IONBF, 0);
   if (argc != 3) return 2;
   printf("launch path: %s\n", argv[1]);
   native_gpu = getenv("MEDIA_TEST_GPU") != NULL;
   config_file_set_io_default(config_file_io_filestream());
   rtime_init(); retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL); frontend_driver_init_first(NULL);
   args[0] = (char*)"retroarch"; args[1] = getenv("MEDIA_TEST_EXTERNAL") ? argv[1] : (char*)"--menu";
   args[2] = (char*)"--config"; args[3] = argv[2]; args[4] = NULL;
   if (!retroarch_main_init(4, args)) return 1;
   music = menu_media_music_supported(argv[1]);
   image = !music && image_texture_get_type(argv[1]) != IMAGE_TYPE_MP4
      && image_texture_get_type(argv[1]) != IMAGE_TYPE_WEBM;
   retroarch_menu_running();
   menu_st = menu_state_get_ptr(); pix = (pix16_t*)menu_st->userdata;
   video = video_state_get_ptr();
   MENU_ENTRY_INITIALIZE(entry);
   CHECK("pix16 initialized", menu_st->driver_ctx && !strcmp(menu_st->driver_ctx->ident, "pix16"));
   CHECK("external media admission includes pix16", getenv("MEDIA_TEST_ARCHIVE_IMAGES") || menu_driver_media_can_open(argv[1]));
   if (native_gpu) CHECK("requested video driver", media_native_video_driver_ready());
   if (failures) goto done;
   if (!native_gpu)
   {
      old_poke = video->poke;
      memset(&poke, 0, sizeof(poke)); if (old_poke) poke = *old_poke;
      poke.load_texture = memory_load; poke.unload_texture = memory_free; video->poke = &poke;
   }
   if (getenv("MEDIA_TEST_ESCAPE"))
   {
      pix16_escape_test();
      goto done;
   }
   if (getenv("MEDIA_TEST_PIX16_POINTER"))
   {
      pix16_pointer_test(menu_st, argv[1]);
      if (!native_gpu)
         pix16_test_pause_loan(pix);
      goto done;
   }
   if (getenv("MEDIA_TEST_ARCHIVE_IMAGES"))
   {
      CHECK("ZIP image navigation", media_archive_images(menu_st, argv[1], pix16_archive_draw, pix16_archive_picture));
      goto done;
   }
   config_get_ptr()->uints.gfx_thumbnails = 0;
   config_get_ptr()->bools.menu_thumbnail_preview_audio = getenv("MEDIA_TEST_AUDIO_TRACKS") != NULL || music;
   if (getenv("MEDIA_TEST_EXTERNAL"))
   {
      for (tick = 0; tick < 5000 && !pix->media_active; tick++)
      { menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, menu_st->current_time_us + 1000); task_queue_check(); render(menu_st); retro_sleep(1); }
      CHECK("external launch opens pix16 viewer", pix->media_active);
   }
   else
   {
      list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      stack = MENU_LIST_GET(menu_st->entries.list, 0);
      menu_dirwalk_cancel();
      menu_rows_clear(list); menu_rows_clear(stack);
      fill_pathname_basedir(directory, argv[1], sizeof(directory));
      CHECK("bitmap menu defers the display font and icons",
            !retro_atomic_load_acquire_int(&pix->media_resources_tried)
            && !pix->media.icons[MEDIA_ICON_PLAY]);
      if (getenv("MEDIA_TEST_BROWSER_IMAGE"))
      {
         CHECK("browser parent", menu_entries_append(stack, "", MENU_ENUM_LABEL_MAIN_MENU_STR,
                  MENU_ENUM_LABEL_MAIN_MENU, FILE_TYPE_DIRECTORY, 0, 0, NULL));
         list->browser_sortable = true;
         config_get_ptr()->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_LIST;
         config_get_ptr()->bools.menu_file_browser_list_autoplay = false;
      }
      CHECK("browser stack", menu_entries_append(stack, directory, MENU_ENUM_LABEL_FAVORITES_STR,
               MENU_ENUM_LABEL_FAVORITES, FILE_TYPE_DIRECTORY, 0, 0, NULL));
      CHECK("media row", menu_rows_append(list, path_basename(argv[1]), "",
               image ? FILE_TYPE_IMAGEVIEWER : music ? FILE_TYPE_MUSIC : FILE_TYPE_MOVIE, 0, 0));
      if (getenv("MEDIA_TEST_NEXT"))
         CHECK("next media row", menu_rows_append(list, path_basename(getenv("MEDIA_TEST_NEXT")), "",
                  music ? FILE_TYPE_MUSIC : image ? FILE_TYPE_IMAGEVIEWER : FILE_TYPE_MOVIE, 0, 0));
      menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      menu_st->selection_ptr = 0; MENU_ENTRY_INITIALIZE(entry);
      if (getenv("MEDIA_TEST_BROWSER_IMAGE"))
      {
         /* Keep the synthetic browser stack across its first render,
          * as in pix16_archive_draw(). */
         config_get_ptr()->bools.menu_pix16_screen_asked = true;
         pix->screen_asked = true;
         pix->screen_prompt = false;
         pix->boot_active = false;
         pix->flags &= ~PIX16_FLAG_BOOT_PENDING;
         render(menu_st);
         CHECK("browser requested the display font",
               retro_atomic_load_acquire_int(&pix->media_resources_tried));
         if (native_gpu && !pix->fmt_565 && disp_get_ptr()->dispctx
               && disp_get_ptr()->dispctx->draw)
         {
            uint32_t hash;
            for (tick = 0; tick < 5000 && !(pix->preview && pix->preview->ready); tick++)
            {
               task_queue_check();
               render(menu_st);
               retro_sleep(1);
            }
            preview_dims = pix16_poster.dims;
            CHECK("initial browser poster is ready", preview_dims && pix16_poster.texture);
            if (getenv("MEDIA_TEST_CAPTURE_DIR"))
            {
               /* Let the menu opening transition finish before readback. */
               retro_time_t end = cpu_features_get_time_usec() + 500000;
               while (cpu_features_get_time_usec() < end)
               {
                  render(menu_st);
                  retro_sleep(5);
               }
               media_native_capture(&hash, 2);
            }
         }
      }
      CHECK("OK opens the viewer", pix16_menu_entry_action(pix, &entry, 0, MENU_ACTION_OK) == MENU_ACTION_NOOP && pix->media_active);
   }
   CHECK("real media reaches pix16", ready(menu_st));
   CHECK("viewer requested the display font and icons",
         retro_atomic_load_acquire_int(&pix->media_resources_tried)
         && pix->media.icons[MEDIA_ICON_PLAY]);
   if (failures) goto done;
   CHECK("shared controls own the session", image || pix->media.controls.target.user == &pix->media_image);
   if (getenv("MEDIA_TEST_WINDOW_TOGGLE"))
   {
      CHECK("window fullscreen toggles retain seeking and updating pixels",
            native_gpu && media_native_window_toggle(menu_st, render,
               media_current_target));
      goto done;
   }
   if (getenv("MEDIA_TEST_HW_DECODE"))
   {
      gfx_surface_t *surface = (gfx_surface_t*)pix->media_image.anim_surface;
      CHECK("hardware frames remain GPU imported", surface && surface->imported);
   }
   if (getenv("MEDIA_TEST_EXTERNAL_ARCHIVE"))
   {
      size_t selected = menu_st->selection_ptr;
      uint32_t first = 0, second = 0, again = 0;
      CHECK("external ZIP first pixels", media_archive_wait(menu_st, render, pix16_archive_picture, 0, 0, &first));
      CHECK("external launch retains ZIP member", path_contains_compressed_file(argv[1]));
      CHECK("archive has adjacent images", selected > 0);
      menu_st->scroll.steps = 1;
      pix16_menu_entry_action(pix, &entry, selected, MENU_ACTION_DOWN);
      CHECK("external ZIP next changes pixels", menu_st->selection_ptr == selected + 1
            && media_archive_wait(menu_st, render, pix16_archive_picture, first, 1, &second));
      pix16_menu_entry_action(pix, &entry, selected + 1, MENU_ACTION_UP);
      CHECK("external ZIP previous restores pixels", menu_st->selection_ptr == selected
            && media_archive_wait(menu_st, render, pix16_archive_picture, first, -1, &again));
      goto done;
   }
   if (getenv("MEDIA_TEST_AUDIO_TRACKS"))
   {
      CHECK("audio track selection", media_test_audio_tracks(&pix->media, menu_st, render));
      pix->media.controls.target.pause(pix->media.controls.target.user, false, menu_st->current_time_us);
   }
   if (!image && !getenv("MEDIA_TEST_AUDIO_TRACKS"))
   {
      CHECK("OK pauses playback", pix16_menu_entry_action(pix, &entry, 0, MENU_ACTION_OK) == MENU_ACTION_NOOP
            && gfx_thumbnail_get_playback_state(&pix->media_image, menu_st->current_time_us, &state) && state.paused);
      if (native_gpu && !music)
      {
         gfx_media_target_t target = pix->media.controls.target;
         uint32_t first = 0, middle = 0, again = 0;
         CHECK("first frame rendered", media_native_seek_capture(menu_st, render, &target, 0, 0, 0, 0, &first));
         CHECK("forward seek changes picture", media_native_seek_capture(menu_st, render, &target, 375000, first, 1, 1, &middle));
         CHECK("backward seek restores picture", media_native_seek_capture(menu_st, render, &target, 0, first, -1, 2, &again));
      }
   }
   config_get_ptr()->uints.media_player_statusbars = 2;
   render(menu_st);
   CHECK("OFF hides bars", pix->media.controls.statusbars_hidden);
   if (getenv("MEDIA_TEST_NEXT"))
   {
      const char *next = getenv("MEDIA_TEST_NEXT");
      list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      if (pix->media.controls.target.step)
      {
         gfx_media_target_t target = pix->media.controls.target;
         CHECK("next button selects next", target.step(target.navigation_user, 1)
               && menu_st->selection_ptr == 1 && ready(menu_st));
         target = pix->media.controls.target;
         CHECK("previous button selects previous", target.step(target.navigation_user, -1)
               && menu_st->selection_ptr == 0 && ready(menu_st));
      }
      CHECK("wheel down selects next", pix16_media_wheel(pix, -1) && menu_st->selection_ptr == 1 && ready(menu_st));
      printf("viewer title: %s\n", pix->media_title);
      CHECK("title follows next file", strstr(pix->media_title, path_basename(next)) != NULL);
      CHECK("navigation preserves hidden bars", pix->media.controls.statusbars_hidden);
      CHECK("wheel up selects previous", pix16_media_wheel(pix, 1) && menu_st->selection_ptr == 0 && ready(menu_st));
      menu_st->scroll.steps = 1;
      pix16_menu_entry_action(pix, &entry, 0, MENU_ACTION_DOWN);
      CHECK("held Down browses", menu_st->selection_ptr == 1 && ready(menu_st));
      menu_st->scroll.steps = 1;
      pix16_menu_entry_action(pix, &entry, 1, MENU_ACTION_UP);
      CHECK("held Up browses", menu_st->selection_ptr == 0 && ready(menu_st));
      menu_st->scroll.steps = 0;
      if (!image && getenv("MEDIA_TEST_CONTINUOUS"))
      {
         gfx_media_target_t target;
         config_get_ptr()->bools.media_player_continuous = true;
         menu_media_queue_free(pix->media.queue); pix->media.queue = NULL;
         render(menu_st); target = pix->media.controls.target;
         CHECK("continuous queue has a next file", menu_media_queue_directions(pix->media.queue) & 2);
         CHECK("continuous seek near EOF", target.state(target.user, menu_st->current_time_us, &state)
               && target.pause(target.user, true, menu_st->current_time_us)
               && target.seek(target.user, state.duration_us - 100000, menu_st->current_time_us));
         for (tick = 0; tick < 5000; tick++)
         {
            render(menu_st); task_queue_check();
            if (target.state(target.user, menu_st->current_time_us, &state)
                  && !state.seeking && state.paused && state.position_us >= state.duration_us - 150000) break;
            retro_sleep(1);
         }
         CHECK("near EOF seek settles", tick < 5000);
         CHECK("continuous playback resumes after seek", target.pause(target.user, false, menu_st->current_time_us));
         for (tick = 0; tick < 5000 && menu_st->selection_ptr != 1; tick++)
         { render(menu_st); task_queue_check(); retro_sleep(1); }
         CHECK("natural EOF opens next file", menu_st->selection_ptr == 1 && ready(menu_st));
         config_get_ptr()->bools.media_player_continuous = false;
      }
   }
   config_get_ptr()->uints.media_player_statusbars = 1;
   render(menu_st);
   CHECK("ON shows bars", !pix->media.controls.statusbars_hidden);
   CHECK("Auto-hide, ON, OFF and windowed policy", media_statusbars_check(menu_st, &pix->media, render));
   if (getenv("MEDIA_TEST_SUBTITLES"))
      CHECK("subtitle controls", media_test_subtitles(&pix->media, menu_st, render));
   if (getenv("MEDIA_TEST_EXTERNAL_SETTINGS"))
   {
      pix->media.controls.target.pause(pix->media.controls.target.user, false, menu_st->current_time_us);
      CHECK("settings preserve session and return to viewer", media_external_settings_check(menu_st, pix));
   }
   if (getenv("MEDIA_TEST_REINIT"))
   {
      gfx_thumbnail_set_paused(&pix->media_image, true, menu_st->current_time_us);
      driver_uninit(DRIVER_VIDEO_MASK, DRIVER_LIFETIME_RESET);
      drivers_init(config_get_ptr(), DRIVER_VIDEO_MASK, DRIVER_LIFETIME_RESET, false);
      CHECK("context reset reopens viewer", ready(menu_st));
      CHECK("context reset restores pause", gfx_thumbnail_get_playback_state(&pix->media_image,
               menu_st->current_time_us, &state) && state.paused);
   }
   if (native_gpu && getenv("MEDIA_TEST_BROWSER_IMAGE") && !pix->fmt_565
         && disp_get_ptr()->dispctx && disp_get_ptr()->dispctx->draw)
   {
      uint32_t hash;
      CHECK("initial preview matches viewer resolution", preview_dims == pix->media_image.dims);
      still = pix->media_image.texture;
      CHECK("viewer has a still texture", still != 0);
      if (getenv("MEDIA_TEST_CAPTURE_DIR"))
         media_native_capture(&hash, 0);
   }
   CHECK("Back dismisses viewer", pix16_menu_entry_action(pix, &entry, menu_st->selection_ptr, MENU_ACTION_CANCEL) == MENU_ACTION_NOOP && !pix->media_active);
   CHECK("hidden media is retired", !pix->media_image.anim_player && !pix->media_image.music_player);
   render(menu_st);
   if (still)
   {
      uint32_t hash;
      CHECK("first browser frame reuses the viewer texture without autoplay",
            pix->preview && pix->preview->ready && !pix->preview->due
            && pix->preview->box.w && pix16_poster.texture == still
            && !pix->media_image.texture);
      if (getenv("MEDIA_TEST_CAPTURE_DIR"))
         media_native_capture(&hash, 1);
   }
done:
   if (old_poke) { gfx_thumbnail_anim_worker_deinit(); video->poke = old_poke; }
   main_exit(NULL);
   printf("pix16 media: %u failure(s)\n", failures);
   return failures ? 1 : 0;
}
