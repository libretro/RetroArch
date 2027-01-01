/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MEDIA_STATUSBARS_TEST_H
#define MEDIA_STATUSBARS_TEST_H

static bool media_statusbars_state(menu_media_controls_t *media, bool hidden)
{
   if (media->controls.statusbars_hidden != hidden) return false;
   if (hidden && media->controls.layout.unit)
   {
      unsigned dims = string_is_equal(menu_state_get_ptr()->driver_ctx->ident, "rgui")
         ? disp_get_ptr()->framebuf_dims
         : native_gpu ? video_driver_get_ui_dims() : VIDEO_SCALE_PACK(640, 480);
      const gfx_media_rect_t *panel = &media->controls.layout.panel;
      if (panel->x != 0 || panel->w != (int)VIDEO_SCALE_W(dims)
            || panel->y + panel->h != (int)VIDEO_SCALE_H(dims)) return false;
   }
   if (native_gpu && !media_native_statusbars_edges(hidden)) return false;
   /* Only null video lacks a render consumer. Never read or consume a
    * native threaded video's snapshot on the main thread. */
   if (!native_gpu)
   {
      menu_media_controls_frame(media, false);
      return menu_media_view(media)->statusbars_hidden == hidden;
   }
   return true;
}

/* Run through the real menu updater for movies, stills and music. Advancing
 * the inactivity deadline avoids sleeping for three seconds per case. */
static bool media_statusbars_check(struct menu_state *menu_st,
      menu_media_controls_t *media, void (*draw)(struct menu_state*))
{
   unsigned saved = config_get_ptr()->uints.media_player_statusbars;
   bool windowed_hide = config_get_ptr()->bools.media_player_statusbars_windowed_hide;
#if defined(ANDROID) || TARGET_OS_IOS
   bool windowed = false;
#else
   bool windowed = !config_get_ptr()->bools.video_fullscreen;
#endif
   bool ok = true;
   config_get_ptr()->bools.media_player_statusbars_windowed_hide = false;
   config_get_ptr()->uints.media_player_statusbars = 1;
   draw(menu_st);
   ok = media_statusbars_state(media, false) && media->statusbars_active;
   config_get_ptr()->uints.media_player_statusbars = 2;
   draw(menu_st);
   ok = media_statusbars_state(media, true) && ok;
   config_get_ptr()->uints.media_player_statusbars = 0;
   media->statusbars_activity = menu_st->current_time_us - 3000000;
   draw(menu_st);
   ok = media_statusbars_state(media, true) && ok;
   /* Pointer motion wakes the bars without toggling spreads or opening the editor. */
   menu_media_controls_action(media, MENU_ACTION_POINTER_MOVED, menu_st->current_time_us);
   draw(menu_st);
   ok = media_statusbars_state(media, false) && ok;
   config_get_ptr()->bools.media_player_statusbars_windowed_hide = true;
   draw(menu_st);
   ok = media_statusbars_state(media, windowed) && ok;
   menu_media_controls_action(media, MENU_ACTION_POINTER_MOVED, menu_st->current_time_us);
   draw(menu_st);
   ok = media_statusbars_state(media, windowed) && ok;
   config_get_ptr()->bools.media_player_statusbars_windowed_hide = windowed_hide;
   config_get_ptr()->uints.media_player_statusbars = saved;
   draw(menu_st);
   printf("statusbars: %s\n", ok ? "passed" : "FAILED");
   return ok;
}
#endif
