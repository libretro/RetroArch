#if defined(HAVE_OZONE) && defined(HAVE_GFX_WIDGETS)
#define OZONE_VIEW_MODES 4
#else
#define OZONE_VIEW_MODES 3
#endif

/* Video Views uses the actual menu indices for focus, narration and
 * submenu callbacks. Drawing and pointer input share the same cells. */
typedef struct ozone_views_cell
{
   int x, y, w, h, first, columns;
} ozone_views_cell_t;

static bool ozone_views_open(const ozone_handle_t *ozone)
{
   const char *label = NULL;
   if (ozone->depth < 2 || !menu_state_get_ptr()->entries.list)
      return false;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   return string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST_STR);
}

static bool ozone_views_has_player(const menu_rows_t *rows)
{
   return rows && rows->size && string_is_equal(rows->list[rows->size - 1].label,
         MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR);
}

static ozone_views_cell_t ozone_views_cell(const ozone_handle_t *ozone,
      unsigned dims, int count, int i)
{
   ozone_views_cell_t c;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int top = ozone->dimensions.header_height;
   int body = MAX(1, h - top - (int)ozone->dimensions.footer_height);
   int gap = MAX(2, MIN(w, body) / 42);
   bool player = ozone_views_has_player(MENU_LIST_GET_SELECTION(
         menu_state_get_ptr()->entries.list, 0));
   int cards = player ? count - 1 : count;
   int cols = w < h ? 2 : MAX(1, cards - OZONE_VIEW_MODES);
   int rows = MAX(1, (cards - OZONE_VIEW_MODES + cols - 1) / cols);
   int strip = player ? body / 6 : 0;
   int bottom = top + body - MAX(body / 7, gap * 3) - strip;
   int split = top + (bottom - top) * (w < h ? 35 : 59) / 100;
   int row = i < OZONE_VIEW_MODES ? 0 : (i - OZONE_VIEW_MODES) / cols;
   int pitch;
   if (player && i == cards)
   {
      c.first = i;
      c.columns = 1;
      c.x = 2 * gap;
      c.y = bottom + gap;
      c.w = MAX(1, w - 4 * gap);
      c.h = MAX(1, strip - 2 * gap);
      return c;
   }
   c.first = i < OZONE_VIEW_MODES ? 0 : OZONE_VIEW_MODES + row * cols;
   c.columns = MIN(i < OZONE_VIEW_MODES ? OZONE_VIEW_MODES : cols, cards - c.first);
   pitch = (w - gap * 2) / MAX(1, c.columns);
   c.x = gap * 2 + (i - c.first) * pitch;
   c.y = (i < OZONE_VIEW_MODES ? top : split + row * ((bottom - split) / rows)) + gap;
   c.w = MAX(1, pitch - 2 * gap);
   c.h = MAX(1, (i < OZONE_VIEW_MODES ? split - top : (bottom - split) / rows) - 2 * gap);
   return c;
}

static int ozone_views_hit(ozone_handle_t *ozone, int x, int y)
{
   int count = (int)MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0)->size;
   int i;
   for (i = 0; i < count; i++)
   {
      ozone_views_cell_t c = ozone_views_cell(ozone, ozone->last_dims, count, i);
      if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h)
         return i;
   }
   return -1;
}

static unsigned ozone_views_mode(const settings_t *settings)
{
#if OZONE_VIEW_MODES == 4
   if (settings->bools.media_player_split_game)
      return 3;
#endif
   return settings->bools.media_player_beside_menu ? 1 :
      settings->bools.media_player_split_queue ? 2 : 0;
}

#if OZONE_VIEW_MODES == 4
/* Keep edits local to the preview until confirmed. */
static bool ozone_views_edit_action(ozone_handle_t *ozone, enum menu_action action)
{
   settings_t *settings = config_get_ptr();
   bool split = ozone->views_edit.mode == 3;
   if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_RESUME)
   {
      ozone->views_edit.mode = 0;
      return action == MENU_ACTION_CANCEL;
   }
   if (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT)
   {
      if (split)
      {
         settings->uints.media_player_game_share = ozone->views_edit.share;
         settings->bools.media_player_swap_panes = ozone->views_edit.swap;
      }
      else
      {
         settings->uints.media_player_pip_corner = ozone->views_edit.corner;
         settings->uints.media_player_pip_divisor = ozone->views_edit.divisor;
      }
      settings->flags |= SETTINGS_FLG_MODIFIED;
      ozone->views_edit.mode = 0;
   }
   else if (split)
   {
      bool wide = VIDEO_SCALE_W(ozone->last_dims) >= VIDEO_SCALE_H(ozone->last_dims);
      int step = action == (wide ? MENU_ACTION_LEFT : MENU_ACTION_UP) ? -10
            : action == (wide ? MENU_ACTION_RIGHT : MENU_ACTION_DOWN) ? 10 : 0;
      int share = (int)ozone->views_edit.share;
      if (action == MENU_ACTION_SEARCH)
         ozone->views_edit.swap = !ozone->views_edit.swap;
      share += ozone->views_edit.swap ? -step : step;
      ozone->views_edit.share = MAX(30, MIN(70, share));
   }
   else
   {
      unsigned corner = ozone->views_edit.corner;
      bool left = corner == 1 || corner == 2;
      bool top = corner >= 2;
      if (action == MENU_ACTION_SEARCH)
         ozone->views_edit.divisor = ozone->views_edit.divisor == 2
               ? 4 : ozone->views_edit.divisor - 1;
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         left = action == MENU_ACTION_LEFT;
      if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
         top = action == MENU_ACTION_UP;
      ozone->views_edit.corner = top ? (left ? 2 : 3) : (left ? 1 : 0);
   }
   return true;
}
#endif

