/* Real file-list navigation while the fullscreen viewer owns transport. */
#define MIXED_CHECK(message, cond) do { bool passed = (cond) != 0; \
   printf("%s: %s\n", passed ? "ok" : "FAIL", message); \
   if (!passed) ok = false; } while (0)
static bool media_mixed_navigation_check(struct menu_state *menu_st,
      const char *movie, menu_media_controls_t *media,
      bool (*showing)(void *), bool (*picture_ready)(void *),
      const char *(*path)(void *), void (*draw)(struct menu_state *))
{
   static const unsigned char png[] = {
      137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,
      0,0,0,32,0,0,0,32,8,2,0,0,0,252,24,237,
      163,0,0,0,9,112,72,89,115,0,0,0,1,0,0,0,
      1,0,79,37,196,214,0,0,0,42,73,68,65,84,120,156,
      237,205,49,13,0,0,12,195,176,242,199,49,156,211,72,172,
      159,165,220,113,118,82,173,123,7,0,0,0,0,0,0,0,
      0,0,143,29,214,98,136,91,191,101,123,31,0,0,0,0,
      73,69,78,68,174,66,96,130,
   };
   static char directory[DIR_MAX_LENGTH], image[PATH_MAX_LENGTH];
   menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   FILE *file;
   bool ok = true;
   unsigned mode, direction;
   fill_pathname_basedir(directory, movie, sizeof(directory));
   fill_pathname_join_special(image, directory, "mixed-navigation.png", sizeof(image));
   file = fopen(image, "wb");
   MIXED_CHECK("mixed image fixture opens", file != NULL);
   if (!file) return false;
   MIXED_CHECK("mixed image fixture writes", fwrite(png, 1, sizeof(png), file) == sizeof(png));
   fclose(file);
   MIXED_CHECK("mixed image entry installed", menu_rows_append(list,
         "mixed-navigation.png", "", FILE_TYPE_IMAGEVIEWER, 0, 0));
   if (menu_st->driver_ctx->list_insert)
      menu_st->driver_ctx->list_insert(menu_st->userdata, list,
            "mixed-navigation.png", directory, "", 1, FILE_TYPE_IMAGEVIEWER);
   /* The harness installed this list directly; do not rebuild it as a
    * directory scan on the first real input iteration. */
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   for (mode = 0; mode < 2; mode++)
      for (direction = 0; direction < 2; direction++)
      {
         int tick;
         bool picture = direction == 0, arrived = false;
         if (mode)
         {
            menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
            menu_st->input_pointer_hw_state.flags = picture
               ? MENU_INP_PTR_FLG_PRESS_DOWN : MENU_INP_PTR_FLG_PRESS_UP;
            media_history_pump(menu_st, draw, MENU_ACTION_NOOP, 1);
            menu_st->input_pointer_hw_state.flags = 0;
            menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
         }
         else
         {
            menu_st->scroll.steps = 7;
            media_history_pump(menu_st, draw,
                  picture ? MENU_ACTION_DOWN : MENU_ACTION_UP, 1);
            menu_st->scroll.steps = 0;
         }
         MIXED_CHECK("navigation moves exactly one entry",
               menu_st->selection_ptr == (picture ? 1 : 0));
         for (tick = 0; tick < 2000; tick++)
         {
            media_history_pump(menu_st, draw, MENU_ACTION_NOOP, 1);
            if (showing(menu_st->userdata)
                  && (picture ? picture_ready(menu_st->userdata)
                     && string_is_equal(path(menu_st->userdata), image)
                     : media->controls.target.user
                     && !media->controls.target.image))
            { arrived = true; break; }
            retro_sleep(1);
         }
         if (!arrived)
            printf("mixed navigation: shown=%d ready=%d path=%s target=%d image=%d\n",
                  showing(menu_st->userdata), picture_ready(menu_st->userdata),
                  path(menu_st->userdata), media->controls.target.user != NULL,
                  media->controls.target.image);
         MIXED_CHECK(mode ? "mouse wheel traverses movie and picture"
               : "held directions traverse movie and picture", arrived);
      }
   remove(image);
   return ok;
}

static bool media_startup_wheel_check(struct menu_state *menu_st,
      bool (*showing)(void *), const char *(*path)(void *),
      void (*draw)(struct menu_state *))
{
   bool ok = true;
   unsigned direction;
   size_t initial = menu_st->selection_ptr;
   for (direction = 0; direction < 3; direction++)
   {
      int tick;
      bool arrived = false;
      const char *name;
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      size_t expected = initial + 1 - direction;
      if (expected >= list->size) return false;
      name = list->list[expected].path;
      menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
      menu_st->input_pointer_hw_state.pos = VIDEO_POS_PACK(480, 360);
      menu_st->input_state.pointer.pos = menu_st->input_pointer_hw_state.pos;
      menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_ACTIVE;
      menu_st->input_pointer_hw_state.flags = MENU_INP_PTR_FLG_ACTIVE | (direction
         ? MENU_INP_PTR_FLG_PRESS_UP : MENU_INP_PTR_FLG_PRESS_DOWN);
      media_history_pump(menu_st, draw, MENU_ACTION_NOOP, 1);
      menu_st->input_pointer_hw_state.flags = 0;
      menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
      for (tick = 0; tick < 2000; tick++)
      {
         media_history_pump(menu_st, draw, MENU_ACTION_NOOP, 1);
         if (showing(menu_st->userdata) && menu_st->selection_ptr == expected
               && string_is_equal(path_basename(path(menu_st->userdata)), name))
         { arrived = true; break; }
         retro_sleep(1);
      }
      if (!arrived)
         printf("startup wheel: initial=%lu expected=%lu actual=%lu name=%s path=%s shown=%d\n",
            (unsigned long)initial, (unsigned long)expected,
            (unsigned long)menu_st->selection_ptr, name, path(menu_st->userdata),
            showing(menu_st->userdata));
      if (arrived) printf("startup wheel selected: %s\n", name);
      MIXED_CHECK("image startup wheel selects and displays adjacent file", arrived);
   }
   /* The fixture opens 02.png between 01.png and 03.png. Home must
    * skip the parent directory even after End moved to the last row. */
   for (direction = 0; direction < 3; direction++)
   {
      unsigned tick;
      size_t expected = direction ? initial - 1 : initial + 1;
      const char *name = direction ? "01.png" : "03.png";
      media_history_pump(menu_st, draw, direction
            ? MENU_ACTION_SCROLL_HOME : MENU_ACTION_SCROLL_END, 1);
      for (tick = 0; tick < 300; tick++)
      {
         media_history_pump(menu_st, draw, MENU_ACTION_NOOP, 1);
         if (showing(menu_st->userdata) && menu_st->selection_ptr == expected
               && string_is_equal(path_basename(path(menu_st->userdata)), name))
            break;
         retro_sleep(1);
      }
      MIXED_CHECK("End, Home and repeated Home stay on images", tick < 300);
   }
   return ok;
}

#undef MIXED_CHECK
