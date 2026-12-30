/* Classic has a native action list. Keep the editor independent of Home:
 * the saved keys identify commands, never translated labels or row numbers.
 * Append new keys at the end so a build without a feature keeps its slot. */
static const enum msg_hash_enums ozone_classic_ids[] = {
   MENU_ENUM_LABEL_CONTENT_SETTINGS,
   MENU_ENUM_LABEL_START_CORE,
   MENU_ENUM_LABEL_CORE_LIST_UNLOAD,
   MENU_ENUM_LABEL_CORE_LIST,
#ifdef HAVE_NETWORKING
   MENU_ENUM_LABEL_START_NET_RETROPAD,
#else
   MSG_UNKNOWN,
#endif
   MENU_ENUM_LABEL_LOAD_CONTENT_LIST,
   MENU_ENUM_LABEL_SUBSYSTEM_SETTINGS,
   MENU_ENUM_LABEL_SESSION_SETUP,
   MENU_ENUM_LABEL_GOTO_FAVORITES,
   MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY,
   MENU_ENUM_LABEL_LOAD_DISC,
   MENU_ENUM_LABEL_DUMP_DISC,
#ifdef HAVE_LAKKA
   MENU_ENUM_LABEL_EJECT_DISC,
#else
   MSG_UNKNOWN,
#endif
#ifdef HAVE_CLOUDSYNC
   MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_NOW,
#else
   MSG_UNKNOWN,
#endif
   MENU_ENUM_LABEL_PLAYLISTS_TAB,
   MENU_ENUM_LABEL_ADD_CONTENT_LIST,
   MENU_ENUM_LABEL_NETPLAY,
   MENU_ENUM_LABEL_ONLINE_UPDATER,
#ifdef HAVE_MIST
   MENU_ENUM_LABEL_CORE_MANAGER_STEAM_LIST,
#else
   MSG_UNKNOWN,
#endif
   MENU_ENUM_LABEL_SETTINGS,
   MENU_ENUM_LABEL_INFORMATION_LIST,
   MENU_ENUM_LABEL_CONFIGURATIONS_LIST,
   MENU_ENUM_LABEL_SHOW_WIMP,
   MENU_ENUM_LABEL_SWITCH_CPU_PROFILE,
   MENU_ENUM_LABEL_SWITCH_GPU_PROFILE,
   MENU_ENUM_LABEL_RESTART_RETROARCH,
   MENU_ENUM_LABEL_QUIT_RETROARCH,
   MENU_ENUM_LABEL_REBOOT,
   MENU_ENUM_LABEL_SHUTDOWN
};

#define OZ_CLASSIC_EDIT MENU_ENUM_LABEL_VALUE_OZONE_EDIT_CLASSIC
static const char ozone_classic_keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345";

static void ozone_classic_defaults(ozone_classic_state_t *s)
{
   unsigned i;
   s->hidden = 0;
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
      s->order[i] = i;
   for (i = 0; i < 3; i++)
      s->scale[i] = 100;
}

static void ozone_classic_read(ozone_classic_state_t *s, const settings_t *settings)
{
   const char *order = settings->arrays.ozone_classic_order;
   unsigned i, seen = 0, n = 0;
   ozone_classic_defaults(s);
   s->hidden = settings->uints.ozone_classic_hidden;
   s->scale[0] = MIN(150, MAX(50, settings->uints.ozone_classic_icon_size));
   s->scale[1] = MIN(160, MAX(80, settings->uints.ozone_classic_row_height));
   s->scale[2] = MIN(250, settings->uints.ozone_classic_spacing);
   for (; *order; order++)
   {
      const char *p = strchr(ozone_classic_keys, *order);
      if (p && !(seen & (1u << (p - ozone_classic_keys))))
      {
         s->order[n++] = (unsigned char)(p - ozone_classic_keys);
         seen |= 1u << (p - ozone_classic_keys);
      }
   }
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
      if (!(seen & (1u << i)))
         s->order[n++] = i;
}