static bool ozone_views_action(ozone_handle_t *ozone, enum menu_action action)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   int count = (int)rows->size;
   int i = (int)st->selection_ptr;
   ozone_views_cell_t c;
   if (i < 0 || i >= count)
      return false;
#if OZONE_VIEW_MODES == 4
   if (action == MENU_ACTION_SEARCH && (i == 1 || i == 3))
   {
      const settings_t *settings = config_get_ptr();
      if (ozone_views_mode(settings) == (unsigned)i)
      {
         ozone->views_edit.share = ozone_game_share(settings);
         ozone->views_edit.swap = settings->bools.media_player_swap_panes;
         ozone->views_edit.corner = ozone_pip_corner(settings);
         ozone->views_edit.divisor = ozone_pip_divisor(settings);
         ozone->views_edit.mode = i;
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         ozone->net_press = 0;
      }
      return true;
   }
#endif
   if (i == count - 1 && ozone_views_has_player(rows)
         && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT))
   {
      if (!ozone->player.active)
         return false; /* Use the normal Load Content callback. */
      ozone->player.focus = 1;
      return true;
   }
#if OZONE_VIEW_MODES == 4
   if ((action == MENU_ACTION_OK || action == MENU_ACTION_SELECT) && i == OZONE_VIEW_MODES + 1)
   {
      settings_t *settings = config_get_ptr();
      unsigned divisor = ozone_pip_divisor(settings);
      settings->uints.media_player_pip_divisor = divisor == 2 ? 4 : divisor - 1;
      settings->flags |= SETTINGS_FLG_MODIFIED;
      return true;
   }
   if ((action == MENU_ACTION_OK || action == MENU_ACTION_SELECT) && i == OZONE_VIEW_MODES)
   {
      settings_t *settings = config_get_ptr();
      settings->bools.media_player_swap_panes = !settings->bools.media_player_swap_panes;
      settings->flags |= SETTINGS_FLG_MODIFIED;
      return true;
   }
#endif
   if ((action == MENU_ACTION_OK || action == MENU_ACTION_SELECT) && i < OZONE_VIEW_MODES)
   {
      settings_t *settings = config_get_ptr();
#if OZONE_VIEW_MODES == 4
      if (i == 1 && ozone_views_mode(settings) == 1)
         settings->uints.media_player_pip_corner = (ozone_pip_corner(settings) + 1) % 4;
#endif
      if (i == 3 && ozone_views_mode(settings) == 3)
      {
         unsigned share = ozone_game_share(settings);
         settings->uints.media_player_game_share = share >= 70 ? 30 : share + 10;
      }
      settings->bools.media_player_beside_menu = i == 1 || i == 3;
      settings->bools.media_player_split_game = i == 3;
      settings->bools.media_player_split_queue = i == 2;
      settings->flags |= SETTINGS_FLG_MODIFIED;
      return true;
   }
   c = ozone_views_cell(ozone, ozone->last_dims, count, i);
   switch (action)
   {
      case MENU_ACTION_LEFT:
         if (i > c.first) i--;
         break;
      case MENU_ACTION_RIGHT:
         if (i + 1 < c.first + c.columns) i++;
         break;
      case MENU_ACTION_UP:
      case MENU_ACTION_DOWN:
      case MENU_ACTION_SCROLL_UP:
      case MENU_ACTION_SCROLL_DOWN:
         {
            int target = action == MENU_ACTION_UP || action == MENU_ACTION_SCROLL_UP
                  ? c.first - 1 : c.first + c.columns;
            if (target >= 0 && target < count)
            {
               ozone_views_cell_t other = ozone_views_cell(ozone,
                     ozone->last_dims, count, target);
               /* Keep the original horizontal center across narrower
                * rows, including the full-width playback strip. */
               if (!ozone->views_columns || ozone->views_focus != i)
               {
                  ozone->views_column  = (i - c.first) * 2 + 1;
                  ozone->views_columns = 2 * c.columns;
               }
               i = other.first + ozone->views_column * other.columns / ozone->views_columns;
               ozone->views_focus = i;
            }
         }
         break;
      case MENU_ACTION_SEARCH:
      case MENU_ACTION_SCAN:
         return true;
      default:
         return false;
   }
   if ((action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         && i != (int)st->selection_ptr)
      ozone->views_columns = 0;
   ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
   ozone_net_focus(ozone, i);
   return true;
}

/* Reuse the current frame only. Neither preview owns a texture or
 * advances playback. The enclosing card resumes blending afterwards. */
