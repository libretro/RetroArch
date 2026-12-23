#ifndef SHADER_MEDIA_TEST_H
#define SHADER_MEDIA_TEST_H

#include "../../../menu/menu_shader.h"
#include "../../../menu/menu_cbs.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)

static bool media_shader_colour(unsigned red, unsigned green, unsigned blue)
{
   video_driver_state_t *video = video_state_get_ptr();
   struct video_viewport vp;
   uint8_t *pixels;
   unsigned bpp, width, height;
   size_t at;
   bool ok, bottom_up = true;
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   width = VIDEO_SCALE_W(vp.dims);
   height = VIDEO_SCALE_H(vp.dims);
   if (!width || !height) return false;
   bpp = video->current_video->read_viewport_bgrx ? 4 : 3;
   pixels = (uint8_t*)malloc((size_t)width * height * bpp);
   if (!pixels) return false;
   ok = bpp == 4
      ? video->current_video->read_viewport_bgrx(video->data, pixels, false, &bottom_up)
      : video->current_video->read_viewport
         && video->current_video->read_viewport(video->data, pixels, false);
   at = ((size_t)(height / 2) * width + width / 2) * bpp;
   if (ok)
      ok = abs((int)pixels[at + 2] - (int)red) < 24
         && abs((int)pixels[at + 1] - (int)green) < 24
         && abs((int)pixels[at] - (int)blue) < 24;
   free(pixels);
   return ok;
}

static bool media_shader_wait(struct menu_state *menu_st,
      unsigned red, unsigned green, unsigned blue)
{
   unsigned tick;
   for (tick = 0; tick < 300; tick++)
   {
      task_queue_check();
      /* as the runloop does for a load built over frames */
      video_driver_shader_deferred_tick();
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
            config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
      render(menu_st);
      if (media_shader_colour(red, green, blue)) return true;
      retro_sleep(1);
   }
   return false;
}