static void ozone_classic_write(const ozone_classic_state_t *s, settings_t *settings)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
      settings->arrays.ozone_classic_order[i] = ozone_classic_keys[s->order[i]];
   settings->arrays.ozone_classic_order[i] = '\0';
   settings->uints.ozone_classic_hidden = s->hidden;
   settings->uints.ozone_classic_icon_size = s->scale[0];
   settings->uints.ozone_classic_row_height = s->scale[1];
   settings->uints.ozone_classic_spacing = s->scale[2];
   settings->flags |= SETTINGS_FLG_MODIFIED;
}

/* Move whole rows with their callbacks and driver nodes. Keep unavailable
 * commands in the saved order and leave protected actions outside the editor. */
static void ozone_classic_insert_before(menu_rows_t *rows, int pos, int before)
{
   if (pos > before && before >= 0)
   {
      struct menu_row row = rows->list[pos];
      memmove(rows->list + before + 1, rows->list + before,
            (pos - before) * sizeof(row));
      rows->list[before] = row;
   }
}

static void ozone_classic_arrange(ozone_classic_t *e, menu_rows_t *rows)
{
   unsigned i, out = 0;
   int power, desktop;
   const ozone_classic_state_t *s = &e->history[0];
   e->available = 0;
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
   {
      unsigned key = s->order[i];
      int pos;
      struct menu_row row;
      if (key >= ARRAY_SIZE(ozone_classic_ids) || ozone_classic_ids[key] == MSG_UNKNOWN)
         continue;
      pos = ozone_home_row(rows, ozone_classic_ids[key]);
      if (pos < (int)out)
         continue;
      row = rows->list[pos];
      e->available |= 1u << key;
      strlcpy(e->labels[key], row.path ? row.path : "", sizeof(e->labels[key]));
      if (s->hidden & (1u << key))
      {
         memmove(rows->list + pos, rows->list + pos + 1,
               (rows->size - pos - 1) * sizeof(row));
         rows->list[rows->size - 1] = row;
         menu_rows_pop(rows, NULL);
      }
      else
      {
         ozone_classic_insert_before(rows, pos, out++);
      }
   }

   /* Keep recovery accessible even when Restart or Quit is hidden. */
   power = ozone_home_row(rows, MENU_ENUM_LABEL_RESTART_RETROARCH);
   if (power < 0)
      power = ozone_home_row(rows, MENU_ENUM_LABEL_QUIT_RETROARCH);
   desktop = ozone_home_row(rows, MENU_ENUM_LABEL_SHOW_WIMP);
   if (power >= 0 && desktop > power)
      ozone_classic_insert_before(rows, desktop, power++);
   ozone_classic_insert_before(rows, ozone_home_row(rows, OZ_CLASSIC_EDIT), power);
}

static void ozone_classic_index(ozone_classic_t *e)
{
   unsigned i;
   e->count = 0;
   for (i = 0; i < ARRAY_SIZE(e->history[0].order); i++)
      if (e->available & (1u << e->history[e->at].order[i]))
         e->slots[e->count++] = i;
}

static bool ozone_classic_marked(const menu_rows_t *rows)
{
   return ozone_home_row(rows, OZ_CLASSIC_EDIT) >= 0;
}

/* Home dispatches against the complete main list. Rebuild that list before
 * switching back or applying an edit, without pushing a second stack frame. */