static void ozone_views_preview(gfx_display_t *disp, void *userdata,
      unsigned dims, bool game, int x, int y, int w, int h)
{
   unsigned box = VIDEO_SCALE_PACK(w, h);
   if (game)
   {
      gfx_display_blend_end(disp->dispctx, userdata);
      gfx_thumbnail_draw_game_preview(dims, x, y, box);
      gfx_display_blend_begin(disp->dispctx, userdata);
   }
   else
      gfx_thumbnail_draw(userdata, dims, &ozone_side_media, x, y, box,
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
}

static void ozone_views_draw(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix, bool running)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   const settings_t *settings = config_get_ptr();
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int body = h - ozone->dimensions.header_height - ozone->dimensions.footer_height;
   int line = MAX(1, ozone->fonts.entries_label.line_height);
   int gap = MAX(2, MIN(w, body) / 42);
   int border = MAX(1, gap / 4);
   int count = (int)rows->size, i;
   enum msg_hash_enums hint = MSG_UNKNOWN;
   float base[16], accent[16];
   unsigned mode = ozone_views_mode(settings);
   unsigned share = ozone_game_share(settings);
   bool swap = settings->bools.media_player_swap_panes;
#if OZONE_VIEW_MODES == 4
   unsigned editing = ozone->views_edit.mode;
   unsigned pip = editing == 1 ? OZONE_PIP_FIRST + 4 * (ozone->views_edit.divisor - 2)
         + ozone->views_edit.corner : ozone_pip_layout(settings);
   if (editing == 3)
   {
      share = ozone->views_edit.share;
      swap = ozone->views_edit.swap;
   }
#endif

   memcpy(base, ozone->theme->selection, sizeof(base));
   memcpy(accent, ozone->theme_dynamic.cursor_border, sizeof(accent));
   gfx_display_set_alpha(base, 1.0f);
   gfx_display_set_alpha(accent, 1.0f);
   for (i = 0; i < count; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)rows->list[i].actiondata;
      enum msg_hash_enums id = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
      enum msg_hash_enums help = MSG_UNKNOWN;
      enum ozone_home_id glyph = OZ_HOME_VIDEO_VIEWS;
      ozone_views_cell_t c = ozone_views_cell(ozone, dims, count, i);
      bool focus = (size_t)i == st->selection_ptr;
      bool checked = (unsigned)i == mode;
      int cx = c.x + c.w / 2;
      int label_y = c.y + c.h - MAX(line, c.h / 6);
      int size = MIN(c.w * 4 / 5, label_y - c.y - line / 2);
      const char *label = rows->list[i].path;
      float tint[16];
      char value[128];
      uint32_t color = 0x4DA8FF;
      bool player = i == count - 1 && ozone_views_has_player(rows);
      const ozone_player_view_t *view = &ozone->player.pages[gfx_media_read_slot(&ozone->player.slots)];
      bool preview = focus && size >= 32 && !view->focus && !ozone->more_open;
      bool game_frame = preview && running && disp->game_preview;
      bool media_frame = preview && view->active
            && retro_atomic_load_acquire_int(&ozone_side_media.status) == GFX_THUMBNAIL_STATUS_AVAILABLE
            && ozone_side_media.texture && ozone_side_media.alpha > 0.0f;
      if (player)
      {
         glyph = view->active && view->queue.picture ? OZ_VIEW_IMAGE
               : view->active ? (view->ready && view->state.paused
               ? OZ_VIEW_PAUSE : OZ_HOME_RESUME) : OZ_HOME_LOAD;
         color = ozone_home_style[glyph].color;
         label = view->active && view->title[0] ? view->title
               : msg_hash_to_str(view->active ? MSG_OZONE_VIEW_PLAYBACK
                  : MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_LIST);
         help = view->active ? MSG_OZONE_VIEW_PLAYBACK_HELP : MSG_OZONE_VIEW_BROWSE_HELP;
      }
      else if (i < OZONE_VIEW_MODES)
      {
         glyph = i == 0 ? OZ_VIEW_FULL : i == 1 ? OZ_VIEW_MENU :
               i == 2 ? OZ_VIEW_QUEUE : OZ_VIEW_GAME;
         color = ozone_home_style[glyph].color;
         label = msg_hash_to_str(ozone_home_style[glyph].label);
         help = i == 0 ? MSG_OZONE_VIEW_FULL_HELP : i == 1
               ? MSG_OZONE_VIEW_MENU_HELP : i == 2 ? MSG_OZONE_VIEW_QUEUE_HELP
               : MENU_ENUM_SUBLABEL_MEDIA_PLAYER_SPLIT_GAME;
#if OZONE_VIEW_MODES == 4
         if (glyph == OZ_VIEW_MENU && checked)
            help = editing ? MSG_OZONE_VIEW_EDIT_PIP : MSG_OZONE_VIEW_PIP_HINT;
#endif
         if (glyph == OZ_VIEW_GAME)
         {
            snprintf(value, sizeof(value), "%s  %u/%u", label, share, 100 - share);
            label = value;
#if OZONE_VIEW_MODES == 4
            if (checked)
               help = editing ? MSG_OZONE_VIEW_EDIT_SPLIT : MSG_OZONE_VIEW_SPLIT_HINT;
#endif
         }
      }
      else switch (id)
      {
#if OZONE_VIEW_MODES == 4
         case MENU_ENUM_LABEL_MEDIA_PLAYER_PIP_DIVISOR:
            color = 0x28C8A1;
            help = MENU_ENUM_SUBLABEL_MEDIA_PLAYER_PIP_DIVISOR;
            snprintf(value, sizeof(value), "%s  1/%u",
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_PIP_DIVISOR),
                  editing == 1 ? ozone->views_edit.divisor : ozone_pip_divisor(settings));
            label = value;
            break;
#endif
         case MENU_ENUM_LABEL_MEDIA_PLAYER_SWAP_PANES:
            glyph = OZ_VIEW_SWAP;
            color = ozone_home_style[glyph].color;
            label = msg_hash_to_str(ozone_home_style[glyph].label);
            help = MENU_ENUM_SUBLABEL_MEDIA_PLAYER_SWAP_PANES;
            checked = swap;
            break;
         case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
            help = MENU_ENUM_SUBLABEL_VIDEO_GAME_SCREENS_SETTINGS;
            break;
         case MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS:
            glyph = OZ_VIEW_STEREO;
            color = 0xAC87FF;
            help = MENU_ENUM_SUBLABEL_VIDEO_STEREO_SETTINGS;
            break;
         case MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS:
            glyph = OZ_HOME_RESUME;
            color = 0x28C8A1;
            help = MENU_ENUM_SUBLABEL_MEDIA_PLAYER_SETTINGS;
            break;
#ifdef HAVE_AUDIOMIXER
         case MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS:
            glyph = OZ_VIEW_MIXER;
            color = 0xF5A44A;
            help = MENU_ENUM_SUBLABEL_AUDIO_MIXER_SETTINGS;
            break;
#endif
         case MENU_ENUM_LABEL_PAUSE_LIBRETRO:
            glyph = OZ_VIEW_PAUSE;
            color = 0xED7086;
            help = MENU_ENUM_SUBLABEL_PAUSE_LIBRETRO;
            snprintf(value, sizeof(value), "%s  %s", msg_hash_to_str(MSG_OZONE_VIEW_PAUSE),
                  msg_hash_to_str(settings->bools.menu_pause_libretro
                     ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = value;
            break;
         default:
            break;
      }
      if (focus)
         hint = help;
      ozone_home_tint(tint, color);
      gfx_display_blend_begin(disp->dispctx, userdata);
      if (focus)
         ozone_grid_panel(ozone, disp, userdata, dims, matrix,
               c.x - border, c.y - border, c.w + 2 * border, c.h + 2 * border, accent);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, c.x, c.y, c.w, c.h, base);
      gfx_display_set_alpha(tint, checked ? 0.26f : focus ? 0.18f : 0.08f);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, c.x, c.y, c.w, c.h, tint);
      gfx_display_set_alpha(tint, 1.0f);
      if (player)
      {
         int cy = c.y + c.h / 2;
         int icon = MIN(c.h, c.w / 6);
         int text_x = c.x + icon + gap;
         bool counter = view->active && view->queue.picture && view->queue.count;
         int clock_width = view->active && (view->ready || counter)
               && c.w > 12 * line ? 6 * line : 0;
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, glyph,
               c.x + icon / 2, cy, icon * 3 / 4, tint);
         if (view->active && view->ready && view->state.duration_us > 0)
         {
            int fill = (int)(c.w * MIN(1.0, MAX(0.0,
                  (double)view->state.position_us / view->state.duration_us)));
            if (fill)
               gfx_display_draw_quad(disp, userdata, dims, c.x, c.y + c.h - border,
                     VIDEO_SCALE_PACK(fill, border), dims, tint, NULL);
         }
         gfx_display_blend_end(disp->dispctx, userdata);
         ozone_home_text_aligned(ozone, dims, label, text_x, cy,
               MAX(1, c.w - icon - clock_width - 3 * gap), ozone->theme->text_rgba, false, true);
         if (clock_width)
         {
            if (counter)
               snprintf(value, sizeof(value), "%u / %u", view->queue.playing, view->queue.count);
            else
               menu_media_controls_time(value, sizeof(value), view->state.position_us,
                     view->state.duration_us);
            ozone_home_text(ozone, dims, value, c.x + c.w - gap - clock_width / 2,
                  cy, clock_width, ozone->theme->text_rgba, false);
         }
         continue;
      }