static void media_shader_check(struct menu_state *menu_st, test_viewer_t *viewer)
{
   const char *reload = getenv("MEDIA_TEST_SHADER_RELOAD");
   gfx_thumbnail_t *thumbnail = test_thumbnail(viewer);
   uintptr_t texture = thumbnail->texture;
   /* A movie is its session: its texture is each frame's. Its fixture
    * is orange throughout, where the picture is red. */
   bool movie = getenv("MEDIA_TEST_SHADER_MOVIE") != NULL;
   void *session = thumbnail->anim_sess;
   unsigned r = 255, g = movie ? 165 : 0, b = 0;
   struct menu_row_view entry;
#define MEDIA_SAME() (movie ? session && thumbnail->anim_sess == session \
      : thumbnail->texture == texture)
   CHECK("CLI shader applies to a coreless red image", media_shader_wait(menu_st, 255 - r, 255 - g, 255 - b));
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   CHECK("external preset application succeeds", reload
         && menu_shader_manager_set_preset(menu_shader_get(),
            video_shader_parse_type(reload), reload, true));
   CHECK("external shader does not refresh unrelated browser entries",
         !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH));
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
   generic_menu_entry_action(menu_st->userdata, &entry,
         menu_st->selection_ptr, MENU_ACTION_NOOP);
   CHECK("external shader samples the image instead of the core frame",
         media_shader_wait(menu_st, b, g, r));
   CHECK("preset reload preserves the visible image texture without a copy",
         test_showing(viewer) && MEDIA_SAME()
         && thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE);
   command_event(CMD_EVENT_SHADER_TOGGLE, NULL);
   CHECK("shader toggle does not refresh unrelated browser entries",
         !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH));
   CHECK("shader toggle shows the picture unshaded",
         media_shader_wait(menu_st, r, g, b));
   command_event(CMD_EVENT_SHADER_TOGGLE, NULL);
   CHECK("shader toggle shades the same picture again",
         media_shader_wait(menu_st, b, g, r)
         && test_showing(viewer) && MEDIA_SAME());
   {
      /* As the desktop companion applies an edit to the menu's copy */
      unsigned tick;
      menu_shader_get()->flags |= SHDR_FLAG_MODIFIED;
      command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
      CHECK("applying changes does not refresh unrelated browser entries",
            !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH));
      for (tick = 0; tick < 600; tick++)
      {
         task_queue_check();
         video_driver_shader_deferred_tick();
         menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
               config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
         render(menu_st);
         if (tick >= 8 && video_state_get_ptr()->shader_deferred.state
               == SHADER_LOAD_IDLE)
            break;
      }
      CHECK("applying changes keeps the shaded picture",
            tick < 600 && media_shader_wait(menu_st, b, g, r)
            && test_showing(viewer) && MEDIA_SAME()
            && thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE);
   }
   CHECK("disabling the preset succeeds", menu_shader_manager_set_preset(
            menu_shader_get(), video_shader_parse_type(reload), NULL, true));
   CHECK("disabling the preset preserves browser entries",
         !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH));
   CHECK("disabling the preset restores the original red image",
         media_shader_wait(menu_st, r, g, b));
   CHECK("disabling the preset keeps the existing image texture",
         test_showing(viewer) && MEDIA_SAME());
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      char *label = stack->list[stack->size - 1].label;
      /* Exercise refresh bookkeeping without leaving the image browser. */
      stack->list[stack->size - 1].label = (char*)MENU_ENUM_LABEL_SHADER_OPTIONS_STR;
      CHECK("shader options accept a preset", menu_shader_manager_set_preset(
               menu_shader_get(), video_shader_parse_type(reload), reload, true));
      CHECK("shader options still request an entry refresh",
            menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
      stack->list[stack->size - 1].label = label;
      menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      size_t depth = stack->size;
      unsigned tick;
      CHECK("the viewer offers its Shaders toolbar action",
            viewer->media.controls.target.shaders
            && viewer->media.controls.target.image == !movie);
      CHECK("menu toggle is the viewer's", command_event(CMD_EVENT_MENU_TOGGLE, NULL));
      CHECK("menu toggle opens the picture's shader options",
            viewer->media.settings_open && !test_showing(viewer)
            && (menu_st->flags & MENU_ST_FLAG_ALIVE)
            && stack->size == depth + 1
            && string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_SHADER_OPTIONS_STR));
      CHECK("menu toggle on the shader options is the viewer's",
            command_event(CMD_EVENT_MENU_TOGGLE, NULL) && stack->size == depth);
      for (tick = 0; tick < 300 && !test_showing(viewer); tick++)
      {
         task_queue_check();
         menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
               config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
         render(menu_st);
      }
      CHECK("menu toggle returns from the shader options to the same picture",
            test_showing(viewer) && !viewer->media.settings_open
            && MEDIA_SAME()
            && thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE);
      for (tick = 0; tick < 300 && !viewer->media.controls.target.user; tick++)
      {
         menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
               config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
         render(menu_st);
      }
      CHECK("menu toggle opens the shader options again",
            command_event(CMD_EVENT_MENU_TOGGLE, NULL)
            && viewer->media.settings_open && stack->size == depth + 1);
      for (tick = 0; tick < 300 && !test_showing(viewer); tick++)
      {
         task_queue_check();
         menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
               config_get_ptr(), tick ? MENU_ACTION_NOOP : MENU_ACTION_CANCEL,
               cpu_features_get_time_usec());
         render(menu_st);
      }
      CHECK("Back from the shader options returns to the same picture",
            test_showing(viewer) && stack->size == depth
            && MEDIA_SAME()
            && thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE);
      {
         menu_file_list_cbs_t cbs = {0};
         unsigned view = config_get_ptr()->uints.menu_file_browser_view;
         char folder[PATH_MAX_LENGTH];
         const char *name = path_basename(reload);
         const char *label = MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR;
         fill_pathname_basedir(folder, reload, sizeof(folder));
         render(menu_st);
         if (!movie)
         {
            unsigned step;
            gfx_media_target_t *target = &viewer->media.controls.target;
            CHECK("enter dual view", target->spread
                  && target->spread(target->user, target->source_path));
            for (tick = 0; tick < 300 && !thumbnail->spread; tick++)
            {
               task_queue_check();
               render(menu_st);
            }
            CHECK("dual view ready", thumbnail->spread);
            render(menu_st);
            CHECK("spread starts on the second file", thumbnail->document_page == 1);
            CHECK("dual view consumes Home", test_action(viewer, MENU_ACTION_SCROLL_HOME)
                  == MENU_ACTION_NOOP);
            for (tick = 0; tick < 300 && thumbnail->document_page; tick++)
            {
               task_queue_check();
               render(menu_st);
            }
            CHECK("Home displays the first pair", thumbnail->spread
                  && thumbnail->document_page == 0 && test_showing(viewer)
                  && thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE);
            /* Three files leave one picture in the last spread. Try
             * both boundaries before returning to the first pair. */
            for (step = 0; step < 4; step++)
            {
               unsigned expected = step < 2 ? 2 : 0;
               CHECK("dual view consumes horizontal navigation",
                     test_action(viewer, step < 2 ? MENU_ACTION_RIGHT : MENU_ACTION_LEFT)
                     == MENU_ACTION_NOOP);
               for (tick = 0; tick < 300; tick++)
               {
                  task_queue_check();
                  render(menu_st);
                  if (!thumbnail->spread_job && thumbnail->document_page == expected)
                     break;
               }
               CHECK("navigate by pairs without leaving dual view",
                     thumbnail->spread && thumbnail->document_page == expected
                     && test_showing(viewer));
            }
            texture = thumbnail->texture;
         }
         CHECK("open the viewer shader picker",
               command_event(CMD_EVENT_MENU_TOGGLE, NULL)
               && viewer->media.settings_open
               && menu_rows_append(stack, folder, label, 0, 0, 0));
         {
            menu_rows_t rows = {0};
            menu_rows_t *saved = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
            size_t selection = menu_st->selection_ptr;
            CHECK("create picker parent", menu_rows_append(&rows, "..", "",
                     FILE_TYPE_PARENT_DIRECTORY, 0, 0));
            CHECK("create preset row", menu_rows_append(&rows, name, "",
                     FILE_TYPE_SHADER_PRESET, 0, 0));
            menu_st->entries.list->selection_buf[0] = &rows;
            menu_st->selection_ptr = 1;
            test_prepare(viewer);
            config_get_ptr()->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_TILES;
            render(menu_st);
            CHECK("preset picker uses Tiles and retains the viewer",
                  menu_tiles_grid_active() && viewer->media.settings_open && MEDIA_SAME());
            CHECK("preset OK reaches the picker without reopening the picture",
                  test_action(viewer, MENU_ACTION_OK) == MENU_ACTION_OK
                  && !test_showing(viewer));
            menu_st->entries.list->selection_buf[0] = saved;
            menu_st->selection_ptr = selection;
            menu_rows_deinitialize(&rows);
         }
         menu_cbs_init_bind_ok(&cbs, name, "", FILE_TYPE_SHADER_PRESET,
               0, label, strlen(label));
         CHECK("selecting a preset unwinds the entire picker",
               cbs.action_ok && !cbs.action_ok(name, "", FILE_TYPE_SHADER_PRESET, 0, 0)
               && stack->size == depth);
         for (tick = 0; tick < 300 && !test_showing(viewer); tick++)
         {
            task_queue_check();
            menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
                  config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
            render(menu_st);
         }
         render(menu_st);
         CHECK("preset restores viewer controls without an inset",
               test_showing(viewer) && MEDIA_SAME()
               && (movie || thumbnail->spread)
               && !viewer->media.settings_open && !viewer->media.controls.settings_preview
               && viewer->media.controls.target.user);
         config_get_ptr()->uints.menu_file_browser_view = view;
      }
      {
         menu_input_pointer_t saved = menu_st->input_state.pointer;
         settings_t *settings = config_get_ptr();
         unsigned mode = settings->uints.media_player_statusbars;
         bool hide = settings->bools.media_player_statusbars_windowed_hide;
         settings->uints.media_player_statusbars = 0;
         settings->bools.media_player_statusbars_windowed_hide = false;
         menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
         menu_st->input_state.pointer.flags = 0;
         render(menu_st);
         viewer->media.statusbars_activity = menu_st->current_time_us - 3000000;
         render(menu_st);
         CHECK("status bars hide after preset selection", viewer->media.statusbars_auto_hidden);
         menu_st->input_state.pointer.pos ^= 1;
         render(menu_st);
         CHECK("pointer motion reveals status bars after preset selection",
               !viewer->media.controls.statusbars_hidden);
         menu_st->input_state.pointer = saved;
         settings->uints.media_player_statusbars = mode;
         settings->bools.media_player_statusbars_windowed_hide = hide;
      }
      CHECK("Back then leaves the viewer", test_action(viewer, MENU_ACTION_CANCEL)
            == MENU_ACTION_NOOP && !test_showing(viewer));
   }
#undef MEDIA_SAME
}
#else
static void media_shader_check(struct menu_state *menu_st, test_viewer_t *viewer)
{
   (void)menu_st;
   (void)viewer;
   CHECK("shader backend is available", false);
}
#endif
#endif