static void ozone_classic_update(ozone_handle_t *ozone,
      struct menu_state *menu, settings_t *settings)
{
   ozone_classic_t *e = &ozone->classic_editor;
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   menu_rows_t *stack = MENU_LIST_GET(menu->entries.list, 0);
   bool root = ozone->depth == 1 && !ozone->categories_selection_ptr
         && stack && stack->size == 1
         && !menu_entries_search_get_terms() && !menu_settings_search_active()
         && string_is_equal(stack->list[0].label,
               MENU_ENUM_LABEL_MAIN_MENU_STR);
   bool classic = root && !settings->bools.kiosk_mode_enable
         && (settings->uints.menu_ozone_main_menu_layout || ozone->home.classic
               || (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR));
   bool marked = root && ozone_classic_marked(rows);
   int icon = e->base_icon, height = e->base_height, spacing = e->base_spacing;
   if (!classic || !marked)
      e->open = false;
   if (marked && (!classic || e->refresh))
   {
      menu_displaylist_info_t info;
      menu_displaylist_info_init(&info);
      info.list = rows;
      info.enum_idx = MENU_ENUM_LABEL_MAIN_MENU;
      info.type_default = FILE_TYPE_PLAIN;
      menu_displaylist_ctl(DISPLAYLIST_MAIN_MENU, &info, settings);
      menu_displaylist_info_free(&info);
      marked = false;
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }
   if (classic && !marked && rows->size &&
         menu_entries_append_action(rows, OZ_CLASSIC_EDIT, "ozone_edit_classic", OZ_CLASSIC_EDIT))
   {
      e->at = e->last = 0;
      ozone_classic_read(e->history, settings);
      ozone_classic_arrange(e, rows);
      marked = true;
      ozone_classic_index(e);
      if (e->refresh)
         menu->selection_ptr = ozone_home_row(rows, OZ_CLASSIC_EDIT);
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }
   e->refresh = false;
   if (root && rows->size && menu->selection_ptr >= rows->size)
      menu->selection_ptr = 0;
   if (classic && marked)
   {
      const unsigned *scale = e->history[e->at].scale;
      icon = MAX(1, (icon * (int)scale[0] + 50) / 100);
      height = MAX(icon, MAX(ozone->fonts.entries_label.line_height + ozone->dimensions.spacer_5px * 2,
               (height * (int)scale[1] + 50) / 100));
      spacing = (spacing * (int)scale[2] + 50) / 100;
   }
   if (e->base_height && (ozone->dimensions.entry_height != height ||
         ozone->dimensions.entry_icon_size != icon || ozone->dimensions.entry_spacing != spacing))
   {
      ozone->dimensions.entry_height = height;
      ozone->dimensions.entry_icon_size = icon;
      ozone->dimensions.entry_spacing = spacing;
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }
}

enum ozone_classic_control
{
   OZ_CLASSIC_MODE, OZ_CLASSIC_UNDO, OZ_CLASSIC_REDO,
   OZ_CLASSIC_RESET, OZ_CLASSIC_APPLY, OZ_CLASSIC_CANCEL, OZ_CLASSIC_ACTIONS
};

static unsigned ozone_classic_fields(const ozone_classic_t *e)
{
   return e->advanced ? 3 : e->count;
}

static void ozone_classic_push(ozone_classic_t *e, const ozone_classic_state_t *next)
{
   if (!memcmp(next, &e->history[e->at], sizeof(*next)))
      return;
   if (e->at + 1 == ARRAY_SIZE(e->history))
   {
      memmove(e->history, e->history + 1, e->at * sizeof(*next));
      e->at--;
   }
   e->history[++e->at] = *next;
   e->last = e->at;
   ozone_classic_index(e);
}

static void ozone_classic_move(ozone_classic_t *e, unsigned target)
{
   ozone_classic_state_t next = e->history[e->at];
   unsigned i = e->selection;
   unsigned char key = next.order[e->slots[i]];
   while (i != target)
   {
      unsigned j = i < target ? i + 1 : i - 1;
      next.order[e->slots[i]] = next.order[e->slots[j]];
      i = j;
   }
   next.order[e->slots[target]] = key;
   /* A continuous drag is a single undo step. */
   if (e->press >= 0 && e->dragged)
      e->history[e->at] = next;
   else
      ozone_classic_push(e, &next);
   e->selection = target;
}