#if OZONE_VIEW_MODES == 4
      if (((glyph == OZ_VIEW_MENU && checked)
               || id == MENU_ENUM_LABEL_MEDIA_PLAYER_PIP_DIVISOR) && size >= 16)
      {
         int pw = size * 9 / 10, ph = size * 2 / 3;
         int cy = c.y + (label_y - c.y - line / 2) / 2;
         int left = cx - pw / 2, top = cy - ph / 2;
         unsigned px, py;
         unsigned bounds = ozone_pip_bounds(pip, pw, ph, &px, &py);
         int iw = VIDEO_SCALE_W(bounds), ih = VIDEO_SCALE_H(bounds);
         gfx_display_set_alpha(tint, 0.24f);
         ozone_grid_panel(ozone, disp, userdata, dims, matrix, left, top, pw, ph, tint);
         gfx_display_set_alpha(tint, 1.0f);
         if (game_frame)
            ozone_views_preview(disp, userdata, dims, true, left, top, pw, ph);
         else
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_VIEW_GAME,
                  cx, cy, ph / 2, tint);
         ozone_grid_panel(ozone, disp, userdata, dims, matrix,
               left + (int)px, top + (int)py, iw, ih, tint);
         if (media_frame && iw > 2 && ih > 2)
            ozone_views_preview(disp, userdata, dims, false,
                  left + (int)px + 1, top + (int)py + 1, iw - 2, ih - 2);
         else
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_RESUME,
                  left + (int)px + iw / 2, top + (int)py + ih / 2, ih, base);
      }
      else
