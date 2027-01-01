/* Exercise the shipping hit map and pointer callbacks without a window. */
static bool pix16_test_tap_action(pix16_t *pix, enum menu_action action)
{
   size_t i;
   for (i = 0; i < pix->hit_count; i++)
   {
      const pix16_hit_t *hit = &pix->hits[i];
      if (hit->kind == PIX16_HIT_ACTION && hit->value == (size_t)action)
      {
         int x = hit->rect.x + hit->rect.w / 2 - pix->view_x;
         int y = hit->rect.y + hit->rect.h / 2 - pix->view_y;
         pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
         pix16_pointer_up(pix, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         return true;
      }
   }
   return false;
}

static void pix16_test_edge_step(struct menu_state *menu_st, int x, int direction)
{
   pix16_t *pix = (pix16_t*)menu_st->userdata;
   menu_input_pointer_t *pointer = &menu_st->input_state.pointer;
   size_t travel = pix->scroll_track - pix->scroll_thumb_h;
   size_t step = (pix->scroll_count - pix->scroll_rows + travel - 1) / travel;
   size_t before = menu_st->entries.begin;
   int y = pix->scroll_thumb_y + pix->scroll_thumb_h / 2 - pix->view_y;
   pointer->flags = MENU_INP_PTR_FLG_PRESSED;
   pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
   pointer->flags |= MENU_INP_PTR_FLG_DRAGGED;
   pointer->pos = VIDEO_POS_PACK(0, (y + direction) * 2);
   render(menu_st);
   CHECK("edge step moves at most one pixel worth of rows",
         direction > 0
         ? menu_st->entries.begin > before && menu_st->entries.begin <= before + step
         : menu_st->entries.begin < before && menu_st->entries.begin >= before - step);
   pix16_pointer_up(pix, x, y, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
   pointer->flags = 0;
   render(menu_st);
}

static void pix16_test_keyboard_guide(pix16_t *pix, struct menu_state *menu)
{
   static const unsigned ids[] = {
      RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
      RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_SELECT
   };
   unsigned keys[ARRAY_SIZE(ids)];
   enum menu_button_symbol face = MENU_SYMBOL_NONE;
   unsigned pad = menu->legend_pad;
   unsigned profile = menu->legend_profile;
   unsigned port = menu->legend_port;
   bool keyboard = menu->legend_keyboard;
   settings_t *settings = config_get_ptr();
   bool unified = settings->bools.menu_unified_controls;
   unsigned style = settings->uints.menu_pix16_button_style;
   pix16_guide_item_t item;
   pix16_button_t right;
   unsigned i;
   menu->legend_keyboard = false;
   menu->legend_port = menu->legend_pad = 0;
   menu->legend_profile = 1;
   pix16_load_settings(pix);
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   menu->legend_pad = MAX_USERS;
   pix16_load_settings(pix);
   CHECK("last pad unplug refreshes the idle keyboard guide",
         pix->guide.keys && (pix->flags & PIX16_FLAG_FORCE_REDRAW));
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   pix16_load_settings(pix);
   menu->legend_keyboard = true;
   menu->legend_pad = 0;
   pix16_load_settings(pix);
   CHECK("pad connection leaves the active keyboard guide idle",
         !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
   {
      unsigned family = menu->legend_family;
      uint8_t preview = pix->preview_family;
      menu->legend_family = MENU_BUTTONS_PLAYSTATION;
      pix16_button_preview(pix, 20, 20, MENU_BUTTONS_NINTENDO, 0xffff);
      menu->legend_family = MENU_BUTTONS_XBOX;
      pix16_load_settings(pix);
      CHECK("a fixed style preview ignores a pad replacement",
            !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
      pix16_button_preview(pix, 20, 20, MENU_BUTTONS_AUTO, 0xffff);
      menu->legend_family = MENU_BUTTONS_PLAYSTATION;
      pix16_load_settings(pix);
      CHECK("Auto preview follows the new pad while keys stay active",
            pix->guide.keys && (pix->flags & PIX16_FLAG_FORCE_REDRAW));
      pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
      pix16_button_preview(pix, 20, 20, MENU_BUTTONS_AUTO, 0xffff);
      pix16_load_settings(pix);
      CHECK("unchanged Auto preview stays idle",
            !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
      menu->legend_pad = MAX_USERS;
      menu->legend_family = MENU_BUTTONS_AUTO;
      pix16_load_settings(pix);
      CHECK("Auto preview refreshes on unplug while keys stay active",
            pix->guide.keys && (pix->flags & PIX16_FLAG_FORCE_REDRAW));
      pix16_button_preview(pix, 20, 20, MENU_BUTTONS_AUTO, 0xffff);
      pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
      pix16_load_settings(pix);
      CHECK("unplugged Auto preview stays idle",
            !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
      menu->legend_family = family;
      pix->preview_family = preview;
   }
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   menu->legend_keyboard = false;
   menu->legend_pad = MAX_USERS;
   pix16_load_settings(pix);
   CHECK("unchanged keyboard guide stays idle",
         !(pix->flags & PIX16_FLAG_FORCE_REDRAW));

   menu->legend_pointer = true;
   menu->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   menu->input_state.pointer.flags |= MENU_INP_PTR_FLG_PRESSED;
   pix16_load_settings(pix);
   CHECK("first tap keeps the guide under the finger",
         !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
   menu->input_state.pointer.flags &= ~MENU_INP_PTR_FLG_PRESSED;
   pix16_load_settings(pix);
   item.label = "Page";
   item.key = 'L';
   pix16_guide_item_width(pix, &item, &right);
   CHECK("touch replaces keyboard page keys with two tap targets",
         (pix->flags & PIX16_FLAG_FORCE_REDRAW)
         && string_is_equal(item.button.text, "<") && string_is_equal(right.text, ">"));
   menu->legend_pointer = false;
   menu->input_state.pointer.type = MENU_POINTER_DISABLED;
   pix16_load_settings(pix);
   settings->bools.menu_unified_controls = false;
   pix16_load_settings(pix);
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   settings->bools.menu_unified_controls = true;
   pix16_load_settings(pix);
   CHECK("enabling unified keys refreshes the idle guide",
         pix->flags & PIX16_FLAG_FORCE_REDRAW);
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   for (i = 0; i < ARRAY_SIZE(ids); i++)
   {
      struct retro_keybind *bind = input_config_bind_edit(0, ids[i]);
      keys[i] = RETRO_KEYBIND_KEY(bind);
      RETRO_KEYBIND_SET_KEY(bind, RETROK_UNKNOWN);
   }
   pix16_load_settings(pix);
   CHECK("editing unified binds refreshes the idle guide",
         pix->flags & PIX16_FLAG_FORCE_REDRAW);
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   input_config_binds_changed();
   pix16_load_settings(pix);
   CHECK("routine menu poll keeps the guide idle",
         !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
   item.label = "Page";
   item.key = 'L';
   pix16_guide_item_width(pix, &item, &right);
   CHECK("unbound page keys do not advertise shoulders",
         string_is_equal(item.button.text, "-") && string_is_equal(right.text, "-"));
   item.key = 'S';
   pix16_guide_item_width(pix, &item, &right);
   CHECK("unbound keys do not advertise Start or Select",
         string_is_equal(item.button.text, "-") && string_is_equal(pix16_select_name(pix, &face), "-"));
   {
      struct retro_keybind *start = input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_START);
      struct retro_keybind *select_key = input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_SELECT);
      RETRO_KEYBIND_SET_KEY(start, RETROK_x);
      RETRO_KEYBIND_SET_KEY(select_key, RETROK_7);
      pix16_guide_item_width(pix, &item, &right);
      CHECK("remapped Start and Select use keyboard keycaps",
            !item.button.text && item.button.width == 10
            && item.button.face == MENU_SYMBOL_KEY_A + ('X' - 'A')
            && !pix16_select_name(pix, &face) && face == MENU_SYMBOL_KEY_0 + 7);
   }
   for (i = 0; i < ARRAY_SIZE(ids); i++)
   {
      struct retro_keybind *bind = input_config_bind_edit(0, ids[i]);
      RETRO_KEYBIND_SET_KEY(bind, keys[i]);
   }
   config_get_ptr()->bools.menu_unified_controls = unified;
   menu->legend_pad = 0;
   pix16_load_settings(pix);
   CHECK("reconnecting the pad refreshes the idle controller guide",
         !pix->guide.keys && (pix->flags & PIX16_FLAG_FORCE_REDRAW));
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   menu->legend_generation++;
   pix16_load_settings(pix);
   CHECK("another device changing leaves the same pad guide idle",
         !(pix->flags & PIX16_FLAG_FORCE_REDRAW));
   menu->legend_generation--;
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   settings->bools.input_menu_swap_ok_cancel_buttons ^= true;
   pix16_load_settings(pix);
   CHECK("swapping confirm and cancel refreshes the idle guide",
         pix->flags & PIX16_FLAG_FORCE_REDRAW);
   settings->bools.input_menu_swap_ok_cancel_buttons ^= true;
   pix16_load_settings(pix);
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   settings->uints.menu_pix16_button_style = style == MENU_BUTTONS_AUTO
         ? MENU_BUTTONS_PLAYSTATION : MENU_BUTTONS_AUTO;
   pix16_load_settings(pix);
   CHECK("changing button style refreshes the idle guide",
         pix->flags & PIX16_FLAG_FORCE_REDRAW);
   settings->uints.menu_pix16_button_style = style;
   menu->legend_keyboard = keyboard;
   menu->legend_port = port;
   menu->legend_pad = pad;
   menu->legend_profile = profile;
   pix16_load_settings(pix);
}

static void pix16_pointer_test(struct menu_state *menu_st, const char *fixture)
{
   pix16_t *pix = (pix16_t*)menu_st->userdata;
   menu_input_pointer_t *pointer = &menu_st->input_state.pointer;
   const pix16_hit_t *hit;
   size_t i;
   int x = 0, y = 0;
   char playlist[512];
   FILE *playlist_file;
   menu_rows_t *list;
   menu_rows_t *stack = pix16_menu_stack();
   menu_rows_clear(stack);
   menu_entries_append(stack, "", MENU_ENUM_LABEL_PLAYLISTS_TAB_STR,
         MENU_ENUM_LABEL_PLAYLISTS_TAB, MENU_PLAYLISTS_TAB, 0, 0, NULL);
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   pix->msg[0] = '\0';
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   pix->boot_active = false;
   pix->flags &= ~PIX16_FLAG_BOOT_PENDING;
#ifndef RARCH_MOBILE
   pix16_apply_size(pix, VIDEO_SCALE_PACK(960, 544));
   CHECK("Auto selects wide on Vita", PIX16_FB_WIDTH == 480);
   pix16_apply_size(pix, 0);
   CHECK("Transient zero size keeps the layout", PIX16_FB_WIDTH == 480);
   pix16_apply_size(pix, VIDEO_SCALE_PACK(640, 480));
   CHECK("Auto returns to 4:3 on resize", PIX16_FB_WIDTH == 320);
   CHECK("Wide override", pix16_layout_wide(PIX16_LAYOUT_WIDE, VIDEO_SCALE_PACK(640, 480)));
   CHECK("4:3 override", !pix16_layout_wide(PIX16_LAYOUT_STANDARD, VIDEO_SCALE_PACK(960, 544)));
#endif
   for (i = 0; i < 300; i++) render(menu_st);
#ifdef HAVE_LANGEXTRA
   {
      /* THO THAHAN + SARA II + MAI EK, PHO PHUNG + SARA UU + MAI THO. */
      const char *above = "\340\270\227\340\270\265\340\271\210";
      const char *below = "\340\270\234\340\270\271\340\271\211";
      bool shadow = pix->text_shadow;
      pix->text_shadow = false;
      pix16_clip_reset(pix);
      pix16_fill(pix, 0, 0, 32, 24, 0);
      CHECK("Thai marks fit with their base in one cell",
            pix16_units(above) == 2 && pix16_units(below) == 2
            && pix16_text(pix, 0, 8, above, 1, 1, 1) == 8);
      CHECK("Thai tone stacks above the upper vowel",
            pix->fb[4 * pix->fb_stride + 4] && pix->fb[6 * pix->fb_stride + 5]);
      pix16_text(pix, 8, 8, below, 1, 1, 0);
      CHECK("Thai lower vowel and tone share a base",
            pix->fb[16 * pix->fb_stride + 10] && pix->fb[6 * pix->fb_stride + 11]);
      CHECK("Thai wrap includes the marks", pix16_wrap_line("\340\270\227\340\270\265\340\271\210\340\270\241\340\270\262", 1) == 9);
      CHECK("Thai wrap keeps a leading vowel with its base",
            pix16_wrap_line("\340\270\201\340\271\200\340\270\201", 2) == 3);
      CHECK("Thai wrap keeps a trailing vowel with its base",
            pix16_wrap_line("\340\270\201\340\270\241\340\270\262", 2) == 3);
      CHECK("Thai numeral and baht sign occupy two cells",
            pix16_text(pix, 0, 8, "\340\271\221\340\270\277", 1, 1, 0) == 16);
      pix16_fill(pix, 0, 0, 32, 24, 0);
      pix->text_shadow = true;
      CHECK("Scaled Thai marks stay inside their cell",
            pix16_text(pix, 0, 8, above, 1, 2, 1) == 8
            && pix->fb[8] == 1 && pix->fb[4 * pix->fb_stride + 10] == 1
            && !pix->fb[16]);
      pix->text_shadow = shadow;
   }
#endif
   pix16_test_keyboard_guide(pix, menu_st);
   menu_dialog_confirm_set(menu_st, MSG_PRESS_AGAIN_TO_QUIT, CMD_EVENT_QUIT);
   {
      const char *msg = "Press again to quit the application";
      bool pointer_mode = menu_st->legend_pointer;
      bool keys = pix->guide.keys;
      bool unified = config_get_ptr()->bools.menu_unified_controls;
      int caption_x;
      pix16_button_t button;
      menu_st->legend_pointer = true;
      pix16_draw_messagebox(pix, msg);
      caption_x = pix->glove_to_x;
      menu_st->legend_pointer = false;
      config_get_ptr()->bools.menu_unified_controls = false;
      pix->guide.keys = true;
      pix->guide.unified = false;
      pix16_measure_face(pix, true, &button);
      pix16_draw_messagebox(pix, msg);
      CHECK("keyboard confirm pill fits beside the caption",
            pix->glove_to_x == caption_x - button.width);
      CHECK("dialog legends leave pointer handling to the dialog", !pix->hit_count);
      {
         bool keyboard = menu_st->legend_keyboard;
         unsigned pad = menu_st->legend_pad;
         unsigned port = menu_st->legend_port;
         unsigned profile = menu_st->legend_profile;
         unsigned id = config_get_ptr()->bools.input_menu_swap_ok_cancel_buttons
               ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
         struct retro_keybind *bind = input_config_bind_edit(0, id);
         struct input_bind_label names = {0};
         unsigned saved = bind->joykey;
         menu_st->legend_keyboard = pix->guide.keys = false;
         menu_st->legend_pad = menu_st->legend_port = 0;
         menu_st->legend_profile = 1;
         bind->joykey = 23;
         pix16_draw_messagebox(pix, msg);
         CHECK("remapped confirm uses the physical button pill",
               pix->glove_to_x == caption_x - pix16_text_w("#23")
                  - PIX16_PILL_PAD(pix) - PIX16_PILL_GAP(pix));
         names.joykey = strdup("Triangle");
         input_config_bind_names_take(0, id, &names);
         pix16_load_settings(pix);
         pix16_measure_face(pix, true, &button);
         CHECK("a profile face name uses the compact symbol",
               !button.text && button.face == MENU_SYMBOL_TRIANGLE && button.width == 13);
         names.joykey = strdup("A very long profile name that cannot fit in a dialog");
         pix16_load_settings(pix);
         pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
         input_config_bind_names_take(0, id, &names);
         pix16_load_settings(pix);
         CHECK("renaming a button refreshes the idle guide",
               pix->flags & PIX16_FLAG_FORCE_REDRAW);
         pix16_draw_messagebox(pix, msg);
         CHECK("oversized legends leave the original caption layout",
               pix->glove_to_x == caption_x);
         input_config_bind_names_drop(0, id);
         bind->joykey = saved;
         menu_st->legend_keyboard = keyboard;
         menu_st->legend_pad = pad;
         menu_st->legend_port = port;
         menu_st->legend_profile = profile;
      }
      menu_st->legend_pointer = true;
      pix16_draw_messagebox(pix, msg);
      CHECK("pointer mode restores the caption alone", pix->glove_to_x == caption_x);
      menu_st->legend_pointer = pointer_mode;
      config_get_ptr()->bools.menu_unified_controls = unified;
      pix16_load_settings(pix);
      pix->guide.keys = keys;
   }
   pix16_draw_messagebox(pix, "Press again to quit...");
   x = pix->glove_to_x;
   CHECK("Quit dialog starts on OK", menu_st->dialog_st.button_highlight == 1);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(),
         MENU_ACTION_LEFT, menu_st->current_time_us + 1000);
   pix16_draw_messagebox(pix, "Press again to quit...");
   CHECK("Left moves Quit hand to Cancel", menu_st->dialog_st.button_highlight == 0
         && pix->glove_to_x < x);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(),
         MENU_ACTION_RIGHT, menu_st->current_time_us + 1000);
   pix16_draw_messagebox(pix, "Press again to quit...");
   CHECK("Right moves Quit hand to OK", menu_st->dialog_st.button_highlight == 1
         && pix->glove_to_x == x);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(),
         MENU_ACTION_LEFT, menu_st->current_time_us + 1000);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(),
         MENU_ACTION_OK, menu_st->current_time_us + 1000);
   CHECK("Confirm on Cancel dismisses Quit without quitting",
         !menu_st->dialog_st.confirm_cmd && !menu_st->dialog_st.pending_cmd);
   pix->msg[0] = '\0';
   render(menu_st);
   list = pix16_selection_buf();
   menu_entries_clear(list);
   {
      char name[NAME_MAX_LENGTH + 32];
      bool reduced = pix->reduced_motion;
      unsigned pass;
      memset(name, 'A', sizeof(name));
      strlcpy(name + sizeof(name) - 5, ".rom", 5);
      menu_entries_append(list, name, "", MSG_UNKNOWN, FILE_TYPE_PLAIN, 0, 0, NULL);
      list->browser_sortable = false;
      list->browser_preview = false;
      pix16_help_label(pix, list, 0);
      CHECK("help requests the description without action or value text",
            pix->entry.sublabel_buffer
            && !(pix->entry.flags & (MENU_ENTRY_FLAG_LABEL_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED)));
      list->browser_sortable = true;
      CHECK("help borrows the entire filename beyond the old scratch limit",
            pix16_help_label(pix, list, 0) == list->list[0].path
            && !pix->entry.path[0] && !pix->entry.value[0]);
      for (pass = 0; pass < 2; pass++)
      {
         pix->reduced_motion = pass != 0;
         CHECK("exact column fit needs no expanded help",
               !pix16_list_label(pix, 8, 8, "ABCDEFGHIJKL", 1, 12, true));
         CHECK("clipped filename needs expanded help",
               pix16_list_label(pix, 8, 8, name, 1, 12, true));
      }
      pix->reduced_motion = reduced;
      list->browser_sortable = false;
      menu_entries_clear(list);
   }
   {
      char dir[PATH_MAX_LENGTH];
      bool found = false;
      bool movie = image_texture_get_type(fixture) == IMAGE_TYPE_MP4;
      fill_pathname_basedir(dir, fixture, sizeof(dir));
      menu_entries_append(stack, dir, MENU_ENUM_LABEL_FAVORITES_STR,
            MENU_ENUM_LABEL_FAVORITES, FILE_TYPE_DIRECTORY, 0, 0, NULL);
      menu_entries_append(list, "..", "", MENU_ENUM_LABEL_PARENT_DIRECTORY,
            FILE_TYPE_PARENT_DIRECTORY, 0, 0, NULL);
      menu_entries_append(list, path_basename(fixture), "", MENU_ENUM_LABEL_FILE_BROWSER_IMAGE,
            movie ? FILE_TYPE_MOVIE : FILE_TYPE_IMAGEVIEWER, 0, 0, NULL);
      menu_st->selection_ptr = 1;
      pix16_populate_entries(pix, NULL, NULL, 0);
      render(menu_st);
#ifdef RARCH_MOBILE
      if (!native_gpu)
      {
         pix16_render(pix, VIDEO_SCALE_PACK(1080, 2400), false);
         CHECK("mobile portrait surface", disp_get_ptr()->framebuf_dims
               == VIDEO_SCALE_PACK(320, 712));
         hit = pix16_hit_at(pix, 60, 350);
         CHECK("portrait file rows below preview", hit && hit->kind == PIX16_HIT_ENTRY);
         pointer->type = MENU_POINTER_TOUCHSCREEN;
         pointer->pos = VIDEO_POS_PACK(60, 335);
         pointer->flags = MENU_INP_PTR_FLG_PRESSED;
         pix16_pointer_down(pix, 60, 335, 0, NULL, NULL, 0);
         pix16_pointer_up(pix, 60, 335, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK("portrait tap opens file", pix->media_active);
         pix16_media_back(pix);
         pix16_render(pix, VIDEO_SCALE_PACK(1080, 2400), false);
         pix16_pointer_down(pix, 60, 335, 0, NULL, NULL, 0);
         pointer->flags |= MENU_INP_PTR_FLG_DRAGGED;
         pix16_render(pix, VIDEO_SCALE_PACK(2400, 1080), true);
         CHECK("mobile rotation cancels drag and reflows on idle",
               !pix->scroll_drag && !pix->press_active && !pix->tr_active
               && disp_get_ptr()->framebuf_dims == VIDEO_SCALE_PACK(600, 270));
         hit = pix16_hit_at(pix, 350, 60);
         CHECK("landscape file rows beside preview", hit && hit->kind == PIX16_HIT_ENTRY);
         pix16_render(pix, 0, true);
         CHECK("mobile ignores zero surface", pix->view_w == 600 && pix->view_h == 270);
         pointer->flags = 0;
         pix16_pointer_up(pix, 350, 60, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK("rotation discards touch release", !pix->media_active
               && menu_st->selection_ptr == 1 && !pix->scroll_swallow);
         pointer->type = MENU_POINTER_MOUSE;
         pointer->pos = VIDEO_POS_PACK(350, 60);
         pix16_render(pix, VIDEO_SCALE_PACK(2400, 1080), false);
         CHECK("landscape mouse hovers parent", menu_st->selection_ptr == 0);
         pointer->pos = VIDEO_POS_PACK(350, 80);
         pix16_pointer_down(pix, 350, 80, 0, NULL, NULL, 0);
         pix16_pointer_up(pix, 350, 80, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK("landscape click opens file", pix->media_active
               && menu_st->selection_ptr == 1);
         pix16_media_back(pix);
         pointer->type = MENU_POINTER_DISABLED;
         pointer->pos = 0;
         render(menu_st);
      }
#endif
      /* Run the pointer harness with --video-driver glcore and an
       * animated GIF or seekable MP4 to exercise the viewer handoff. */
      if (native_gpu && (movie || image_texture_get_type(fixture) == IMAGE_TYPE_GIF))
      {
         settings_t *settings = config_get_ptr();
         unsigned pass;
#ifdef RARCH_MOBILE
         CHECK("mobile preview uses full display", pix16_menu_fullscreen(true));
#else
         if (video_driver_thread_wrapper_active())
            CHECK("threaded widescreen previews follow the menu viewport",
                  !pix16_menu_fullscreen(true));
#endif
         for (pass = 0; pass < 2; pass++)
         {
            settings->bools.menu_file_browser_list_autoplay = pass != 0;
            settings->bools.menu_file_browser_tile_autoplay = pass == 0;
            pix16_populate_entries(pix, NULL, NULL, 0);
            for (i = 0; i < 500; i++)
            {
               task_queue_check();
               render(menu_st);
               if (pix->preview && pix->preview->ready)
                  break;
               retro_sleep(5);
            }
            CHECK("full-color preview uses a texture without opening the viewer",
                  pix->preview && pix->preview->ready && pix16_poster.texture
                  && !pix->preview->image && !pix->media_active);
            CHECK("only list autoplay controls the preview player",
                  !!(pix16_poster.flags & GFX_THUMB_FLAG_ANIM_ACTIVE) == (pass != 0));
            {
               void *player;
               gfx_thumbnail_playback_state_t state;
               int64_t seek = 0;
               CHECK("open animated file from list", pix16_media_open(pix));
               for (i = 0; i < 500; i++)
               {
                  task_queue_check();
                  render(menu_st);
                  if (pix->media_image.texture && pix->media_image.anim_player)
                     break;
                  retro_sleep(5);
               }
               player = pix->media_image.anim_player;
               if (pass && movie && gfx_thumbnail_get_playback_state(&pix->media_image,
                        menu_st->current_time_us, &state) && state.seekable)
               {
                  seek = state.duration_us / 2;
                  CHECK("seek in fullscreen viewer", gfx_thumbnail_seek(&pix->media_image,
                        seek, menu_st->current_time_us));
                  for (i = 0; i < 500; i++)
                  {
                     render(menu_st);
                     if (gfx_thumbnail_get_playback_state(&pix->media_image,
                              menu_st->current_time_us, &state) && !state.seeking
                           && state.position_us >= seek - 100000)
                        break;
                     retro_sleep(5);
                  }
               }
               pix16_menu_entry_action(pix, NULL, 1, MENU_ACTION_CANCEL);
               render(menu_st);
               if (pass)
                  CHECK("Back keeps the running viewer in the list preview",
                        player && pix->media_image.anim_player == player
                        && !pix->media_active && pix->preview && pix->preview->live);
               else
                  CHECK("Back respects disabled list autoplay",
                        !pix->media_active && !pix->media_image.anim_player);
               if (seek > 0)
               {
                  int64_t position;
                  CHECK("preview retains the viewer seek position",
                        gfx_thumbnail_get_playback_state(&pix->media_image,
                              menu_st->current_time_us, &state)
                        && state.position_us >= seek - 100000 && !state.paused);
                  position = state.position_us;
                  for (i = 0; i < 200; i++)
                  {
                     render(menu_st);
                     if (gfx_thumbnail_get_playback_state(&pix->media_image,
                              menu_st->current_time_us, &state) && state.position_us > position)
                        break;
                     retro_sleep(5);
                  }
                  CHECK("preview advances after Back", i < 200);
               }
               if (pass)
               {
                  CHECK("reopening the preview retains playback", pix16_media_open(pix)
                        && pix->media_image.anim_player == player);
                  render(menu_st);
                  settings->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_TILES;
                  pix16_menu_entry_action(pix, NULL, 1, MENU_ACTION_CANCEL);
                  render(menu_st);
                  CHECK("Back keeps the viewer playing in the selected tile",
                        pix->tiles_active && pix->media_image.anim_player == player);
               }
            }
            menu_st->selection_ptr = 0;
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            render(menu_st);
            CHECK("changing rows releases preview playback",
                  !pix->preview && !pix16_poster.anim && !pix16_poster.texture
                  && !pix->media_image.anim_player);
            menu_st->selection_ptr = 1;
         }
         return;
      }
      CHECK("preview waits for scrolling to settle", pix->preview
            && pix->preview->due && !pix->preview->pending);
      for (i = 0; i < pix->hit_count; i++)
         if (pix->hits[i].kind == PIX16_HIT_ENTRY && pix->hits[i].value == 1)
            found = pix->hits[i].rect.x > PIX16_FB_WIDTH / 3;
      CHECK("preview stays outside file row hit targets", found);
      menu_st->current_time_us += 150000;
      render(menu_st);
      CHECK("preview queued for settled row", pix->preview && pix->preview->pending);
      menu_st->selection_ptr = 0;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      render(menu_st);
      for (i = 0; i < 30; i++) task_queue_check();
      CHECK("late preview cannot replace parent row", !pix->preview);
      menu_st->selection_ptr = 1;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      render(menu_st);
      menu_st->current_time_us += 150000;
      render(menu_st);
      for (i = 0; i < 1000 && pix->preview && pix->preview->pending; i++)
      {
         task_queue_check();
         retro_sleep(1);
      }
      render(menu_st);
      CHECK("preview decoded without opening media", pix->preview
            && pix->preview->image && !pix->media_active);
      menu_entries_clear(list);
      menu_rows_pop(stack, NULL);
      menu_st->selection_ptr = 0;
      pix16_populate_entries(pix, NULL, NULL, 0);
      CHECK("preview reset on leaving directory", !pix->preview && !pix->preview_available);
   }
   for (i = 0; i < PIX16_GRID_PER_PAGE + 2; i++)
   {
      char name[32];
      snprintf(name, sizeof(name), "Grid%02u.lpl", (unsigned)i);
      menu_entries_append(list, name, "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
            FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
   }
   menu_st->selection_ptr = 0;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   render(menu_st);
   if (pix->grid_count == PIX16_GRID_PER_PAGE + 2)
   {
      pointer->type = MENU_POINTER_TOUCHSCREEN;
      for (i = 0; i < pix->hit_count; i++)
         if (pix->hits[i].kind == PIX16_HIT_ENTRY && pix->hits[i].value == pix->grid_map[3])
            break;
      CHECK("grid tile accepts touch", i < pix->hit_count);
      if (i < pix->hit_count)
      {
         x = pix->hits[i].rect.x + 5 - pix->view_x;
         y = pix->hits[i].rect.y + 5 - pix->view_y;
         pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
         pix16_pointer_up(pix, 0, y, 0, MENU_INPUT_GESTURE_SWIPE_LEFT, NULL, NULL, 0);
         CHECK("grid swipe clamps to final tile", menu_st->selection_ptr == pix->grid_map[PIX16_GRID_PER_PAGE + 1]
               && !pix->hit_count);
      }
      pointer->type = MENU_POINTER_MOUSE;
      pix->order_open = true;
      pix16_order_fill(pix, false);
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      render(menu_st);
      for (i = 0; i < pix->hit_count; i++)
         if (pix->hits[i].kind == PIX16_HIT_PAGE) break;
      CHECK("System Order hides grid page targets", i == pix->hit_count);
      pix->order_open = false;
      pix->order_focus = true;
      pix->hit_count = 0;
      pix16_page_dots(pix, 200, 100, 0, 0);
      pix16_pointer_down(pix, 189, 103, 0, NULL, NULL, 0);
      pix16_pointer_up(pix, 189, 103, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
      CHECK("page click clears bar focus and old hits", !PIX16_BAR_FOCUS(pix)
            && !pix->hit_count && menu_st->selection_ptr == pix->grid_map[0]
            && menu_st->input_state.ptr == menu_st->selection_ptr);
   }
   else CHECK("grid has two pages", false);
   for (i = pix->grid_count; i < 12 * PIX16_GRID_PER_PAGE + 1; i++)
      menu_entries_append(list, "Extra.lpl", "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
            FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
   pix16_grid_build(pix);
   pix->grid_pages = 13;
   pix->grid_page = 12;
   pix->hit_count = 0;
   pix16_page_dots(pix, 200, 100, 0, 0);
   CHECK("page dots include page 13", pix->hit_count == 12
         && pix->grid_count == 12 * PIX16_GRID_PER_PAGE + 1
         && pix->hits[11].value == pix->grid_map[pix->grid_count - 1]);
   pix->grid_page = pix->grid_pages = pix->hit_count = 0;
   menu_entries_clear(list);
   {
      char *names = pix16_cfg_file("pix16_names.txt");
      char *icons = pix16_cfg_file("pix16_icons.txt");
      CHECK("dotted fixture uses fresh files", names && icons
            && !path_is_valid(names) && !path_is_valid(icons));
      if (names && icons && !path_is_valid(names) && !path_is_valid(icons))
      {
         pix16_tile_info_t tile;
         bool found = false;
         menu_entries_append(list, "Series.One.lpl", "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
               FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
         menu_entries_append(list, "Sega - Genesis.lpl", "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
               FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
         pix16_grid_build(pix);
         CHECK("dotted fixture saves overrides",
               pix16_ovr_set(&pix16_names, "Series", NULL, "Parent")
               && pix16_ovr_set(&pix16_names, "Series.One", pix16_canonical_key("Series.One"), "Episode")
               && pix16_ovr_set(&pix16_names, "Sega - Mega Drive - Genesis", NULL, "Console")
               && pix16_ovr_set(&pix16_icons, "TestGenesisArt", NULL, "OtherArt")
               && pix16_ovr_set(&pix16_icons, "Sega - Genesis", NULL, "TestGenesisArt"));
         pix16_ovr_loaded = false;
         pix16_tile_info(pix, 0, &tile);
         CHECK("dotted tile prefers its own rename", string_is_equal_noncase(tile.name, "Episode"));
         CHECK("dotted rename preserves its prefix", string_is_equal_noncase(pix16_name_of("Series"), "Parent"));
         pix16_tile_info(pix, 1, &tile);
         CHECK("alias name falls back to canonical key", string_is_equal_noncase(tile.name, "Console"));
         /* Even a missing asset leaves its requested name in the cache. */
         for (i = 0; i < PIX16_ART_BUCKETS && !found; i++)
         {
            const struct pix16_art *art;
            for (art = pix->arts[i]; art; art = art->next)
               if (string_is_equal((const char*)(art + 1), "TestGenesisArt"))
                  found = true;
         }
         CHECK("alias icon uses the playlist key", found);
         filestream_delete(names);
         filestream_delete(icons);
         pix16_ovr_loaded = false;
         menu_entries_clear(list);
      }
      free(names);
      free(icons);
   }
   for (i = 0; i < 300; i++)
   {
      char name[32];
      snprintf(name, sizeof(name), "Long%03u.lpl", (unsigned)i);
      menu_entries_append(list, name, "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
            FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
   }
   pix->order_open = true;
   pix16_order_fill(pix, false);
   CHECK("large library exposes every system", pix->order_n == 300);
   if (pix->order_n == 300)
   {
      {
         unsigned icons;
         for (icons = 0; icons < 2; icons++)
         {
            char *path = pix16_cfg_file(icons ? "pix16_icons.txt" : "pix16_names.txt");
            FILE *rules = path && !path_is_valid(path) ? fopen(path, "wb") : NULL;
            CHECK("override fixture uses a fresh file", rules != NULL);
            if (rules)
            {
               const char *(*lookup)(const char*) = icons ? pix16_icon_of : pix16_name_of;
               pix16_rules_t *table = icons ? &pix16_icons : &pix16_names;
               const char *alias = icons ? NULL : "Canonical";
               char temp[PATH_MAX_LENGTH];
               bool blocked;
               for (i = 0; i < 100; i++)
                  fprintf(rules, "Long%03u=Original%03u\n", (unsigned)i, (unsigned)i);
               fputs("long099 = Duplicate\n", rules);
               fclose(rules);
               pix16_ovr_loaded = false;
               CHECK("override lookup beyond 64 prefers the first match",
                     string_is_equal_noncase(lookup("LONG099"), "Original099"));
               CHECK("override appends past 64", pix16_ovr_set(table, "Long100", alias, "Edited"));
               pix16_ovr_loaded = false;
               CHECK("aliased override survives reload",
                     string_is_equal_noncase(lookup("Long100"), "Edited")
                     && (!alias || string_is_equal_noncase(lookup(alias), "Edited"))
                     && string_is_equal_noncase(lookup("Long099"), "Original099"));
               blocked = filestream_atomic_temp_name(temp, sizeof(temp), path)
                     && !path_is_valid(temp) && path_mkdir(temp);
               CHECK("override blocked save fixture", blocked);
               if (blocked)
               {
                  CHECK("override rolls back a blocked edit",
                        !pix16_ovr_set(table, "Long100", alias, "Blocked")
                        && string_is_equal_noncase(lookup("Long100"), "Edited")
                        && (!alias || string_is_equal_noncase(lookup(alias), "Edited")));
                  path_rmdir(temp);
               }
               CHECK("override clears both keys", pix16_ovr_set(table, "Long100", alias, ""));
               pix16_ovr_loaded = false;
               CHECK("override removal survives reload", !lookup("Long100")
                     && (!alias || !lookup(alias)) && table->count == 101);
               filestream_delete(path);
               pix16_ovr_loaded = false;
            }
            free(path);
         }
      }
      {
         char *path = pix16_cfg_file("pix16_groups.txt");
         FILE *rules = path && !path_is_valid(path) ? fopen(path, "wb") : NULL;
         CHECK("group rule fixture uses a fresh file", rules != NULL);
         if (rules)
         {
            for (i = 0; i < 128; i++)
               fprintf(rules, "Long%03u = %s\n", (unsigned)i, i < 64 ? "HOME" : "Long299");
            fputs("Dotted.Name = ARCADE\nlong000 = HIDDEN\n", rules);
            fclose(rules);
            pix16_groups_load();
            CHECK("group rules load beyond 64", pix16_groups.count == 130);
            CHECK("group lookup preserves dots and first match",
                  string_is_equal_noncase(pix16_group_host_of("dir/Dotted.Name.LPL"), "ARCADE")
                  && string_is_equal_noncase(pix16_group_host_of("Dotted.Name"), "ARCADE")
                  && string_is_equal_noncase(pix16_group_host_of("LONG000.lpl"), "HOME"));
            pix16_groups_set("Long128", "HIDDEN");
            pix16_groups_set("long127", "HOME");
            pix16_groups_load();
            CHECK("group edits survive reload", pix16_groups.count == 131
                  && pix16_is_hidden("Long128.lpl")
                  && string_is_equal_noncase(pix16_group_host_of("Long127.lpl"), "HOME"));
            pix16_grid_build(pix);
            CHECK("group grid shows merged and hidden rules beyond 64",
                  pix->grid_count == 236 && pix->sub_count == 63
                  && pix16_sub_host(pix, 126) == 299);
            {
               char temp[PATH_MAX_LENGTH];
               bool blocked = filestream_atomic_temp_name(temp, sizeof(temp), path)
                     && !path_is_valid(temp) && path_mkdir(temp);
               CHECK("blocked group save fixture", blocked);
               if (blocked)
               {
                  pix16_groups_set("Long128", "HOME");
                  CHECK("failed save restores hidden rule", pix16_is_hidden("Long128.lpl"));
                  pix16_groups_unmerge(list, "Long299");
                  CHECK("failed save restores split members",
                        string_is_equal_noncase(pix16_group_host_of("Long126"), "Long299"));
                  path_rmdir(temp);
                  pix16_groups_load();
                  CHECK("blocked edits leave saved groups intact", pix16_groups.count == 131
                        && pix16_is_hidden("Long128.lpl"));
               }
            }
            pix16_groups_unmerge(list, "Long128");
            CHECK("group lookup survives removal", !pix16_is_hidden("Long128.lpl")
                  && string_is_equal_noncase(pix16_group_host_of("Long126.lpl"), "Long299"));
            pix16_groups_set("Absent", "Long299");
            strlcpy(pix->mg_member, "long299", sizeof(pix->mg_member));
            pix16_mg_apply(pix, PIX16_MG_UNMERGE);
            menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
            CHECK("split all refreshes the group index", !pix16_group_host_of("Long064.lpl")
                  && !pix16_group_host_of("Long126.lpl"));
            pix16_groups_load();
            pix16_grid_build(pix);
            CHECK("split all retains absent and unrelated rules after reload",
                  pix16_groups.count == 68 && pix->grid_count == 300 && !pix->sub_count
                  && string_is_equal_noncase(pix16_group_host_of("Absent"), "Long299")
                  && string_is_equal_noncase(pix16_group_host_of("Long127"), "HOME"));
            pix16_groups_set("HOME", "HIDDEN");
            strlcpy(pix->mg_member, "Home", sizeof(pix->mg_member));
            pix16_mg_apply(pix, PIX16_MG_UNMERGE);
            menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
            pix16_groups_load();
            CHECK("reserved name only clears the selected system", pix16_groups.count == 68
                  && !pix16_is_hidden("HOME.lpl")
                  && string_is_equal_noncase(pix16_group_host_of("Long000"), "HOME"));
            filestream_delete(path);
            pix16_groups_load();
         }
         free(path);
      }
      pix->order_sel = 0;
      pix16_draw_order(pix, true);
      menu_st->driver_ctx->wheel_scroll(pix, 400);
      pix16_draw_order(pix, true);
      CHECK("wheel reaches system 300", pix->order_sel == 299
            && pix->order_begin + pix->scroll_rows == 300);
      pix16_mg_open(pix);
      CHECK("system 300 has the right actions", !strcmp(pix->mg_member, "Long299"));
      pix16_mg_apply(pix, PIX16_MG_MERGE);
      CHECK("merge targets include systems past 255", pix16_mg_pick_count(pix) == 299
            && strstr(pix16_mg_pick_text(pix, 298), "Long298"));
      pix->mg_open = pix->mg_pick = false;
      pix16_order_move(pix, -1);
      {
         char *path = pix16_order_file();
         CHECK("saved order fixture has a fresh path", path && !path_is_valid(path));
         if (path && !path_is_valid(path))
         {
            CHECK("save large library order", pix16_order_commit(pix));
            pix16_order_load();
            pix16_order_fill(pix, false);
            CHECK("saved order survives reload past 255", pix16_order_n == 300
                  && pix16_order_rank(list, 299) == 298 && pix16_order_rank(list, 298) == 299);
            pix16_grid_build(pix);
            CHECK("large library grid follows saved order", pix->grid_count == 300
                  && pix->grid_map[298] == 299 && pix->grid_map[299] == 298);
            /* Keep saved entries that are absent from a later scan. */
            pix->order_n = 2;
            pix->order_sel = 0;
            pix16_order_move(pix, 1);
            {
               char temp[PATH_MAX_LENGTH];
               bool blocked = filestream_atomic_temp_name(temp, sizeof(temp), path)
                     && !path_is_valid(temp) && path_mkdir(temp);
               CHECK("blocked order save fixture", blocked);
               if (blocked)
               {
                  CHECK("blocked order save reports failure", !pix16_order_commit(pix));
                  CHECK("failed save restores old order and keeps pending move",
                        pix16_order_rank(list, 0) == 0 && pix->order_row[0] == 1);
                  path_rmdir(temp);
                  pix16_order_load();
                  CHECK("blocked save leaves old order intact", pix16_order_rank(list, 0) == 0);
               }
            }
            /* Simulate a load interrupted after the first two names. */
            pix16_order_n = 2;
            pix16_order_index();
            pix16_order_incomplete = true;
            CHECK("partial order cannot replace the saved file", !pix16_order_commit(pix));
            pix16_order_load();
            CHECK("complete order reload enables retry", !pix16_order_incomplete
                  && pix16_order_n == 300 && pix16_order_rank(list, 0) == 0);
            CHECK("save order with absent systems", pix16_order_commit(pix));
            pix16_order_load();
            CHECK("saved order retains absent systems", pix16_order_n == 300
                  && pix16_order_rank(list, 1) == 0 && pix16_order_rank(list, 0) == 1
                  && pix16_order_rank(list, 299) == 298 && pix16_order_rank(list, 298) == 299);
            /* Exercise stable ties, unranked entries and a duplicate
             * saved name without changing the saved file. */
            {
               static const char *const paths[] = {
                  "Other.lpl", "A.B.lpl", "Missing.lpl", "a.b.LPL", "First"
               };
               menu_entries_clear(list);
               for (i = 0; i < 5; i++)
               {
                  menu_entries_append(list, paths[i], "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
                        FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
                  pix->grid_map[i] = i;
               }
               pix16_order_n = 3;
               strlcpy(pix16_order[0], "FIRST", sizeof(pix16_order[0]));
               strlcpy(pix16_order[1], "a.b", sizeof(pix16_order[1]));
               strlcpy(pix16_order[2], "A.B", sizeof(pix16_order[2]));
               pix16_order_index();
               CHECK("rank lookup prefers first duplicate", pix16_order_rank(list, 1) == 1
                     && pix16_order_rank(list, 3) == 1 && pix16_order_rank(list, 4) == 0);
               pix->grid_count = 5;
               pix->sub_count = 1;
               pix->sub_idx[0] = 77;
               pix16_order_apply(pix, list);
               CHECK("stable ties and unranked playlists", pix->grid_map[0] == 4
                     && pix->grid_map[1] == 1 && pix->grid_map[2] == 3
                     && pix->grid_map[3] == 0 && pix->grid_map[4] == 2);
               CHECK("stable group storage", pix->sub_idx[0] == 77);
               pix->sub_count = 0;
               /* Save one visible dotted name alongside duplicate
                * visible and absent entries from the old file. */
               strlcpy(pix16_order[3], "first", sizeof(pix16_order[3]));
               pix16_order_n = 4;
               pix16_order_index();
               pix->order_n = 1;
               pix->order_row[0] = 0;
               pix->order_slots[0].index = 1;
               CHECK("save with duplicate entries", pix16_order_commit(pix));
               pix16_order_load();
               CHECK("save drops duplicates and retains the first absent spelling",
                     pix16_order_n == 2 && !strcmp(pix16_order[0], "A.B")
                     && !strcmp(pix16_order[1], "FIRST"));
            }
            filestream_delete(path);
            pix16_order_load();
         }
         free(path);
      }
      pix->order_sel = pix->order_begin = 0;
   }
   /* Exercise the modal through the real grid action dispatch. */
   menu_entries_clear(list);
   for (i = 0; i < 2; i++)
      menu_entries_append(list, i ? "Second.lpl" : "First.lpl", "",
            MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
            FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
   menu_st->selection_ptr = 0;
   pix->order_open = true;
   pix16_order_fill(pix, false);
   pix16_draw_order(pix, true);
   i = pix->hit_count;
   pix16_draw_grid_footer(pix);
   CHECK("grid footer cannot save System Order", i && pix->hit_count == i);
   for (i = 0; i < pix->hit_count; i++)
      if (pix->hits[i].kind == PIX16_HIT_ORDER_ROW && pix->hits[i].value == 1) break;
   CHECK("second system is tappable", i < pix->hit_count);
   if (i < pix->hit_count)
   {
      x = pix->hits[i].rect.x + 5 - pix->view_x;
      y = pix->hits[i].rect.y + 5 - pix->view_y;
      pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
      pix16_pointer_up(pix, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
      CHECK("tap selects without saving", pix->order_open && pix->order_sel == 1);
      {
         size_t slot = pix->order_row[1];
         size_t saved = pix16_order_n;
         pix16_draw_order(pix, true);
         CHECK("last row has no move down target", !pix16_test_tap_action(pix, MENU_ACTION_RIGHT));
         CHECK("move up keeps the selected system", pix16_test_tap_action(pix, MENU_ACTION_LEFT)
               && !pix->order_sel && pix->order_row[0] == slot);
         pix16_order_refresh(pix);
         CHECK("refresh keeps pending order", pix->order_row[0] == slot);
         pix16_draw_order(pix, false);
         /* Cross the second row on the way from the first to the footer. */
         pointer->flags = 0;
         pointer->pos = VIDEO_POS_PACK(x, y);
         pix16_pointer_update(pix);
         CHECK("crossing rows preserves the system selected for moving",
               !pix->order_sel && pix->order_row[0] == slot);
         CHECK("first row has no move up target", !pix16_test_tap_action(pix, MENU_ACTION_LEFT));
         pointer->type = MENU_POINTER_TOUCHSCREEN;
         CHECK("move down restores the selected system", pix16_test_tap_action(pix, MENU_ACTION_RIGHT)
               && pix->order_sel == 1 && pix->order_row[1] == slot);
         pointer->type = MENU_POINTER_MOUSE;
         pix->grid_count = 0;
         pix16_menu_entry_action(pix, &pix->entry, 0, MENU_ACTION_UP);
         pix16_menu_entry_action(pix, &pix->entry, 0, MENU_ACTION_DOWN);
         CHECK("navigation skips the grid behind System Order", !pix->grid_count);
         CHECK("row navigation does not commit order", pix16_order_n == saved);
      }
      pix16_draw_order(pix, true);
      for (i = 0; i < pix->hit_count; i++)
         if (pix->hits[i].kind == PIX16_HIT_ACTION && pix->hits[i].value == MENU_ACTION_INFO) break;
      if (i < pix->hit_count)
      {
         x = pix->hits[i].rect.x + 5 - pix->view_x;
         y = pix->hits[i].rect.y + 5 - pix->view_y;
         pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
         pix16_pointer_up(pix, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
      }
      CHECK("Actions opens for selected system", pix->mg_open && pix->order_sel == 1);
      pix16_draw_order(pix, true);
      i = pix->hit_count;
      pix16_j_grid_footer(pix, PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H);
      CHECK("grid footer cannot activate a highlighted action", i && pix->hit_count == i);
      pix16_mg_apply(pix, PIX16_MG_MERGE);
      pix16_draw_order(pix, false);
      CHECK("Back exits merge picker without merging", pix->mg_pick && pix16_test_tap_action(pix, MENU_ACTION_CANCEL)
            && !pix->mg_pick && pix->mg_open && pix->order_sel == 1);
      pix16_mg_apply(pix, PIX16_MG_ICON);
      {
         settings_t *cfg = config_get_ptr();
         char saved[PATH_MAX_LENGTH], dir[PATH_MAX_LENGTH], file[PATH_MAX_LENGTH];
         char *root = pix16_cfg_file("pix16-test-assets");
         size_t builtin = ARRAY_SIZE(pix16_dot_programs), row;
         CHECK("empty assets fixture has a fresh path", root && !path_is_valid(root));
         if (root && !path_is_valid(root))
         {
            strlcpy(saved, cfg->paths.directory_assets, sizeof(saved));
            strlcpy(cfg->paths.directory_assets, root, sizeof(cfg->paths.directory_assets));
            pix16_mg_input(pix, MENU_ACTION_OK);
            CHECK("missing assets offer built-in icons", pix->mg_icons && pix->mg_pick
                  && pix16_mg_pick_count(pix) == builtin);
            for (row = 0; pix->mg_icons && row < builtin; row++)
               if (!pix16_art_load(pix, pix16_mg_pick_text(pix, row), true))
                  break;
            CHECK("every built-in pick renders without files", row == builtin);
            pix16_mg_input(pix, MENU_ACTION_CANCEL);
            pix16_mg_apply(pix, PIX16_MG_ICON);
            fill_pathname_join_special(dir, root, "xmb/dot-art/png", sizeof(dir));
            CHECK("empty assets directory created", path_mkdir(dir));
            pix16_mg_input(pix, MENU_ACTION_OK);
            CHECK("empty assets offer built-in icons", pix->mg_icons && pix->mg_pick
                  && pix16_mg_pick_count(pix) == builtin);
            menu_st->driver_ctx->wheel_scroll(pix, 1);
            CHECK("empty assets still allow wheel navigation", pix->mg_sel == 1 && pix->order_sel == 1);
            menu_st->driver_ctx->wheel_scroll(pix, -1);
            pix16_mg_input(pix, MENU_ACTION_CANCEL);
            pix16_mg_apply(pix, PIX16_MG_ICON);
            fill_pathname_join_special(file, dir, "acorn - Atom.png", sizeof(file));
            CHECK("duplicate fixture created", filestream_write_file(file, "x", 1));
            fill_pathname_join_special(file, dir, "Maker - Retry.png", sizeof(file));
            CHECK("extra icon fixture created", filestream_write_file(file, "x", 1));
            pix16_mg_input(pix, MENU_ACTION_OK);
            CHECK("installed icons merged without duplicates", pix16_mg_pick_count(pix) == builtin + 1);
            for (row = 0; row < pix16_mg_pick_count(pix); row++)
               if (string_is_equal(pix16_mg_pick_text(pix, row), "Maker - Retry"))
                  break;
            CHECK("additional icon found", row < pix16_mg_pick_count(pix));
            for (row = 0; row < pix16_mg_pick_count(pix); row++)
               if (string_is_equal(pix16_mg_pick_text(pix, row), "acorn - Atom"))
                  break;
            CHECK("installed spelling preserved, invalid PNG uses built-in artwork",
                  row < pix16_mg_pick_count(pix)
                  && pix16_art_load(pix, pix16_mg_pick_text(pix, row), true));
            filestream_delete(file);
            fill_pathname_join_special(file, dir, "acorn - Atom.png", sizeof(file));
            strlcpy(cfg->paths.directory_assets, saved, sizeof(cfg->paths.directory_assets));
            filestream_delete(file);
            path_rmdir(dir);
            fill_pathname_join_special(dir, root, "xmb/dot-art", sizeof(dir));
            path_rmdir(dir);
            fill_pathname_join_special(dir, root, "xmb", sizeof(dir));
            path_rmdir(dir);
            path_rmdir(root);
         }
         free(root);
      }
      pix16_draw_order(pix, true);
      CHECK("Back exits icon picker without applying", pix->mg_pick && pix16_test_tap_action(pix, MENU_ACTION_CANCEL)
            && !pix->mg_pick && !pix->mg_icon && pix->mg_open);
      pix16_mg_input(pix, MENU_ACTION_CANCEL);
      pix16_draw_order(pix, true);
      CHECK("Back closes System Order without saving", pix16_test_tap_action(pix, MENU_ACTION_CANCEL)
            && !pix->order_open && !MENU_ENTRIES_NEEDS_REFRESH(menu_st));
   }
   pix->mg_open = pix->order_open = false;
   pix->order_sel = 0;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   render(menu_st);
   CHECK("menu publishes pointer targets", pix->hit_count > 0);
   for (i = 0; i < pix->hit_count; i++)
      if (pix->hits[i].kind == PIX16_HIT_GEAR) break;
   CHECK("settings toolbar is touchable", i < pix->hit_count);
   if (i == pix->hit_count) return;
   hit = &pix->hits[i];
   x = hit->rect.x + hit->rect.w / 2;
   y = hit->rect.y + hit->rect.h / 2;
   pointer->type = MENU_POINTER_MOUSE;
   pointer->flags = 0;
   pointer->pos = VIDEO_POS_PACK((x - pix->view_x) * 2, (y - pix->view_y) * 2);
   render(menu_st);
   CHECK("mouse movement selects settings", pix->gear_focus);
   CHECK("mouse movement enables upward hand", pix->mouse_cursor);
   {
      size_t selected = menu_st->selection_ptr;
      CHECK("shared cursor timeout is handled", menu_st->driver_ctx->environ_cb(
            MENU_ENVIRON_DISABLE_MOUSE_CURSOR, NULL, pix) == 0);
      CHECK("timeout restores D-pad mode", !pix->mouse_cursor && !pix->glove_valid);
      render(menu_st);
      CHECK("timeout snaps hand to the selected element", pix->gear_focus
            && menu_st->selection_ptr == selected && pix->glove_valid
            && pix->glove_from_x == pix->glove_to_x
            && pix->glove_from_y == pix->glove_to_y);
      render(menu_st);
      CHECK("stationary mouse stays inactive after timeout", !pix->mouse_cursor);
      pointer->pos = VIDEO_POS_PACK((x + 1 - pix->view_x) * 2, (y - pix->view_y) * 2);
      render(menu_st);
      CHECK("moving mouse wakes upward cursor again", pix->mouse_cursor);
   }

   MENU_ENTRY_INITIALIZE(pix->entry);
   pix16_menu_entry_action(pix, &pix->entry, menu_st->selection_ptr, MENU_ACTION_DOWN);
   CHECK("D-pad restores selection hand", !pix->mouse_cursor);
   render(menu_st);
   CHECK("stationary mouse leaves D-pad in control", !pix->mouse_cursor);
   pointer->type = MENU_POINTER_TOUCHSCREEN;
   pointer->flags = MENU_INP_PTR_FLG_PRESSED;
   render(menu_st);
   CHECK("touch selects settings with normal hand", pix->gear_focus && !pix->mouse_cursor);
   pix16_pointer_up(pix, x - pix->view_x, y - pix->view_y, 0,
         MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   pointer->flags = 0;
   render(menu_st);
   CHECK("touch opens settings", pix16_root_tab() == PIX16_TAB_SETUP);
   for (i = 0; i < 300; i++) render(menu_st);
   for (i = 0; i < pix->hit_count; i++)
      if (pix->hits[i].kind == PIX16_HIT_ENTRY && pix->hits[i].value == 1) break;
   CHECK("settings list publishes rows", i < pix->hit_count);
   if (i < pix->hit_count)
   {
      hit = &pix->hits[i];
      x = hit->rect.x + hit->rect.w / 2;
      y = hit->rect.y + hit->rect.h / 2;
      pointer->type = MENU_POINTER_MOUSE;
      pointer->pos = VIDEO_POS_PACK((x - pix->view_x) * 2, (y - pix->view_y) * 2);
      render(menu_st);
      CHECK("hover selects the drawn settings row", menu_st->selection_ptr == 1);
      menu_st->driver_ctx->wheel_scroll(pix, 1);
      CHECK("wheel down advances the settings list", menu_st->selection_ptr == 2);
      menu_st->driver_ctx->wheel_scroll(pix, -1);
      CHECK("wheel up returns to the previous setting", menu_st->selection_ptr == 1);
      CHECK("wheel retains the mouse cursor", pix->mouse_cursor);
   }
   list = pix16_selection_buf();
   menu_entries_clear(list);
   CHECK("System Information action", menu_entries_append(list,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SYSTEM_INFORMATION),
         MENU_ENUM_LABEL_SYSTEM_INFORMATION_STR, MENU_ENUM_LABEL_SYSTEM_INFORMATION,
         MENU_SETTING_ACTION, 0, 0, NULL));
   menu_st->selection_ptr = 0;
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   pointer->type = MENU_POINTER_DISABLED;
   pix16_get_entry(pix, 0);
   pix16_menu_entry_action(pix, &pix->entry, 0, MENU_ACTION_OK);
   for (i = 0; i < 300; i++)
   {
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(),
            MENU_ACTION_NOOP, menu_st->current_time_us + 1000);
      task_queue_check();
      render(menu_st);
   }
   CHECK("real System Information rows", pix16_selection_buf()->size > 8);
   menu_st->selection_ptr = 5;
   menu_st->scroll.steps = 5;
   menu_st->driver_ctx->wheel_scroll(pix, -1);
   CHECK("System Information wheel up selects previous row", menu_st->selection_ptr == 4);
   menu_st->driver_ctx->wheel_scroll(pix, 1);
   CHECK("System Information wheel down selects next row", menu_st->selection_ptr == 5);
   CHECK("wheel restores keyboard acceleration", menu_st->scroll.steps == 5);
   menu_st->scroll.steps = 1;
   snprintf(playlist, sizeof(playlist), "%s.lpl", fixture);
   playlist_file = fopen(playlist, "wb");
   CHECK("create playlist click fixture", playlist_file != NULL);
   if (playlist_file)
   {
      fputs("{\"version\":\"1.5\",\"items\":[]}", playlist_file);
      fclose(playlist_file);
      list = pix16_selection_buf();
      {
         unsigned kind, row;
         for (kind = 0; kind < 2; kind++)
         {
            size_t depth = pix16_stack_depth(), before;
            menu_entries_clear(list);
            for (row = 0; row < 1000; row++)
               menu_entries_append(list, playlist, "",
                     MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
                     FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL);
            menu_st->selection_ptr = 45;
            menu_st->entries.begin = 43;
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            for (i = 0; i < 300; i++) render(menu_st);
            for (i = 0; i < pix->hit_count; i++)
               if (pix->hits[i].kind == PIX16_HIT_SCROLL) break;
            CHECK("long list exposes a scrollbar target", i < pix->hit_count);
            if (i == pix->hit_count) break;
            menu_st->driver_ctx->wheel_scroll(pix, 1);
            CHECK("wheel invalidates old row targets", !pix->hit_count);
            menu_st->driver_ctx->wheel_scroll(pix, 1);
            menu_st->driver_ctx->wheel_scroll(pix, 1);
            render(menu_st);
            CHECK("wheel burst moves the viewport with the selected row",
                  menu_st->entries.begin == 46 && menu_st->selection_ptr == 48
                  && menu_st->input_state.ptr == 48);
            menu_st->driver_ctx->wheel_scroll(pix, -3);
            render(menu_st);
            CHECK("reverse wheel restores the viewport",
                  menu_st->entries.begin == 43 && menu_st->selection_ptr == 45);
            if (kind)
            {
               for (i = 0; i < pix->hit_count; i++)
                  if (pix->hits[i].kind == PIX16_HIT_ENTRY && pix->hits[i].value == 46)
                     break;
               CHECK("playlist pan has a row below the selection", i < pix->hit_count);
               if (i == pix->hit_count) break;
               hit = &pix->hits[i];
               x = hit->rect.x + hit->rect.w / 2 - pix->view_x;
               y = hit->rect.y + hit->rect.h / 2 - pix->view_y;
               pointer->type = MENU_POINTER_TOUCHSCREEN;
               pointer->flags = MENU_INP_PTR_FLG_PRESSED;
               pointer->pos = VIDEO_POS_PACK(x * 2, y * 2);
               pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
               render(menu_st);
               CHECK("playlist pan starts without selecting the touched row",
                     pix->scroll_pan && menu_st->selection_ptr == 45);
               pointer->flags |= MENU_INP_PTR_FLG_DRAGGED;
               pointer->pos = VIDEO_POS_PACK(x * 2,
                     (y - pix->scroll_track / (int)pix->scroll_rows) * 2);
               render(menu_st);
               CHECK("playlist pan retains the selection offset",
                     menu_st->entries.begin == 44 && menu_st->selection_ptr == 46);
               pix16_pointer_up(pix, x, y, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
               CHECK("reversed playlist pan restores the original selection",
                     menu_st->entries.begin == 43 && menu_st->selection_ptr == 45);
               pointer->flags = 0;
               render(menu_st);
            }
            for (i = 0; i < pix->hit_count; i++)
               if (pix->hits[i].kind == PIX16_HIT_SCROLL) break;
            if (i == pix->hit_count) break;
            hit = &pix->hits[i];
            x = hit->rect.x + hit->rect.w / 2;
            y = pix->scroll_thumb_y + pix->scroll_thumb_h / 2;
            before = menu_st->entries.begin;
            pointer->type = kind ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
            pointer->flags = MENU_INP_PTR_FLG_PRESSED;
            pointer->pos = VIDEO_POS_PACK((x - pix->view_x) * 2, (y - pix->view_y) * 2);
            pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
            render(menu_st);
            CHECK("grabbing thumb preserves scroll position", pix->scroll_drag && menu_st->entries.begin == before);
            pointer->flags |= MENU_INP_PTR_FLG_DRAGGED;
            {
               int start = pix->scroll_thumb_y;
               int dy;
               for (dy = 1; dy <= 12; dy++)
               {
                  pointer->pos = VIDEO_POS_PACK((x - pix->view_x) * 2, (y + dy - pix->view_y) * 2);
                  render(menu_st);
                  if (pix->scroll_thumb_y != start + dy)
                     break;
               }
               CHECK("thumb follows every pixel of a slow drag", dy == 13);
               pointer->pos = VIDEO_POS_PACK((x - pix->view_x) * 2, (y - pix->view_y) * 2);
               render(menu_st);
               CHECK("returning the thumb restores the exact row", menu_st->entries.begin == before);
            }
            pointer->pos = VIDEO_POS_PACK(0, (pix->scroll_top + pix->scroll_track + 20 - pix->view_y) * 2);
            render(menu_st);
            CHECK("captured drag outside track reaches bottom", menu_st->entries.begin == 1000 - pix->scroll_rows);
            pointer->pos = VIDEO_POS_PACK(0, 0);
            render(menu_st);
            CHECK("drag clamps to list top", menu_st->entries.begin == 0);
            pointer->flags = 0;
            pix16_pointer_up(pix, x - pix->view_x, pix->scroll_top - pix->view_y, 0,
                  MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
            CHECK("scroll release does not activate a playlist", !pix->scroll_drag
                  && pix16_stack_depth() == depth);
            render(menu_st);
            CHECK("thumb reaches the top at the first row", pix->scroll_thumb_y == pix->scroll_top);
            menu_st->driver_ctx->wheel_scroll(pix, 1);
            render(menu_st);
            CHECK("thumb leaves the top with one hidden row", menu_st->entries.begin == 1
                  && pix->scroll_thumb_y > pix->scroll_top);
            pix16_test_edge_step(menu_st, x - pix->view_x, 1);
            pix16_pointer_down(pix, x - pix->view_x, pix->scroll_top - pix->view_y, 0, NULL, NULL, 0);
            pix16_pointer_up(pix, x - pix->view_x, pix->scroll_top - pix->view_y, 0,
                  MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
            CHECK("pressing the first track pixel reveals the first row", !menu_st->entries.begin);
            render(menu_st);
            menu_st->driver_ctx->wheel_scroll(pix, (int)(999 - pix->scroll_rows));
            render(menu_st);
            CHECK("thumb leaves room for the last row", menu_st->entries.begin == 999 - pix->scroll_rows
                  && pix->scroll_thumb_y + pix->scroll_thumb_h < pix->scroll_top + pix->scroll_track);
            pix16_test_edge_step(menu_st, x - pix->view_x, -1);
            y = pix->scroll_top + pix->scroll_track - 1;
            pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
            CHECK("pressing track moves the thumb", menu_st->entries.begin == 1000 - pix->scroll_rows);
            pointer->flags = MENU_INP_PTR_FLG_RESET;
            render(menu_st);
            CHECK("thumb reaches the bottom on the last page",
                  pix->scroll_thumb_y + pix->scroll_thumb_h == pix->scroll_top + pix->scroll_track);
            CHECK("pointer reset cancels scrollbar capture", !pix->scroll_drag && !pix->press_active);
            pix16_pointer_up(pix, x - pix->view_x, y - pix->view_y, 0,
                  MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
            CHECK("cancelled drag release is swallowed", pix16_stack_depth() == depth);
            pointer->flags = 0;
            pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
            CHECK("thumb captured before closing menu", pix->scroll_drag);
            menu_st->driver_ctx->toggle(pix, false);
            CHECK("closing menu drops capture and targets", !pix->scroll_drag && !pix->press_active
                  && !pix->hit_count && pix->track_kind == PIX16_HIT_NONE);
            menu_st->driver_ctx->toggle(pix, true);
            pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
            pointer->pos = VIDEO_POS_PACK(0, 0);
            render(menu_st);
            CHECK("held drag cannot scroll reopened menu", menu_st->entries.begin == 1000 - pix->scroll_rows);
            pointer->flags = 0;
            render(menu_st);
            {
               unsigned keyboard;
               for (keyboard = 0; keyboard < 2; keyboard++)
               {
                  menu_input_ctx_line_t dialog = {0};
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  CHECK("thumb captured before overlay", pix->scroll_drag);
                  pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
                  if (keyboard)
                  {
                     dialog.label = "Name";
                     CHECK("open keyboard over list", menu_input_dialog_start(&dialog));
                  }
                  else
                     pix16_render_messagebox(pix, "Message");
                  render(menu_st);
                  CHECK("overlay stops drag before moving the list", !pix->scroll_drag
                        && !pix->press_active && menu_st->entries.begin == 1000 - pix->scroll_rows);
                  if (keyboard)
                     menu_input_dialog_end();
                  pointer->flags = 0;
                  pix->flags |= PIX16_FLAG_FORCE_REDRAW;
                  render(menu_st);
               }
            }
            {
               unsigned redraw;
               for (redraw = 0; redraw < 2; redraw++)
               {
                  pointer->type = kind ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
                  pointer->flags = MENU_INP_PTR_FLG_PRESSED;
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  CHECK("thumb captured before device switch", pix->scroll_drag);
                  pointer->type = kind ? MENU_POINTER_MOUSE : MENU_POINTER_TOUCHSCREEN;
                  pointer->flags |= MENU_INP_PTR_FLG_DRAGGED;
                  pointer->pos = VIDEO_POS_PACK(0, 0);
                  if (redraw)
                  {
                     render(menu_st);
                     CHECK("device switch cancels the held drag", !pix->scroll_drag && !pix->press_active);
                  }
                  pointer->flags = MENU_INP_PTR_FLG_DRAGGED;
                  pix16_pointer_up(pix, 0, 0, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
                  CHECK("device switch cannot move the thumb on release",
                        menu_st->entries.begin == 1000 - pix->scroll_rows && !pix->scroll_drag);
                  pointer->type = kind ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
                  pointer->flags = 0;
                  render(menu_st);
               }
            }
            /* No render between capture and the last sampled position. */
            pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
            pointer->flags = MENU_INP_PTR_FLG_DRAGGED;
            pix16_pointer_up(pix, x - pix->view_x, pix->scroll_top - pix->view_y, 0,
                  MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
            CHECK("fast thumb release reaches the first row", !menu_st->entries.begin
                  && !pix->scroll_drag && pix16_stack_depth() == depth);
            pointer->flags = 0;

            pix->hit_count = 0;
            pix16_draw_list(pix, 20, 20, 240, 160, 0, 0, false);
            hit = pix16_hit_at(pix, 256, pix->scroll_top + 1);
            CHECK("classic list track wins over the row", hit && hit->kind == PIX16_HIT_SCROLL);

            /* System Order has its own viewport over the grid. */
            pix->order_open = true;
            pix16_order_fill(pix, false);
            CHECK("large library fixture has at least 64 rows", pix->order_n >= 64);
            if (pix->order_n < 64) break;
            pix->order_n = 64;
            pix->order_sel = 0;
            before = menu_st->entries.begin;
            pix16_draw_order(pix, kind == 0);
            for (i = 0; i < pix->hit_count; i++)
               if (pix->hits[i].kind == PIX16_HIT_SCROLL) break;
            CHECK("System Order exposes its own scrollbar", i < pix->hit_count);
            if (i < pix->hit_count)
            {
               size_t selected = menu_st->selection_ptr;
               int first_y = pix->scroll_top + 6;
               int left = pix->hits[i].rect.x - 20;
               x = pix->hits[i].rect.x + pix->hits[i].rect.w / 2;
               pix->order_sel = (int)pix->scroll_rows - 1;
               pix16_order_move(pix, 1);
               pix16_draw_order(pix, kind == 0);
               CHECK("move down scrolls to follow the last visible system",
                     pix->order_begin == 1 && pix->order_row[pix->order_sel] == pix->scroll_rows - 1);
               pix16_order_move(pix, -1);
               pix->order_sel = 1;
               pix16_order_move(pix, -1);
               pix16_draw_order(pix, kind == 0);
               CHECK("move up scrolls to follow the first visible system",
                     !pix->order_begin && pix->order_row[0] == 1);
               pix16_order_move(pix, 1);
               pix->order_sel = 0;
               pix16_draw_order(pix, kind == 0);
               /* A rebuilt hit map must not turn a held press into a
                * tap on the row that moved underneath it. */
               pix16_pointer_down(pix, left - pix->view_x, first_y - pix->view_y, 0, NULL, NULL, 0);
               pix->order_begin = 2;
               pix->order_sel = 5;
               pix16_draw_order(pix, kind == 0);
               pointer->flags = MENU_INP_PTR_FLG_PRESSED;
               pointer->pos = VIDEO_POS_PACK(left - pix->view_x, first_y - pix->view_y);
               pix16_pointer_update(pix);
               CHECK("held press does not refocus a replacement row", pix->order_sel == 5);
               pointer->flags = 0;
               pix16_pointer_up(pix, left - pix->view_x, first_y - pix->view_y, 0,
                     MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
               CHECK("moved row does not receive a stale tap", pix->order_sel == 5);
               pix->order_begin = pix->order_sel = 0;
               pix16_draw_order(pix, kind == 0);
               pix->order_sel = 7;
               menu_st->driver_ctx->wheel_scroll(pix, -1);
               CHECK("wheel navigates rows at the top", !pix->order_begin && pix->order_sel == 6);
               pix->order_sel = 7;
               menu_st->driver_ctx->wheel_scroll(pix, 2);
               CHECK("wheel keeps the chosen system visible", pix->order_begin == 2 && pix->order_sel == 7);
               menu_st->driver_ctx->wheel_scroll(pix, -2);
               pix16_draw_order(pix, kind == 0);
               y = pix->scroll_thumb_y + 1;
               pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
               pix16_scroll_drag_to(pix, y + 6);
               CHECK("thumb keeps the chosen system", pix->order_begin > 0 && pix->order_sel == 7);
               pix16_scroll_drag_to(pix, y + pix->scroll_track);
               CHECK("scrolling past selection picks nearest row", (size_t)pix->order_sel == pix->order_begin);
               pix16_scroll_drag_to(pix, y);
               CHECK("reversing the thumb restores chosen system", !pix->order_begin && pix->order_sel == 7);
               pix16_pointer_up(pix, x - pix->view_x, y - pix->view_y, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
               pix16_draw_order(pix, kind == 0);
               y = first_y + 5 * PIX16_ORDER_ROW_H;
               pix16_pointer_down(pix, left - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
               pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
               pointer->pos = VIDEO_POS_PACK(left - pix->view_x,
                     y - 3 * PIX16_ORDER_ROW_H - pix->view_y);
               pix16_pointer_update(pix);
               CHECK("touch pan keeps the chosen system", !kind || pix->order_sel == 7);
               CHECK("touch pans rows while mouse drag leaves them in place",
                     pix->order_begin == (kind ? 3 : 0));
               pix16_draw_order(pix, kind == 0);
               pointer->pos = VIDEO_POS_PACK(left - pix->view_x, y - pix->view_y);
               pix16_pointer_update(pix);
               CHECK("reversing a pan restores the viewport", !pix->order_begin);
               pointer->flags = 0;
               pix16_pointer_up(pix, left - pix->view_x, y - pix->view_y, 0,
                     MENU_INPUT_GESTURE_SWIPE_UP, NULL, NULL, 0);
               CHECK("row drag release leaves the grid alone", pix->order_open
                     && !pix->scroll_drag && menu_st->selection_ptr == selected);
               pix16_draw_order(pix, kind == 0);
               pix16_pointer_down(pix, left - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
               pointer->flags = MENU_INP_PTR_FLG_DRAGGED;
               pix16_pointer_up(pix, left - pix->view_x, y - 2 * PIX16_ORDER_ROW_H - pix->view_y,
                     0, MENU_INPUT_GESTURE_SWIPE_UP, NULL, NULL, 0);
               CHECK("fast row release pans only on touch", pix->order_begin == (kind ? 2 : 0)
                     && !pix->scroll_drag && !pix->scroll_pan);
               pointer->flags = 0;
               pix16_draw_order(pix, kind == 0);
               pix16_pointer_down(pix, left - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
               pix16_populate_entries(pix, NULL, NULL, 0);
               CHECK("repopulating discards old wheel and tap targets",
                     pix->track_kind == PIX16_HIT_NONE && !pix->hit_count);
               pix->order_sel = 1;
               pix16_pointer_up(pix, left - pix->view_x, y - pix->view_y, 0,
                     MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
               CHECK("repopulating cancels even a same-index tap", pix->order_sel == 1);
               pix->order_begin = pix->order_sel = 0;
               pix16_draw_order(pix, kind == 0);
               menu_st->driver_ctx->wheel_scroll(pix, 3);
               pix16_draw_order(pix, kind == 0);
               hit = pix16_hit_at(pix, left, first_y);
               CHECK("order wheel scrolls three rows", hit && hit->value == 3);
               if (hit) pix16_pointer_focus(pix, hit);
               pix16_draw_order(pix, kind == 0);
               hit = pix16_hit_at(pix, left, first_y);
               CHECK("hover keeps the same row under the pointer", hit && hit->value == 3);
               y = pix->scroll_thumb_y + pix->scroll_thumb_h / 2;
               pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
               menu_st->driver_ctx->wheel_scroll(pix, -1);
               CHECK("wheel does not interrupt a captured drag", pix->scroll_drag && pix->order_sel == 3);
               pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
               pointer->pos = VIDEO_POS_PACK(0, pix->scroll_top + pix->scroll_track - pix->view_y);
               pix16_pointer_update(pix);
               pix16_draw_order(pix, kind == 0);
               hit = pix16_hit_at(pix, left, first_y);
               CHECK("order drag reaches final page", hit && hit->value == 64 - pix->scroll_rows);
               pointer->flags = 0;
               pix16_pointer_up(pix, left - pix->view_x, first_y - pix->view_y, 0,
                     MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
               {
                  unsigned end;
                  for (end = 0; end < 2; end++)
                  {
                     int edge = pix->scroll_top + (end ? pix->scroll_track - 1 : 0);
                     int moved = edge + (end ? -5 : 5);
                     pix16_pointer_down(pix, x - pix->view_x, edge - pix->view_y, 0, NULL, NULL, 0);
                     CHECK("track press jumps to the requested end",
                           pix->scroll_drag && pix->order_begin == (end ? 64 - pix->scroll_rows : 0));
                     pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
                     pointer->pos = VIDEO_POS_PACK(0, moved - pix->view_y);
                     pix16_pointer_update(pix);
                     pix16_draw_order(pix, kind == 0);
                     CHECK("track press follows a short drag away from the edge",
                           pix->order_begin > 0 && pix->order_begin < 64 - pix->scroll_rows);
                     pointer->flags = 0;
                     pix16_pointer_up(pix, x - pix->view_x, moved - pix->view_y, 0,
                           MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
                  }
               }
               menu_st->driver_ctx->wheel_scroll(pix, -100);
               pix16_draw_order(pix, kind == 0);
               hit = pix16_hit_at(pix, left, first_y);
               CHECK("order wheel clamps at first row", hit && hit->value == 0 && !pix->order_sel);
               CHECK("order release leaves grid and dialog intact", pix->order_open
                     && !pix->scroll_drag && menu_st->entries.begin == before
                     && menu_st->selection_ptr == selected);
               for (i = 0; i < pix->hit_count; i++)
                  if (pix->hits[i].kind == PIX16_HIT_ACTION &&
                        pix->hits[i].value == MENU_ACTION_INFO) break;
               CHECK("order Actions has a pointer target", i < pix->hit_count);
               pix->mg_open = true;
               pix16_mg_apply(pix, PIX16_MG_ICON);
               pix->mg_icons = (struct pix16_icon_list*)calloc(1, sizeof(*pix->mg_icons));
               CHECK("icon list allocated", pix->mg_icons != NULL);
               if (pix->mg_icons)
               {
                  static const char long_icon[] =
                        "ZZZ Maker - Z long system name with several variants and a dotted suffix.V2.PNG";
                  char file[48];
                  size_t total = ARRAY_SIZE(pix16_dot_programs) + 1202;
                  pix16_icon_append(pix->mg_icons, "INPUT_button - A.png");
                  pix16_icon_append(pix->mg_icons, "Maker - System.txt");
                  for (i = 0; i < 1201; i++)
                  {
                     snprintf(file, sizeof(file), "Maker - Model%04u.png", (unsigned)i);
                     if (!pix16_icon_append(pix->mg_icons, file))
                        break;
                  }
                  pix16_icon_append(pix->mg_icons, long_icon);
                  CHECK("icon index built", pix16_icon_index(pix->mg_icons));
                  CHECK("icon list filters non-system files and exceeds 1200 rows",
                        pix16_mg_pick_count(pix) == total);
                  menu_st->driver_ctx->wheel_scroll(pix, 2000);
                  pix16_draw_order(pix, kind == 0);
                  CHECK("icon picker wheel reaches the final row", pix->mg_sel == (int)total - 1
                        && pix->mg_begin + pix->scroll_rows == total);
                  CHECK("icon name retains dotted suffix beyond byte 63",
                        strlen(pix16_mg_pick_text(pix, total - 1)) == sizeof(long_icon) - 5
                        && !strncmp(pix16_mg_pick_text(pix, total - 1), long_icon, sizeof(long_icon) - 5));
                  for (i = 0; i < pix->hit_count; i++)
                     if (pix->hits[i].kind == PIX16_HIT_SCROLL) break;
                  CHECK("icon picker has a scrollbar", i < pix->hit_count);
                  if (i < pix->hit_count)
                  {
                     x = pix->hits[i].rect.x + 5 - pix->view_x;
                     y = pix->scroll_thumb_y + 1 - pix->view_y;
                     pix16_pointer_down(pix, x, y, 0, NULL, NULL, 0);
                     pointer->flags = MENU_INP_PTR_FLG_DRAGGED;
                     pix16_pointer_up(pix, x, 0, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
                     pointer->flags = 0;
                     CHECK("icon picker drag reaches the first page", !pix->mg_begin && pix->mg_pick);
                  }
               }
               pix16_mg_input(pix, MENU_ACTION_CANCEL);
               pix16_mg_apply(pix, PIX16_MG_MERGE);
               CHECK("cancelled icons do not replace merge targets", pix->mg_pick
                     && !pix->mg_icon && !pix->mg_icons && pix16_mg_pick_count(pix) == 63);
               pix16_draw_order(pix, kind == 0);
               for (i = 0; i < pix->hit_count; i++)
                  if (pix->hits[i].kind == PIX16_HIT_SCROLL) break;
               CHECK("merge picker exposes a scrollbar", i < pix->hit_count);
               if (i < pix->hit_count)
               {
                  x = pix->hits[i].rect.x + 5;
                  first_y = pix->scroll_top + 6;
                  menu_st->driver_ctx->wheel_scroll(pix, 4);
                  pix16_draw_order(pix, kind == 0);
                  hit = pix16_hit_at(pix, x - 20, first_y);
                  CHECK("picker wheel keeps order selection", hit && hit->value == 4
                        && pix->mg_sel == 4 && !pix->order_sel);
                  y = pix->scroll_top + pix->scroll_track - 1;
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  pix16_draw_order(pix, kind == 0);
                  hit = pix16_hit_at(pix, x - 20, first_y);
                  CHECK("merge track reaches last page", hit && hit->value == 63 - pix->scroll_rows);
                  pix16_pointer_up(pix, x - pix->view_x, y - pix->view_y, 0,
                        MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
                  CHECK("merge track release preserves both windows", pix->mg_pick
                        && pix->order_open && !pix->order_sel && menu_st->selection_ptr == selected);
               }
               pix16_pointer_down(pix, x - 20 - pix->view_x, first_y - pix->view_y, 0, NULL, NULL, 0);
               CHECK("picker Back starts with a held row", pix->press_active
                     && pix->press_kind == PIX16_HIT_MANAGE);
               pix16_mg_input(pix, MENU_ACTION_CANCEL);
               CHECK("picker Back discards old rows before redraw",
                     !pix->press_active && !pix->hit_count && pix->track_kind == PIX16_HIT_NONE);
               pix16_pointer_up(pix, x - 20 - pix->view_x, first_y - pix->view_y, 0,
                     MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
               pix16_draw_order(pix, kind == 0);
               menu_st->driver_ctx->wheel_scroll(pix, 2);
               CHECK("Actions wheel moves only the action selection",
                     pix->mg_sel == 2 && !pix->order_sel && menu_st->selection_ptr == selected);
               {
                  int acts[8];
                  size_t count = pix16_mg_rows(pix, acts);
                  menu_st->driver_ctx->wheel_scroll(pix, 10);
                  CHECK("Actions wheel stops at Back", (size_t)pix->mg_sel + 1 == count
                        && acts[count - 1] == PIX16_MG_BACK);
               }
               menu_st->driver_ctx->wheel_scroll(pix, -10);
               CHECK("Actions wheel stops at the first action", !pix->mg_sel && pix->mg_open);
               pix16_draw_order(pix, kind == 0);
               pix16_mg_input(pix, MENU_ACTION_CANCEL);
               CHECK("Actions Back clears its targets", !pix->mg_open && !pix->hit_count);
            }
            pix->order_open = false;
            pix->order_n = 0;
            pix->order_sel = 0;
            /* The file count is visible at the end but cannot be chosen. */
            {
               size_t selected = menu_st->selection_ptr;
               pix16_wiz_t *w = &pix->wiz;
               w->open = true;
               w->step = PIX16_WIZ_BROWSE;
               w->top = w->sel = 0;
               w->walk_start = w->row_text_size.count;
               w->walk_count = w->walk_files = 0;
               w->browse_for = PIX16_BROWSE_GAME;
               CHECK("wizard buffers pending paths",
                     pix16_wiz_walk_emit(w, "/games/z.bin", RARCH_PLAIN_FILE)
                     && pix16_wiz_walk_emit(w, "/games/Arcade", RARCH_DIRECTORY)
                     && pix16_wiz_walk_emit(w, "/games/a.bin", RARCH_PLAIN_FILE)
                     && !w->rows_size.count);
               CHECK("wizard publishes directories first with their full paths",
                     pix16_wiz_walk_publish(w) && w->rows_size.count == 3
                     && string_is_equal(w->row_text + w->rows[0].label, "Arcade/")
                     && string_is_equal(w->row_text + w->rows[1].value, "/games/a.bin")
                     && string_is_equal(w->row_text + w->rows[2].label, "z.bin"));
               w->rows_size.count = 0;
               w->row_text_size.count = 0;
               for (i = 0; i < 40; i++)
                  pix16_wiz_row(pix, "folder/", PIX16_WR_DIR, "folder");
               pix16_wiz_row(pix, "3 files", PIX16_WR_INFO, NULL);
               pix16_draw_wizard(pix, false);
               for (i = 0; i < pix->hit_count; i++)
                  if (pix->hits[i].kind == PIX16_HIT_SCROLL) break;
               CHECK("wizard has a scrollbar", i < pix->hit_count);
               if (i < pix->hit_count)
               {
                  x = pix->hits[i].rect.x + 5;
                  menu_st->driver_ctx->wheel_scroll(pix, 3);
                  pix16_draw_wizard(pix, false);
                  CHECK("wizard wheel shifts visible rows", w->sel == 3 && w->top == 3);
                  y = pix->scroll_thumb_y + 1;
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
                  pointer->pos = VIDEO_POS_PACK(0, pix->scroll_top + pix->scroll_track - pix->view_y);
                  pix16_pointer_update(pix);
                  pix16_draw_wizard(pix, false);
                  CHECK("wizard drag reaches last page", w->top == 41 - PIX16_WIZ_ROWS);
                  pointer->flags = 0;
                  pix16_pointer_up(pix, x - 20 - pix->view_x, pix->scroll_top - pix->view_y, 0,
                        MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
                  CHECK("wizard release leaves folder and grid alone", !w->walk && !pix->scroll_drag
                        && menu_st->selection_ptr == selected && pix16_stack_depth() == depth);
                  menu_st->driver_ctx->wheel_scroll(pix, 100);
                  CHECK("wizard skips file count", w->sel == 39);
                  menu_st->driver_ctx->wheel_scroll(pix, -100);
                  CHECK("wizard wheel reaches top", !w->top && !w->sel);
                  pix16_draw_wizard(pix, false);
                  y = pix->scroll_thumb_y + 1;
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  CHECK("wizard captures the thumb", pix->scroll_drag);
                  pix16_wiz_row(pix, "new folder/", PIX16_WR_DIR, "new folder");
                  pix16_draw_wizard(pix, false);
                  pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
                  pointer->pos = VIDEO_POS_PACK(0, pix->scroll_top + pix->scroll_track - pix->view_y);
                  pix16_pointer_update(pix);
                  CHECK("resized wizard cancels the previous drag",
                        !w->top && !w->sel && !pix->scroll_drag && !pix->press_active);
                  pointer->flags = MENU_INP_PTR_FLG_DRAGGED;
                  pix16_pointer_up(pix, x - pix->view_x, pix->scroll_top + pix->scroll_track - pix->view_y,
                        0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
                  CHECK("resized wizard ignores the old release", !w->top && !w->sel && !w->walk);
                  pointer->flags = 0;
                  pix16_draw_wizard(pix, false);
                  y = pix->scroll_thumb_y + 1;
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  CHECK("resized wizard accepts a fresh drag", pix->scroll_drag);
                  pix16_clear_hits(pix);
                  pointer->flags = MENU_INP_PTR_FLG_DRAGGED;
                  pix16_pointer_up(pix, x - pix->view_x, pix->scroll_top + pix->scroll_track - pix->view_y,
                        0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
                  CHECK("removed wizard track ignores fast release", !w->top && !w->sel && !pix->scroll_drag);
                  pointer->flags = 0;
                  pix16_draw_wizard(pix, false);
                  pix16_pointer_down(pix, x - pix->view_x, y - pix->view_y, 0, NULL, NULL, 0);
                  pix16_wiz_close(pix);
                  CHECK("closing wizard cancels capture", !pix->scroll_drag && pix->scroll_swallow);
                  pix16_pointer_up(pix, x - pix->view_x, y - pix->view_y, 0,
                        MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
               }
               pix16_wiz_close(pix);
            }
            /* More collections than the former 256-row copy could hold.
             * Use alternating hosts to exercise filtered grouped rows. */
            {
               static size_t indices[600], hosts[600];
               static pix16_t picker;
               size_t selected = menu_st->selection_ptr;
               for (i = 0; i < 600; i++)
               {
                  indices[i] = i + 2;
                  hosts[i] = i % 2;
               }
               picker = *pix;
               picker.arcade_idx = indices;
               picker.arcade_count = 301;
               picker.sub_idx = indices;
               picker.sub_host = hosts;
               picker.sub_count = 600;
               pix16_picker_open(&picker, false, kind ? 0 : PIX16_TOP_NONE, kind ? 600 : 302);
               CHECK("group restores the selected playlist", picker.arcade_sel == 300);
               pix16_draw_arcade_picker(&picker, false);
               for (i = 0; i < picker.hit_count; i++)
                  if (picker.hits[i].kind == PIX16_HIT_ARCADE && picker.hits[i].value == 300) break;
               CHECK("group picker restores row 301", i < picker.hit_count);
               for (i = 0; i < picker.hit_count; i++)
                  if (picker.hits[i].kind == PIX16_HIT_SCROLL) break;
               CHECK("group picker exposes its own track", i < picker.hit_count);
               if (i < picker.hit_count)
               {
                  int top = picker.scroll_top + 5;
                  x = picker.hits[i].rect.x + 5;
                  menu_st->driver_ctx->wheel_scroll(&picker, -3);
                  pix16_draw_arcade_picker(&picker, false);
                  hit = pix16_hit_at(&picker, x - 20, top);
                  CHECK("group wheel scrolls independently", hit && hit->value == 289
                        && picker.arcade_sel == 297);
                  if (hit) pix16_pointer_focus(&picker, hit);
                  pix16_draw_arcade_picker(&picker, false);
                  hit = pix16_hit_at(&picker, x - 20, top);
                  CHECK("group hover is stable", hit && hit->value == 289);
                  y = picker.scroll_thumb_y + 1;
                  pix16_pointer_down(&picker, x - picker.view_x, y - picker.view_y, 0, NULL, NULL, 0);
                  pointer->flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
                  pointer->pos = VIDEO_POS_PACK(0, 0);
                  pix16_pointer_update(&picker);
                  pointer->flags = 0;
                  pix16_pointer_up(&picker, x - 20 - picker.view_x, top - picker.view_y, 0,
                        MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
                  CHECK("group drag reaches top without opening a collection",
                        picker.arcade_open && !picker.scroll_drag && !picker.arcade_sel
                        && menu_st->selection_ptr == selected && pix16_stack_depth() == depth);
               }
               picker.pce_cart = 0;
               picker.pce_cd = 1;
               pix16_picker_open(&picker, true, PIX16_TOP_NONE, 600);
               i = pix16_picker_seek(&picker, picker.arcade_sel);
               CHECK("grouped PC Engine retains cartridge and CD before members",
                     picker.arcade_sel == 301 && pix16_picker_next(&picker, &i) == 600);
            }
         }
      }
      menu_entries_clear(list);
      CHECK("playlist row has real menu callbacks", menu_entries_append(list,
            playlist, "", MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY,
            FILE_TYPE_PLAYLIST_COLLECTION, 0, 0, NULL));
      menu_st->selection_ptr = 0;
      menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      for (i = 0; i < 300; i++) render(menu_st);
      for (i = 0; i < pix->hit_count; i++)
         if (pix->hits[i].kind == PIX16_HIT_ENTRY && pix->hits[i].value == 0) break;
      CHECK("playlist row is clickable", i < pix->hit_count);
      if (i < pix->hit_count)
      {
         size_t depth = pix16_stack_depth();
         hit = &pix->hits[i];
         x = hit->rect.x + hit->rect.w / 2;
         y = hit->rect.y + hit->rect.h / 2;
         pix16_pointer_up(pix, x - pix->view_x, y - pix->view_y, 0,
               MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK("playlist click opens its list", pix16_stack_depth() > depth);
      }
      remove(playlist);
   }
   pointer->type = MENU_POINTER_DISABLED;
   pix16_pointer_update(pix);
   CHECK("disabled mouse has no free cursor", !pix->mouse_cursor);
}