static void ozone_classic_input(ozone_classic_t *e, enum menu_action action)
{
   unsigned fields = ozone_classic_fields(e);
   unsigned count = fields + OZ_CLASSIC_ACTIONS;
   unsigned i = e->selection;
   ozone_classic_state_t next = e->history[e->at];
   if (action == MENU_ACTION_NOOP)
      return;
   if (action == MENU_ACTION_SCAN)
   {
      e->advanced = !e->advanced;
      e->selection = e->first = 0;
      return;
   }
   /* The commands form one column and the toolbar has two. */
   if (action == MENU_ACTION_UP)
   {
      if (i >= fields + 2)
         e->selection = i - 2;
      else if (i >= fields)
         e->selection = fields ? fields - 1 : count - 2 + i;
      else
         e->selection = i ? i - 1 : count - 1;
   }
   else if (action == MENU_ACTION_DOWN)
   {
      if (i < fields)
         e->selection = i + 1;
      else
         e->selection = i + 2 < count ? i + 2 : 0;
   }
   else if ((action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT) && i >= fields)
      e->selection = fields + ((i - fields) ^ 1);
   else if (action == MENU_ACTION_CANCEL)
   {
      if (e->advanced)
      {
         e->advanced = false;
         e->selection = e->count;
      }
      else
      {
         e->open = false;
         ozone_classic_read(e->history, config_get_ptr());
         e->at = 0;
      }
   }
   else if (action == MENU_ACTION_OK && i >= fields)
   {
      switch (i - fields)
      {
         case OZ_CLASSIC_MODE:
            e->advanced = !e->advanced;
            e->selection = e->first = 0;
            break;
         case OZ_CLASSIC_UNDO:
            if (e->at)
               e->at--;
            break;
         case OZ_CLASSIC_REDO:
            if (e->at < e->last)
               e->at++;
            break;
         case OZ_CLASSIC_RESET:
            ozone_classic_defaults(&next);
            ozone_classic_push(e, &next);
            break;
         case OZ_CLASSIC_APPLY:
            if (!config_get_ptr()->bools.kiosk_mode_enable)
            {
               ozone_classic_write(&next, config_get_ptr());
               e->refresh = true;
            }
            e->open = false;
            break;
         case OZ_CLASSIC_CANCEL:
            e->advanced = false;
            ozone_classic_input(e, MENU_ACTION_CANCEL);
            break;
      }
      ozone_classic_index(e);
   }
   else if (i < fields && e->advanced)
   {
      static const unsigned low[] = {50, 80, 0}, high[] = {150, 160, 250};
      if (action == MENU_ACTION_LEFT && next.scale[i] > low[i])
         next.scale[i] = MAX(low[i], next.scale[i] - MIN(next.scale[i], 10u));
      else if (action == MENU_ACTION_RIGHT)
         next.scale[i] = MIN(high[i], next.scale[i] + 10);
      else if (action == MENU_ACTION_START)
         next.scale[i] = 100;
      ozone_classic_push(e, &next);
   }
   else if (i < fields)
   {
      if (action == MENU_ACTION_OK)
      {
         next.hidden ^= 1u << next.order[e->slots[i]];
         ozone_classic_push(e, &next);
      }
      else if (action == MENU_ACTION_LEFT && i)
         ozone_classic_move(e, i - 1);
      else if (action == MENU_ACTION_RIGHT && i + 1 < fields)
         ozone_classic_move(e, i + 1);
   }
}

/* List and toolbar share one selection. Keep the toolbar fixed when the
 * commands need to scroll on short displays. */
static int ozone_classic_hit(const ozone_classic_t *e, int x, int y)
{
   int line;
   y -= e->top;
   if (x < e->x || !e->row || y < 0)
      return -1;
   if (y < 2 * e->row)
   {
      if ((unsigned)e->visible < ozone_classic_fields(e) && y < e->row)
      {
         if (x >= e->x + e->width - e->row)
            return -3;
         if (x >= e->x + e->width - 2 * e->row)
            return -2;
      }
      return -1;
   }
   line = y / e->row - 2;
   if (line >= e->visible)
   {
      int col = (x - e->x) * 2 / e->width;
      line -= e->visible;
      return line < 3 && col < 2 ? (int)ozone_classic_fields(e) + line * 2 + col : -1;
   }
   return e->first + line < ozone_classic_fields(e) ? (int)e->first + line : -1;
}

static int ozone_classic_arrow(const ozone_classic_t *e, int x)
{
   int right = e->x + e->width;
   return x >= right - e->row ? 1 : x >= right - 2 * e->row ? -1 : 0;
}