#endif
      if (glyph == OZ_VIEW_GAME && size >= 16)
      {
         bool wide = w >= h;
         int cy = c.y + (label_y - c.y - line / 2) / 2;
         int span = size * 9 / 10;
         int cross = span * 2 / 3;
         int gutter = MAX(1, span / 24);
         int game = (span - gutter) * share / 100;
         int pane;
         for (pane = 0; pane < 2; pane++)
         {
            int length = pane ? span - gutter - game : game;
            int start = pane ? game + gutter : 0;
            int offset = (swap
                  ? span - start - length : start) - span / 2;
            int x = cx + (wide ? offset : -cross / 2);
            int y = cy + (wide ? -cross / 2 : offset);
            int pw = wide ? length : cross;
            int ph = wide ? cross : length;
            if (pane)
               ozone_home_tint(tint, ozone_home_style[OZ_HOME_RESUME].color);
            gfx_display_set_alpha(tint, 0.24f);
            ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, pw, ph, tint);
            gfx_display_set_alpha(tint, 1.0f);
            if (pane ? media_frame : game_frame)
               ozone_views_preview(disp, userdata, dims, !pane, x, y, pw, ph);
            else
               ozone_home_glyph(ozone, disp, userdata, dims, matrix,
                     pane ? OZ_HOME_RESUME : OZ_VIEW_GAME, x + pw / 2, y + ph / 2,
                     MIN(pw, ph) * 3 / 4, tint);
         }
         ozone_home_tint(tint, color);
      }
      else if (media_frame && (glyph == OZ_VIEW_FULL
               || glyph == OZ_VIEW_MENU || glyph == OZ_VIEW_QUEUE))
      {
         int span = size * 9 / 10;
         int height = span * 2 / 3;
         int left = cx - span / 2;
         int top = c.y + (label_y - c.y - line / 2 - height) / 2;
         int list = glyph == OZ_VIEW_FULL ? 0 : span / 3;
         if (list)
         {
            int x = glyph == OZ_VIEW_MENU ? left : left + span - list;
            int j;
            for (j = 0; j < 4; j++)
               ozone_grid_panel(ozone, disp, userdata, dims, matrix,
                     x + list / 6, top + (2 * j + 1) * height / 9,
                     list * 2 / 3, MAX(1, height / 12), tint);
         }
         ozone_views_preview(disp, userdata, dims, false,
               left + (glyph == OZ_VIEW_MENU ? list : 0), top, span - list, height);
      }
      else
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, glyph, cx,
               c.y + (label_y - c.y - line / 2) / 2, MAX(1, size), tint);
#if OZONE_VIEW_MODES == 4
      if (editing && (unsigned)i == editing)
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_EDIT,
               c.x + c.w - line, c.y + line, line * 3 / 2, accent);
      else
#endif
      if (checked)
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_VIEW_CHECK,
               c.x + c.w - line, c.y + line, line * 3 / 2, tint);
      gfx_display_blend_end(disp->dispctx, userdata);
      ozone_home_text(ozone, dims, label, cx, label_y, c.w - 2 * gap,
            ozone->theme->text_rgba, i < OZONE_VIEW_MODES && w > h);
   }
   if (hint != MSG_UNKNOWN)
      ozone_home_text(ozone, dims, msg_hash_to_str(hint), w / 2,
            h - ozone->dimensions.footer_height - body / 14,
            w - gap * 4, ozone->theme->text_rgba, false);
}

#ifdef HAVE_AUDIOMIXER
#define OZONE_PLAYER_ROWS 4
#else
#define OZONE_PLAYER_ROWS 3
#endif

typedef struct ozone_player_box
{
   int x, y, w, h, row, controls;
} ozone_player_box_t;

static bool ozone_player_box(const ozone_handle_t *ozone, unsigned dims,
      unsigned focus, ozone_player_box_t *box)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   bool overlay = ozone->home.active || ozone_views_open(ozone)
         || ozone_net_root(ozone) || ozone->hide_thumbnail_bar;
   if ((overlay && !focus) || ozone->more_open || ozone->dropdown.depth)
      return false;
   box->w = overlay ? MIN(w, MAX(w / 3, 240)) : (int)ozone->animations.thumbnail_bar_position;
   box->x = w - box->w;
   box->y = ozone->dimensions.header_height;
   box->h = h - box->y - ozone->dimensions.footer_height;
   box->row = MIN(box->h / (OZONE_PLAYER_ROWS + 4), MAX(24, ozone->fonts.footer.line_height * 2));
   box->controls = box->y + box->h - OZONE_PLAYER_ROWS * box->row;
   return box->w >= 64 && box->h >= 100;
}

enum ozone_player_target
{
   OZ_PLAYER_NONE, OZ_PLAYER_TITLE, OZ_PLAYER_PICTURE, OZ_PLAYER_SEEK,
   OZ_PLAYER_SEEK_BACK, OZ_PLAYER_SEEK_FORWARD,
   OZ_PLAYER_QUIETER, OZ_PLAYER_LOUDER, OZ_PLAYER_MUTE,
   OZ_PLAYER_PAUSE, OZ_PLAYER_STOP, OZ_PLAYER_VOLUME, OZ_PLAYER_FOCUS, OZ_PLAYER_PREVIOUS, OZ_PLAYER_NEXT,
   OZ_PLAYER_PAGE_BACK, OZ_PLAYER_PAGE_NEXT, OZ_PLAYER_QUEUE_CLOSE, OZ_PLAYER_QUEUE_ITEM
};

