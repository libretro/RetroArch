#define OZ_CLASSIC_EDIT MENU_ENUM_LABEL_VALUE_OZONE_EDIT_CLASSIC

static bool ozone_classic_marked(const menu_rows_t *rows)
{
   return menu_main_row(rows, OZ_CLASSIC_EDIT) >= 0;
}

/* Home dispatches against the complete main list. Rebuild that list before
 * switching back or applying an edit, without pushing a second stack frame. */
static void ozone_classic_update(ozone_handle_t *ozone,
      struct menu_state *menu, settings_t *settings)
{
   menu_main_editor_t *e = &ozone->classic_editor;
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
      menu_main_read(e->history, settings, false);
      menu_main_arrange(e, rows);
      marked = true;
      menu_main_index(e);
      if (e->refresh)
         menu->selection_ptr = menu_main_row(rows, OZ_CLASSIC_EDIT);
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
   menu_main_editor_t *e = &ozone->classic_editor;
   const menu_main_state_t *s = &e->history[e->at];
   enum msg_hash_enums title = e->save_layout ? MSG_OZONE_EDIT_LAYOUT : OZ_CLASSIC_EDIT;
   unsigned i, n = menu_main_fields(e);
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
            ? MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT : title),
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
   for (i = 0; i < n + MENU_MAIN_ACTIONS; i++)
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
         if ((i - n == MENU_MAIN_UNDO && !e->at) ||
             (i - n == MENU_MAIN_REDO && e->at == e->last))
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
                  ? title : actions[i - n]), x + width / 2, y, width - 2 * pad, color, portrait);
   }
   font_flush(dims, &ozone->fonts.footer);
   font_flush(dims, &ozone->fonts.entries_label);
}