static void ozone_classic_pointer(ozone_handle_t *ozone)
{
   ozone_classic_t *e = &ozone->classic_editor;
   int x = VIDEO_POS_X(ozone->pointer.pos), y = VIDEO_POS_Y(ozone->pointer.pos);
   int hit = ozone_classic_hit(e, x, y);
   if (e->press >= 0 && !e->advanced && (unsigned)e->press < e->count && !e->arrow
         && (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
   {
      if (hit >= 0 && (unsigned)hit < e->count && hit != e->press
            && (ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      {
         e->selection = e->press;
         ozone_classic_move(e, hit);
         e->press = hit;
         e->dragged = true;
      }
   }
   else if (e->press == -1 && ozone->pointer.type == MENU_POINTER_MOUSE
         && e->pointer != ozone->pointer.pos && hit >= 0)
      e->selection = hit;
   e->pointer = ozone->pointer.pos;
}

static void ozone_classic_release(ozone_classic_t *e, int x, int y)
{
   int hit = ozone_classic_hit(e, x, y);
   int press = e->press;
   int arrow = ozone_classic_arrow(e, x);
   e->press = -1;
   if (press >= 0 && (unsigned)press < e->count && !e->advanced && !e->arrow &&
         hit >= 0 && (unsigned)hit < e->count && hit != press)
   {
      e->selection = press;
      e->press = press;
      ozone_classic_move(e, hit);
      e->press = -1;
      return;
   }
   if (e->dragged || press != hit)
      return;
   if (hit < 0)
   {
      if (hit == -2 || hit == -3)
      {
         int first = hit == -2 ? (int)e->first - e->visible : (int)e->first + e->visible;
         e->first = MAX(0, MIN(first, (int)ozone_classic_fields(e) - e->visible));
         e->selection = e->first;
      }
      else if (x < e->x || y < e->top)
         ozone_classic_input(e, MENU_ACTION_CANCEL);
      return;
   }
   e->selection = hit;
   if ((unsigned)hit >= ozone_classic_fields(e))
      ozone_classic_input(e, MENU_ACTION_OK);
   else if (arrow == e->arrow)
      ozone_classic_input(e, arrow < 0 ? MENU_ACTION_LEFT :
            arrow > 0 ? MENU_ACTION_RIGHT : MENU_ACTION_OK);
}

static void ozone_classic_draw(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   static const enum msg_hash_enums fields[] = {
      MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_ICON_SIZE,
      MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_ROW_HEIGHT,
      MENU_ENUM_LABEL_VALUE_OZONE_GRID_SPACING
   };
   static const enum msg_hash_enums actions[] = {
      MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT, MSG_OVERLAY_EDIT_UNDO,
      MSG_OVERLAY_EDIT_REDO, MSG_RESET, MSG_WIDGET_APPLY,
      MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL
   };
   ozone_classic_t *e = &ozone->classic_editor;
   const ozone_classic_state_t *s = &e->history[e->at];
   unsigned i, n = ozone_classic_fields(e);
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int row = MAX(1, MIN(ozone->dimensions.header_height * 3 / 5,
            MIN(h / 9, MAX(ozone->fonts.footer.line_height * 3 / 2, h / ((int)n + 5)))));
   bool portrait = h > w;
   int pad;
   float panel[16] = COLOR_HEX_TO_FLOAT(0x101419, 0.98f);
   float ink[16] = COLOR_HEX_TO_FLOAT(0xffffff, 1.0f);
   float highlight[16] = COLOR_HEX_TO_FLOAT(0xffffff, 0.14f);
   if (portrait)
      row = MAX(row, MIN(w / 9, h / 17));
   pad = MAX(2, row / 4);
   e->row = row;
   e->width = portrait ? w : MIN(w, MAX(w / 3,
            MAX(9 * row, (int)ozone->fonts.footer.glyph_width * 32)));
   e->x = w - e->width;
   e->visible = MIN((int)n, MAX(1, h / row - 5));
   e->top = portrait ? h - (5 + e->visible) * row : 0;
   if (e->selection < n)
   {
      e->first = MIN(e->first, e->selection);
      if (e->selection >= e->first + e->visible)
         e->first = e->selection + 1 - e->visible;
   }
   e->first = MIN(e->first, n - e->visible);
   gfx_display_draw_quad(disp, userdata, dims, e->x, e->top,
         VIDEO_SCALE_PACK(e->width, (5 + e->visible) * row), dims, panel, NULL);
   ozone_home_text_aligned(ozone, dims, msg_hash_to_str(e->advanced
            ? MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT : OZ_CLASSIC_EDIT),
         e->x + pad, e->top + row / 2, e->width - 2 * pad - 2 * row, 0xffffffff, true, true);
   if ((unsigned)e->visible < n)
   {
      if (e->first)
         ozone_home_text(ozone, dims, "<", w - 3 * row / 2, e->top + row / 2, row, 0xffffffff, true);
      if (e->first + e->visible < n)
         ozone_home_text(ozone, dims, ">", w - row / 2, e->top + row / 2, row, 0xffffffff, true);
   }
   ozone_home_text_aligned(ozone, dims, msg_hash_to_str(e->advanced
            ? MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_MENU : MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_HINT),
         e->x + pad, e->top + row * 3 / 2, e->width - 2 * pad, 0xccccccff, false, true);
   gfx_display_draw_quad(disp, userdata, dims, e->x + pad, e->top + (2 + e->visible) * row,
         VIDEO_SCALE_PACK(MAX(1, e->width - 2 * pad), 1), dims, highlight, NULL);
   for (i = 0; i < n + OZ_CLASSIC_ACTIONS; i++)
   {
      int x = e->x, width = e->width, y;
      uint32_t color = 0xffffffff;
      if (i < n)
      {
         if (i < e->first || i >= e->first + e->visible)
            continue;
         y = (2 + (int)(i - e->first)) * row;
      }
      else
      {
         width /= 2;
         x += ((i - n) % 2) * width;
         y = (2 + e->visible + (i - n) / 2) * row;
         if ((i - n == OZ_CLASSIC_UNDO && !e->at) ||
             (i - n == OZ_CLASSIC_REDO && e->at == e->last))
            color = 0x888888ff;
      }
      y += e->top;
      if (i == e->selection)
      {
         gfx_display_draw_quad(disp, userdata, dims, x, y,
               VIDEO_SCALE_PACK(width, row), dims, highlight, NULL);
         gfx_display_draw_quad(disp, userdata, dims, x, y,
               VIDEO_SCALE_PACK(MAX(2, pad / 3), row), dims,
               ozone->theme_dynamic.cursor_border, NULL);
      }
      y += row / 2;
      if (i < n)
      {
         int right = x + width;
         if (e->advanced)
         {
            char value[16];
            snprintf(value, sizeof(value), "%u%%", s->scale[i]);
            ozone_home_text_aligned(ozone, dims, msg_hash_to_str(fields[i]),
                  x + pad, y, width - 4 * row - pad, color, portrait, true);
            ozone_home_text(ozone, dims, value, right - 3 * row, y, 2 * row, color, portrait);
         }
         else
         {
            unsigned key = s->order[e->slots[i]];
            bool hidden = (s->hidden & (1u << key)) != 0;
            uintptr_t icon = GFX_SURFACE_HANDLE(ozone->icons_textures[hidden
                  ? OZONE_ENTRIES_ICONS_TEXTURE_CLOSE : OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK]);
            if (icon)
            {
               gfx_display_blend_begin(disp->dispctx, userdata);
               ozone_draw_icon(disp, userdata, dims, row / 2, row / 2, icon,
                     x + pad, y - row / 4, 0, 1, ink, matrix);
               gfx_display_blend_end(disp->dispctx, userdata);
            }
            else
               ozone_home_text(ozone, dims, hidden ? "-" : "+", x + row / 2, y, row, color, true);
            ozone_home_text_aligned(ozone, dims, e->labels[key], x + row, y,
                  width - 3 * row, hidden ? 0x999999ff : color, portrait, true);
         }
         if (e->advanced || i)
            ozone_home_text(ozone, dims, e->advanced ? "-" : "<", right - 3 * row / 2, y, row, color, true);
         if (e->advanced || i + 1 < n)
            ozone_home_text(ozone, dims, e->advanced ? "+" : ">", right - row / 2, y, row, color, true);
      }
      else
         ozone_home_text(ozone, dims, msg_hash_to_str(i == n && e->advanced
                  ? OZ_CLASSIC_EDIT : actions[i - n]), x + width / 2, y, width - 2 * pad, color, portrait);
   }
   font_flush(dims, &ozone->fonts.footer);
   font_flush(dims, &ozone->fonts.entries_label);
}