static unsigned ozone_player_target(const ozone_player_box_t *b, int x, int y)
{
   if (x < b->x || x >= b->x + b->w || y < b->y || y >= b->y + b->h)
      return OZ_PLAYER_NONE;
   if (y < b->y + b->row)
   {
      int edge = MIN(b->row, b->w / 4);
      if (x < b->x + edge)
         return OZ_PLAYER_PREVIOUS;
      if (x >= b->x + b->w - edge)
         return OZ_PLAYER_NEXT;
      return OZ_PLAYER_TITLE;
   }
   if (y < b->controls - b->row - b->row / 2)
      return OZ_PLAYER_PICTURE;
   if (y < b->controls)
      return OZ_PLAYER_SEEK;
   if (y < b->controls + b->row)
      return OZ_PLAYER_PAUSE;
   if (y < b->controls + 2 * b->row)
      return OZ_PLAYER_STOP;
#ifdef HAVE_AUDIOMIXER
   if (y < b->controls + 3 * b->row)
   {
      int edge = MIN(b->row, b->w / 5);
      /* Give the narrow slider a larger touch area below the label. */
      if (y >= b->controls + 3 * b->row - b->row / 4)
         return OZ_PLAYER_VOLUME;
      if (x < b->x + edge)
         return OZ_PLAYER_QUIETER;
      if (x >= b->x + b->w - edge)
         return OZ_PLAYER_LOUDER;
      return OZ_PLAYER_MUTE;
   }
#endif
   return OZ_PLAYER_FOCUS;
}

/* Keep the full width of the progress bar for absolute seeking.
 * The arrows occupy only the ends of the time label below it. */
static unsigned ozone_player_seek_target(const ozone_player_box_t *b, int x, int y)
{
   int edge = MIN(b->row, b->w / 5);
   if (y >= b->controls - b->row * 3 / 4)
   {
      if (x < b->x + edge)
         return OZ_PLAYER_SEEK_BACK;
      if (x >= b->x + b->w - edge)
         return OZ_PLAYER_SEEK_FORWARD;
   }
   return OZ_PLAYER_SEEK;
}

static int64_t ozone_player_seek_time(const ozone_player_box_t *b, int x, int64_t duration)
{
   int pad = MAX(2, b->w / 24);
   int width = b->w - 2 * pad;
   int offset = MAX(0, MIN(width, x - b->x - pad));
   return duration / width * offset + (duration % width) * offset / width;
}

static bool ozone_player_pointer(ozone_handle_t *ozone, int x, int y, bool down, bool tap)
{
   ozone_player_t *p = &ozone->player;
   ozone_player_box_t box = {0};
   unsigned pressed = p->pressed;
   unsigned target = OZ_PLAYER_NONE;
   if (p->active && ozone_player_box(ozone, ozone->last_dims, p->focus, &box))
      target = ozone_player_target(&box, x, y);
   if (target == OZ_PLAYER_SEEK && p->focus == 1)
   {
      gfx_thumbnail_playback_state_t state;
      if (gfx_thumbnail_get_playback_state(&ozone_side_media, menu_driver_get_current_time(), &state)
            && state.seekable && state.duration_us > 0)
         target = ozone_player_seek_target(&box, x, y);
   }
   if (p->picture && (target == OZ_PLAYER_VOLUME || target == OZ_PLAYER_MUTE
         || target == OZ_PLAYER_QUIETER || target == OZ_PLAYER_LOUDER))
      target = OZ_PLAYER_NONE;
   if (target && p->focus == 3)
   {
      unsigned playing, count;
      int row = (y - box.y) / (box.h / (OZONE_QUEUE_ROWS + 2));
      menu_media_queue_position(p->queue, &playing, &count);
      if (row > OZONE_QUEUE_ROWS)
      {
         int edge = MIN(box.h / (OZONE_QUEUE_ROWS + 2), box.w / 4);
         /* Use the same clamped page actions as the D-pad. A second
          * tap at either limit must not fall through to Back. */
         target = x < box.x + edge ? OZ_PLAYER_PAGE_BACK
               : x >= box.x + box.w - edge ? OZ_PLAYER_PAGE_NEXT
               : OZ_PLAYER_QUEUE_CLOSE;
      }
      else if (row)
      {
         unsigned index = ozone_queue_first_row(p->cursor, count) + row - 1;
         target = index <= count ? OZ_PLAYER_QUEUE_ITEM + index : (unsigned)OZ_PLAYER_QUEUE_CLOSE;
      }
      else
         target = OZ_PLAYER_QUEUE_CLOSE;
   }
   /* Dismiss the focused player before letting a tap activate the
    * menu underneath. Never turn a background tap into Stop. */
   if (!target && ozone_player_has_focus(ozone)
         && !menu_input_dialog_get_display_kb())
      target = OZ_PLAYER_FOCUS;
   if (down)
   {
      p->pressed = target;
      return target != OZ_PLAYER_NONE;
   }
   p->pressed = OZ_PLAYER_NONE;
   if (!pressed)
      return false;
   if (tap && target == pressed)
   {
      if (target > OZ_PLAYER_QUEUE_ITEM)
      {
         p->cursor = target - OZ_PLAYER_QUEUE_ITEM;
         ozone_player_queue_action(p, MENU_ACTION_OK);
      }
      else if (target == OZ_PLAYER_QUEUE_CLOSE)
         ozone_player_queue_action(p, MENU_ACTION_CANCEL);
      else if (target == OZ_PLAYER_PAGE_BACK || target == OZ_PLAYER_PAGE_NEXT)
         ozone_player_queue_action(p, target == OZ_PLAYER_PAGE_BACK ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT);
      else if (target == OZ_PLAYER_TITLE)
         ozone_player_queue_open(p);
      else if (target == OZ_PLAYER_SEEK_BACK || target == OZ_PLAYER_SEEK_FORWARD)
         ozone_player_action(ozone, target == OZ_PLAYER_SEEK_BACK
               ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT);
      else if (target == OZ_PLAYER_SEEK)
      {
         gfx_thumbnail_playback_state_t state;
         retro_time_t now = menu_driver_get_current_time();
         if (gfx_thumbnail_get_playback_state(&ozone_side_media, now, &state)
               && state.seekable && state.duration_us > 0)
            gfx_thumbnail_seek(&ozone_side_media,
                  ozone_player_seek_time(&box, x, state.duration_us), now);
      }
      else if (target == OZ_PLAYER_PREVIOUS || target == OZ_PLAYER_NEXT)
         ozone_player_step(p, target == OZ_PLAYER_PREVIOUS ? -1 : 1);
      else if (target == OZ_PLAYER_FOCUS)
         p->focus = p->focus ? 0 : 1;
#ifdef HAVE_AUDIOMIXER
      else if (target == OZ_PLAYER_QUIETER || target == OZ_PLAYER_LOUDER
            || target == OZ_PLAYER_MUTE)
         ozone_player_volume_action(p, target == OZ_PLAYER_MUTE ? MENU_ACTION_OK
               : target == OZ_PLAYER_QUIETER ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT);
      else if (target == OZ_PLAYER_VOLUME)
         ozone_player_volume(p, (unsigned)ozone_player_seek_time(&box, x, 20) * 5);
#endif
      else if (target == OZ_PLAYER_STOP)
         ozone_player_stop(ozone);
      else if (p->picture && (target == OZ_PLAYER_PAUSE || target == OZ_PLAYER_PICTURE))
         ozone_player_queue_open(p);
      else if (target == OZ_PLAYER_PAUSE || target == OZ_PLAYER_PICTURE)
      {
         unsigned focus = p->focus;
         p->focus = 1;
         ozone_player_action(ozone, MENU_ACTION_OK);
         p->focus = focus;
      }
   }
   return true;
}

static void ozone_player_draw(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   ozone_player_t *p = &ozone->player;
   const ozone_player_view_t *view;
   ozone_player_box_t b;
   int pad, cx, width, i;
   char time[64];
   float bg[16];
   view = &p->pages[gfx_media_read_slot(&p->slots)];
   if (!view->active || !ozone_player_box(ozone, dims, view->focus, &b))
      return;
   pad = MAX(2, b.w / 24);
   width = b.w - 2 * pad;
   cx = b.x + b.w / 2;
   memcpy(bg, ozone->sidebar_background, sizeof(bg));
   gfx_display_set_alpha(bg, 1.0f);
   gfx_display_draw_quad(disp, userdata, dims, b.x, b.y,
         VIDEO_SCALE_PACK(b.w, b.h), dims, bg, NULL);
   if (view->focus == 3)
   {
      const ozone_queue_page_t *page = &view->queue;
      int row = b.h / (OZONE_QUEUE_ROWS + 2);
      int edge = MIN(row, b.w / 4);
      int y = b.y + (OZONE_QUEUE_ROWS + 1) * row + row / 2;
      float ink[16];
      ozone_queue_draw(ozone, disp, userdata, dims, page, b.x, b.y, row);
      ozone_home_tint(ink, 0x28C8A1);
      gfx_display_blend_begin(disp->dispctx, userdata);
      gfx_display_set_alpha(ink, page->focus > 1 ? 1.0f : 0.25f);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_VIEW_PREVIOUS,
            b.x + edge / 2, y, edge, ink);
      gfx_display_set_alpha(ink, page->focus < page->count ? 1.0f : 0.25f);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_VIEW_NEXT,
            b.x + b.w - edge / 2, y, edge, ink);
      gfx_display_blend_end(disp->dispctx, userdata);
      ozone_home_text(ozone, dims, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK),
            cx, y, b.w - 2 * edge, ozone->theme->text_rgba, false);
      return;
   }
   if (view->directions)
   {
      int edge = MIN(b.row, b.w / 4);
      float ink[16];
      ozone_home_tint(ink, 0x28C8A1);
      gfx_display_blend_begin(disp->dispctx, userdata);
      for (i = 0; i < 2; i++)
      {
         gfx_display_set_alpha(ink, (view->directions & (1u << i)) ? 1.0f : 0.25f);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix,
               i ? OZ_VIEW_NEXT : OZ_VIEW_PREVIOUS,
               b.x + (i ? b.w - edge / 2 : edge / 2), b.y + b.row / 2, edge, ink);
      }
      gfx_display_blend_end(disp->dispctx, userdata);
   }
   if (view->directions && view->focus && !view->queue.picture)
   {
      char queue_label[128];
      snprintf(queue_label, sizeof(queue_label), "X  /  %s", msg_hash_to_str(MSG_OZONE_PLAYBACK_QUEUE));
      ozone_home_text(ozone, dims, queue_label, cx, b.y + b.row / 2,
            b.w - 2 * MIN(b.row, b.w / 4), ozone->theme->text_rgba, false);
   }
   else
      ozone_home_text(ozone, dims, view->title, cx, b.y + b.row / 2,
            view->directions ? b.w - 2 * MIN(b.row, b.w / 4) : width,
            ozone->theme->text_rgba, false);
   gfx_thumbnail_draw(userdata, dims, &ozone_side_media, b.x + pad, b.y + b.row,
         VIDEO_SCALE_PACK(width, b.h - (OZONE_PLAYER_ROWS + 2) * b.row), GFX_THUMBNAIL_ALIGN_CENTRE,
         1.0f, 1.0f, NULL);
   if (view->queue.picture)
   {
      time[0] = '\0';
      if (view->queue.count)
         snprintf(time, sizeof(time), "%u / %u", view->queue.playing, view->queue.count);
   }
   else if (view->ready)
   {
      int64_t pos = view->state.seeking
            ? view->state.seek_target_us : view->state.position_us;
      int64_t duration = view->state.duration_us;
      menu_media_controls_time(time, sizeof(time), pos, duration);
      if (duration > 0)
      {
         int progress = (int)(width * MIN(1.0, MAX(0.0, (double)pos / duration)));
         int y = b.controls - b.row;
         gfx_display_draw_quad(disp, userdata, dims, b.x + pad, y,
               VIDEO_SCALE_PACK(width, MAX(2, pad / 4)), dims, ozone->theme->selection, NULL);
         if (progress)
            gfx_display_draw_quad(disp, userdata, dims, b.x + pad, y,
                  VIDEO_SCALE_PACK(progress, MAX(2, pad / 4)), dims,
                  ozone->theme_dynamic.cursor_border, NULL);
         if (view->state.seekable)
         {
            int knob = MAX(6, MIN(pad * 2, b.row / 3));
            gfx_display_blend_begin(disp->dispctx, userdata);
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
                  b.x + pad + progress, y + MAX(2, pad / 4) / 2,
                  knob, ozone->theme_dynamic.cursor_border);
            gfx_display_blend_end(disp->dispctx, userdata);
         }
      }
   }
   else
      strlcpy(time, msg_hash_to_str(MSG_LOADING), sizeof(time));
   {
      int edge = view->focus == 1 && view->ready && view->state.seekable
            && view->state.duration_us > 0 ? MIN(b.row, b.w / 5) : 0;
      int y = b.controls - b.row / 2;
      if (edge)
      {
         ozone_home_text(ozone, dims, "<", b.x + edge / 2, y,
               edge, ozone->theme->text_selected_rgba, false);
         ozone_home_text(ozone, dims, ">", b.x + b.w - edge / 2, y,
               edge, ozone->theme->text_selected_rgba, false);
      }
      ozone_home_text(ozone, dims, time, cx, y,
            MIN(width, b.w - 2 * edge), ozone->theme->text_rgba, false);
   }
   for (i = 0; i < 2; i++)
   {
      int top = b.controls + i * b.row;
      bool focused = view->focus == (unsigned)i + 1;
      int icon = MIN(b.row * 3 / 4, width / 5);
      float ink[16];
      enum msg_hash_enums label = i ? MENU_ENUM_LABEL_VALUE_MEDIA_TIP_STOP
            : view->queue.picture ? MENU_ENUM_LABEL_VALUE_IMAGES_TAB
            : view->ready && view->state.paused ? MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PLAY
            : MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PAUSE;
      if (focused)
         gfx_display_draw_quad(disp, userdata, dims, b.x + pad, top,
               VIDEO_SCALE_PACK(width, b.row), dims, ozone->theme->selection, NULL);
      ozone_home_tint(ink, i ? 0xED7086 : 0x28C8A1);
      gfx_display_blend_begin(disp->dispctx, userdata);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix,
            i ? OZ_HOME_CARD : view->queue.picture ? OZ_VIEW_IMAGE
            : view->ready && view->state.paused ? OZ_HOME_RESUME : OZ_VIEW_PAUSE,
            b.x + pad + icon / 2, top + b.row / 2, i ? icon * 3 / 5 : icon, ink);
      gfx_display_blend_end(disp->dispctx, userdata);
      ozone_home_text(ozone, dims, msg_hash_to_str(label), cx, top + b.row / 2,
            width - 2 * icon, focused ? ozone->theme->text_selected_rgba
            : ozone->theme->text_rgba, false);
   }
#ifdef HAVE_AUDIOMIXER
   if (!view->queue.picture)
   {
      int top = b.controls + 2 * b.row;
      int bar = MAX(2, b.row / 10);
      int fill = width * view->volume / 100;
      int edge = MIN(b.row, b.w / 5);
      int y = top + (b.row - bar) / 2;
      uint32_t color = view->focus == 4 ? ozone->theme->text_selected_rgba
            : ozone->theme->text_rgba;
      char label[96];
      if (view->focus == 4)
         gfx_display_draw_quad(disp, userdata, dims, b.x + pad, top,
               VIDEO_SCALE_PACK(width, b.row), dims, ozone->theme->selection, NULL);
      snprintf(label, sizeof(label), "%s  %u%%",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_SIDE_VOLUME), view->volume);
      ozone_home_text(ozone, dims, "-", b.x + edge / 2, y, edge, color, false);
      ozone_home_text(ozone, dims, "+", b.x + b.w - edge / 2, y, edge, color, false);
      ozone_home_text(ozone, dims, label, cx, y, b.w - 2 * edge, color, false);
      gfx_display_draw_quad(disp, userdata, dims, b.x + pad, top + b.row - bar,
            VIDEO_SCALE_PACK(width, bar), dims, ozone->theme->selection_border, NULL);
      if (fill)
         gfx_display_draw_quad(disp, userdata, dims, b.x + pad, top + b.row - bar,
               VIDEO_SCALE_PACK(fill, bar), dims, ozone->theme_dynamic.cursor_border, NULL);
   }
#endif
   ozone_home_text(ozone, dims, msg_hash_to_str(view->focus
         ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK : MSG_OZONE_VIEW_CONTROLS),
         cx, b.y + b.h - b.row / 2, width, ozone->theme->text_rgba, false);
}
