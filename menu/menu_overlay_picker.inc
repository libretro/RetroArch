/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The same rectangles drive focus, pointer input and rendering. */
struct canvas_pick_key
{
   int x, y, w, h;
   unsigned id;
};

/* Stable sequence IDs: pad, directional combinations, hotkeys, keyboard. */
static const unsigned canvas_pick_first[] = { 0, 12, 20, 26, ARRAY_SIZE(canvas_sequence_buttons) };
#define CANVAS_PICK_CAPACITY (ARRAY_SIZE(canvas_sequence_buttons) - 26)

static unsigned overlay_canvas_picker_keys(unsigned tab, int w, int h,
      struct canvas_pick_key *keys)
{
   /* Physical positions in a 1000 x 520 RetroPad. */
   static const unsigned pad[][5] = {
      { 0, 882, 264, 86, 86 }, { 1, 792, 354, 86, 86 },
      { 2, 792, 174, 86, 86 }, { 3, 702, 264, 86, 86 },
      { 4, 188, 107, 200, 57 }, { 5, 812, 107, 200, 57 },
      { 6, 188, 39, 170, 55 }, { 7, 812, 39, 170, 55 },
      { 8, 356, 420, 116, 100 }, { 9, 644, 420, 116, 100 },
      { 10, 428, 258, 124, 54 }, { 11, 572, 258, 124, 54 },
      { 13, 208, 178, 86, 82 }, { 15, 122, 264, 82, 86 },
      { 16, 294, 264, 82, 86 }, { 18, 208, 350, 86, 82 }
   };
   unsigned i, n = tab ? canvas_pick_first[tab+1]-canvas_pick_first[tab] : ARRAY_SIZE(pad);
   int width = MIN(w, h*14/10);
   int height = width*52/100;
   for (i = 0; i < n; i++)
   {
      struct canvas_pick_key *k = &keys[i];
      if (!tab)
      {
         k->id = pad[i][0];
         k->x = (w-width)/2 + width*pad[i][1]/1000;
         k->y = (h-height)/2 + height*pad[i][2]/520;
         k->w = MAX(1, width*pad[i][3]/1000);
         k->h = MAX(1, height*pad[i][4]/520);
      }
      else
      {
         int cols = tab == 3 ? 10 : 3;
         int rows = tab == 3 ? 5 : tab == 2 ? 2 : 3;
         int cell = (int)i + (tab == 1 && i >= 4);
         int dx = (tab == 1 ? MIN(w*9/10,h*7/10) : w*96/100)/cols;
         int dy = tab == 1 ? dx : (h*68/100)/rows;
         k->id = canvas_pick_first[tab]+i;
         k->x = (w-cols*dx)/2 + (cell%cols)*dx + dx/2;
         k->y = (h-rows*dy)/2 + (cell/cols)*dy + dy/2;
         k->w = MAX(1, dx*93/100);
         k->h = MAX(1, dy*90/100);
      }
   }
   return n;
}

static void overlay_canvas_picker_open(struct canvas_repeat *r)
{
   unsigned id = overlay_canvas_binding_id(r->custom.buttons[r->cell]);
   r->picking = true;
   r->pick_tabs = false;
   r->pick_tab = 0;
   while (r->pick_tab < 3 && id >= canvas_pick_first[r->pick_tab+1])
      r->pick_tab++;
   r->pick_key = id - canvas_pick_first[r->pick_tab];
}

/* Picker IDs are stored in preset order. The live input mask uses the
 * libretro joypad order, including both components of each diagonal. */
static unsigned overlay_canvas_picker_mask(unsigned id)
{
   static const unsigned masks[] = {
      1u<<8, 1u, 1u<<9, 1u<<1, 1u<<10, 1u<<11, 1u<<12, 1u<<13,
      1u<<14, 1u<<15, 1u<<2, 1u<<3, 0x50, 0x10, 0x90, 0x40, 0x80, 0x60, 0x20, 0xa0
   };
   return id < ARRAY_SIZE(masks) ? masks[id] : 0;
}

static void overlay_canvas_binding_open(unsigned index)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   struct overlay_lab_binding lab;
   unsigned id;
   memset(r, 0, sizeof(*r));
   r->direct = true;
   overlay_editor_value(index, OVERLAY_EDIT_BINDING, r->binding, sizeof(r->binding));
   overlay_editor_lab_binding(index, &lab);
   r->selected_mask = lab.mask;
   id = overlay_canvas_binding_id(r->binding);
   if (strcmp(r->binding, canvas_sequence_buttons[id]) && lab.mask)
   {
      r->combine = true;
      for (id = 0; id < 20; id++)
         if (overlay_canvas_picker_mask(id) & lab.mask)
            break;
   }
   r->custom.buttons[0] = canvas_sequence_buttons[id];
   overlay_canvas_picker_open(r);
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_binding_choose(struct canvas_repeat *r, unsigned id)
{
   unsigned mask = overlay_canvas_picker_mask(id);
   if (r->combine && mask)
   {
      unsigned i;
      if ((r->selected_mask & mask) == mask)
         r->selected_mask &= ~mask;
      else
         r->selected_mask |= mask;
      r->binding[0] = 0;
      for (i = 0; i < 20; i++)
      {
         unsigned bit = overlay_canvas_picker_mask(i);
         if ((bit & (bit-1)) || !(r->selected_mask & bit))
            continue;
         {
            size_t len = strlen(r->binding);
            snprintf(r->binding+len, sizeof(r->binding)-len, "%s%s",
                  len ? "|" : "", canvas_sequence_buttons[i]);
         }
      }
   }
   else
   {
      r->combine = false;
      r->selected_mask = mask;
      snprintf(r->binding, sizeof(r->binding), "%s", canvas_sequence_buttons[id]);
   }
   r->changed = true;
}

static void overlay_canvas_picker_input(struct canvas_repeat *r,
      enum menu_action action, bool press, bool apply, bool cancel,
      int x, int y, int w, int h)
{
   struct canvas_pick_key keys[CANVAS_PICK_CAPACITY];
   unsigned i, n = overlay_canvas_picker_keys(r->pick_tab, w, h, keys);
   if (cancel)
   {
      r->picking = false;
      return;
   }
   if (press)
   {
      if (x < 0 || x >= w || y < 0 || y >= h)
         return;
      if (y < h/8)
      {
         unsigned slot = (unsigned)x*5/w;
         if (!slot)
            r->picking = false;
         else
         {
            r->pick_tab = slot-1;
            r->pick_key = 0;
            r->pick_tabs = false;
         }
         return;
      }
      for (i = 0; i < n; i++)
         if (abs(keys[i].x-x) <= keys[i].w/2 && abs(keys[i].y-y) <= keys[i].h/2)
            break;
      if (i == n)
         return;
      r->pick_key = i;
      r->pick_tabs = false;
      apply = true;
   }
   if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN ||
         (r->pick_tabs && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)))
   {
      bool next = action == MENU_ACTION_SCROLL_DOWN || action == MENU_ACTION_RIGHT;
      r->pick_tab = (r->pick_tab + (next ? 1 : 3))%4;
      r->pick_key = 0;
      return;
   }
   if (r->pick_tabs)
   {
      if (apply || action == MENU_ACTION_DOWN)
         r->pick_tabs = false;
      return;
   }
   if (apply)
   {
      if (r->direct)
         overlay_canvas_binding_choose(r, keys[r->pick_key].id);
      else
      {
         r->custom.buttons[r->cell] = canvas_sequence_buttons[keys[r->pick_key].id];
         r->picking = false;
      }
   }
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN ||
            action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      bool horizontal = action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT;
      int sign = action == MENU_ACTION_LEFT || action == MENU_ACTION_UP ? -1 : 1;
      const struct canvas_pick_key *from = &keys[r->pick_key];
      int best = 0;
      for (i = 0; i < n; i++)
      {
         int dx = keys[i].x-from->x, dy = keys[i].y-from->y;
         int along = sign*(horizontal ? dx : dy);
         int across = abs(horizontal ? dy : dx);
         int score = along + 2*across;
         if (along > 0 && across <= along*2 && (!best || score < best))
         {
            best = score;
            r->pick_key = i;
         }
      }
      if (!best && action == MENU_ACTION_UP)
         r->pick_tabs = true;
      else if (!best && action == MENU_ACTION_DOWN && r->direct)
         r->footer = true;
   }
}

/* Poll the same physical keyboard state as the menu bind screen.
 * Mapped keyboard bits in legend_held must not become pad assignments. */
static unsigned overlay_canvas_first_key(const uint32_t *keys)
{
   unsigned i;
   for (i = 0; i < (RETROK_LAST+31)/32; i++)
      if (keys[i])
      {
         unsigned bit;
         for (bit = 0; bit < 32; bit++)
            if (keys[i] & (1u << bit))
               return 32*i+bit;
      }
   return 0;
}

static unsigned overlay_canvas_capture_key(void)
{
   uint32_t keys[(RETROK_LAST+31)/32] = {0};
   if (!input_driver_has_device_state())
      return 0;
   input_driver_bind_capture_keys(0, keys);
   return overlay_canvas_first_key(keys);
}

static unsigned overlay_canvas_capture_id(unsigned key)
{
   unsigned i;
   for (i = canvas_pick_first[3]; i < ARRAY_SIZE(canvas_sequence_buttons); i++)
   {
      const char *name = canvas_sequence_buttons[i] + sizeof("retrok_")-1;
      if ((unsigned)input_config_translate_str_to_rk(name, strlen(name)) == key)
         return i;
   }
   return 0;
}

static void overlay_canvas_capture_input(struct canvas_repeat *r,
      const struct menu_state *menu, bool pointer_cancel)
{
   unsigned pad = menu->legend_held[0] & 0xffff;
   unsigned key = overlay_canvas_capture_key();
   retro_time_t now = menu->current_time_us;
   if (pointer_cancel || now >= r->capture_until ||
         (r->capture_ready && key == RETROK_ESCAPE))
   {
      overlay_canvas_capture_end(r);
      return;
   }
   r->seconds = (unsigned)((r->capture_until-now+999999)/1000000);
   if (!r->capture_ready)
   {
      r->capture_ready = !key && !pad && !overlay_canvas.pressed;
      return;
   }
   if (key || pad)
   {
      if (r->capture_key)
         return;
      if (key && !r->capture_mask)
      {
         r->capture_key = overlay_canvas_capture_id(key);
         r->capture_invalid = !r->capture_key;
      }
      else if (pad)
      {
         r->capture_invalid = false;
         if (!r->combine)
         {
            if (!r->capture_mask)
               r->capture_mask = pad & (0u-pad);
         }
         else if ((pad & r->capture_mask) == r->capture_mask)
            r->capture_mask = pad;
      }
      return;
   }
   if (r->capture_key || r->capture_mask)
   {
      unsigned i, focus = r->capture_key;
      /* Replace the draft only on release, so the captured button never
       * doubles as navigation, Back or Apply. */
      r->selected_mask = 0;
      if (r->capture_key)
         overlay_canvas_binding_choose(r, r->capture_key);
      else
         for (i = 0; i < canvas_pick_first[2]; i++)
         {
            unsigned bit = overlay_canvas_picker_mask(i);
            if (!(bit & (bit-1)) && (bit & r->capture_mask))
            {
               if (!r->selected_mask)
                  focus = i;
               overlay_canvas_binding_choose(r, i);
            }
         }
      if (!r->batch_count)
      {
         r->custom.buttons[0] = canvas_sequence_buttons[focus];
         overlay_canvas_picker_open(r);
         r->tool = 4;
      }
      overlay_canvas_capture_end(r);
   }
}

static void overlay_canvas_capture_begin(struct canvas_repeat *r,
      const struct menu_state *menu_st, bool down)
{
   r->capture_key = r->capture_mask = 0;
   r->capture_invalid = false;
   r->capture_ready = !down && !(menu_st->legend_held[0] & 0xffff) && !overlay_canvas_capture_key();
   r->seconds = 10;
   r->capture_until = menu_st->current_time_us + 10000000;
   r->pick_tab = r->pick_key = 0;
   input_driver_set_keyboard_mapping_blocked(true);
}

static void overlay_canvas_binding_input(struct menu_state *menu_st,
      enum menu_action action, bool press, bool down, bool right,
      int x, int y, int w, int h)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   bool cancel = right || action == MENU_ACTION_CANCEL;
   bool apply = !down && action == MENU_ACTION_OK;
   uint32_t sources = menu_st->legend_held[0];
   unsigned held = (sources | (sources >> 16)) & 0xffff;
   if (r->capture_until)
      overlay_canvas_capture_input(r, menu_st, right || (press && y < h/8));
   else if (r->test_until)
   {
      /* Ignore navigation while sampling the pad, including OK and Back.
       * A timed return keeps every button available for testing. */
      retro_time_t remain = r->test_until - menu_st->current_time_us;
      unsigned seconds = remain > 0 ? (unsigned)((remain+999999)/1000000) : 0;
      if (right || !seconds || (press && y < h/8) ||
            (action == MENU_ACTION_CANCEL && !held))
      {
         r->test_until = 0;
         r->held_mask = 0;
      }
      else
      {
         if (down)
         {
            struct canvas_pick_key keys[CANVAS_PICK_CAPACITY];
            unsigned i, n = overlay_canvas_picker_keys(0, w, h, keys);
            bool second = overlay_canvas.second_down &&
                  menu_st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
            int sx = VIDEO_POS_X(overlay_canvas.second_pos);
            int sy = VIDEO_POS_Y(overlay_canvas.second_pos);
            for (i = 0; i < n; i++)
            {
               const struct canvas_pick_key *k = &keys[i];
               if ((abs(k->x-x) <= k->w/2 && abs(k->y-y) <= k->h/2) ||
                     (second && abs(k->x-sx) <= k->w/2 && abs(k->y-sy) <= k->h/2))
                  held |= overlay_canvas_picker_mask(k->id);
            }
         }
         if (r->seconds == seconds && r->held_mask == held)
            return;
         r->seconds = seconds;
         r->held_mask = held;
      }
   }
   else
   {
      if (!press && !cancel && action == MENU_ACTION_NOOP)
         return;
      if (press)
      {
         r->footer = y >= h*7/8 && x >= 0 && x < w;
         if (r->footer)
         {
            r->pick_tabs = false;
            r->tool = (unsigned)x*5/w;
            apply = true;
         }
      }
      if (cancel)
         r->picking = false;
      else if (!r->footer)
         overlay_canvas_picker_input(r, action, press, apply, false, x, y, w, h);
      else if (action == MENU_ACTION_UP)
         r->footer = false;
      else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         r->tool = (r->tool + (action == MENU_ACTION_LEFT ? 4 : 1)) % 5;
      else if (apply)
      {
         unsigned index = *overlay_canvas.selection;
         if (!r->tool)
         {
            struct canvas_context *ctx = &overlay_canvas.context;
            r->direct = r->picking = false;
            ctx->bindings = false;
            overlay_canvas_tool_action(menu_st, VIDEO_SCALE_PACK(w,h),
                  MSG_OVERLAY_EDIT_MORE_BINDS, MENU_ACTION_OK);
            return;
         }
         if (r->tool == 1)
         {
            r->combine = !r->combine;
            r->footer = false;
            if (r->combine && r->pick_tab > 1)
               r->pick_tab = r->pick_key = 0;
         }
         else if (r->tool == 2 && r->selected_mask)
         {
            r->seconds = 6;
            r->test_until = menu_st->current_time_us + 6000000;
            r->pick_tab = r->pick_key = 0;
            r->held_mask = 0;
         }
         else if (r->tool == 3)
         {
            overlay_canvas_capture_begin(r, menu_st, down);
         }
         else if (r->tool == 4 && *r->binding)
         {
            if (!r->changed)
               r->picking = false;
            else if (overlay_editor_bind_named(index, r->binding))
            {
               r->direct = r->picking = false;
               overlay_canvas_inserted(menu_st, index, true);
               overlay_canvas.pressed = down;
               return;
            }
            else
               overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
         }
      }
      if (!r->picking)
         r->direct = false;
   }
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

/* Only the legend changes. Keep the picker IDs and saved binding tokens
 * in RetroPad order regardless of the controller family. */
static const char *overlay_canvas_button_caption(unsigned id, unsigned style)
{
   static const unsigned positions[] = {
      RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y,
      RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
      RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
      RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_R3,
      RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START
   };
   if (id < ARRAY_SIZE(positions) && style && style < OVERLAY_BUTTONS_AUTO)
   {
      unsigned family = style == OVERLAY_BUTTONS_XBOX ? MENU_BUTTONS_XBOX :
            style == OVERLAY_BUTTONS_PLAYSTATION ? MENU_BUTTONS_PLAYSTATION : MENU_BUTTONS_NINTENDO;
      const char *name = menu_button_default_label(positions[id], family);
      if (name && *name)
         return name;
   }
   return canvas_sequence_captions[id];
}

static bool overlay_canvas_face_symbol(void *ctx, unsigned dims, menu_grid_rect_t rect,
      unsigned style, unsigned id, int x, int y, int size, uint32_t color)
{
   static const enum menu_button_symbol symbols[] = {
      MENU_SYMBOL_CIRCLE, MENU_SYMBOL_CROSS, MENU_SYMBOL_TRIANGLE, MENU_SYMBOL_SQUARE
   };
   const uint8_t *pixels;
   int row, col;
   if (style != OVERLAY_BUTTONS_PLAYSTATION || id >= ARRAY_SIZE(symbols) || size < 6)
      return false;
   pixels = menu_button_pixels(symbols[id]);
   if (!pixels)
      return false;
   for (row = 0; row < 6; row++)
      for (col = 0; col < 6; col++)
         if (pixels[row] & (1u << col))
            rect(ctx, dims, x-size/2+col*size/6, y-size/2+row*size/6,
                  (col+1)*size/6-col*size/6, (row+1)*size/6-row*size/6, color);
   return true;
}

static void overlay_canvas_round_button(void *ctx, unsigned dims,
      menu_grid_rect_t rect, int x, int y, int radius, uint32_t color)
{
   int j, steps = MIN(radius, 8);
   for (j = -steps; j < steps; j++)
   {
      float t = (j+0.5f)/steps;
      int half = MAX(1, (int)(radius*sqrtf(1-t*t)));
      int top = (j+steps)*radius/steps;
      int bottom = (j+steps+1)*radius/steps;
      rect(ctx, dims, x-half, y-radius+top, 2*half, bottom-top, color);
   }
}

/* The canvas only has rectangle and text callbacks on some drivers.
 * Lay out a chord as a single centered run, with no texture dependency. */
static void overlay_canvas_binding_glyphs(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, unsigned style, int cx, int cy,
      int width, int height, const char *binding, uint32_t ink)
{
   struct binding_cap
   {
      const char *caption;
      int units;
      unsigned id;
      bool round, key;
   } caps[16];
   char text[96];
   int count = 0, total = 0, i, size, x, left, used = 0;
   char *part;
   if (width < 1 || height < 1)
      return;
   if (!*binding || !strcmp(binding, "nul"))
   {
      const char *none = msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_UNBOUND);
      label(ctx, dims, cx, cy, MAX(1, MIN(height/2, width/((int)strlen(none)+1))), none, ink);
      return;
   }
   snprintf(text, sizeof(text), "%s", binding);
   part = text;
   while (part && *part && count < 16)
   {
      struct binding_cap *cap = &caps[count];
      char *next = strchr(part, '|');
      unsigned id;
      if (next)
         *next++ = 0;
      id = overlay_canvas_binding_id(part);
      cap->id = id;
      cap->key = !strncmp(part, "retrok_", 7);
      cap->round = id < 4 && !strcmp(canvas_sequence_buttons[id], part);
      if (!strcmp(canvas_sequence_buttons[id], part))
         cap->caption = overlay_canvas_button_caption(id, style);
      else if (cap->key && part[7])
      {
         char *c;
         for (c = part+7; *c; c++)
            if (*c >= 'a' && *c <= 'z')
               *c -= 'a'-'A';
         cap->caption = part+7;
      }
      else
         cap->caption = part;
      cap->units = cap->round ? 4 : MAX(5, 2+(int)strlen(cap->caption)*2);
      total += cap->units + (count ? 3 : 0);
      count++;
      part = next;
   }
   if (!total)
      return;
   size = MIN(height, width*4/total);
   if (size < 2)
   {
      char compact[96];
      size_t used_chars = 0;
      for (i = 0; i < count && used_chars+1 < sizeof(compact); i++)
      {
         snprintf(compact+used_chars, sizeof(compact)-used_chars,
               "%s%s", i ? "+" : "", caps[i].caption);
         used_chars = strlen(compact);
      }
      label(ctx, dims, cx, cy, MAX(1, MIN(height, width/((int)used_chars+1))), compact, ink);
      return;
   }
   left = cx-total*size/8;
   x = left;
   for (i = 0; i < count; i++)
   {
      const struct binding_cap *cap = &caps[i];
      int end, mid, top = cy-size/2;
      if (i)
      {
         used += 3;
         end = left+used*size/4;
         label(ctx, dims, (x+end)/2, cy, MAX(1,size/2), "+", 0xffffffff);
         x = end;
      }
      used += cap->units;
      end = left+used*size/4;
      mid = (x+end)/2;
      if (cap->round)
         overlay_canvas_round_button(ctx, dims, rect, mid, cy, size/2, ink);
      else
      {
         rect(ctx, dims, x, top, end-x, size, ink);
         if (cap->key && size >= 6)
         {
            int edge = MAX(1, size/12);
            rect(ctx, dims, x+edge, top+edge, end-x-2*edge, size-3*edge, 0xff172332);
         }
      }
      if (!cap->round || !overlay_canvas_face_symbol(ctx, dims, rect, style,
               cap->id, mid, cy, size*3/5, 0xff101418))
         label(ctx, dims, mid, cy, MAX(1, MIN(size/2, (end-x)/MAX(1,(int)strlen(cap->caption)))),
               cap->caption, cap->key && size >= 6 ? ink : 0xff101418);
      x = end;
   }
}

static void overlay_canvas_style_selector_input(enum menu_action action,
      bool down, bool right, int x, int y, int w, int h)
{
   bool press = down && !overlay_canvas.pressed;
   unsigned focus = overlay_canvas.style_focus;
   bool accept = !down && action == MENU_ACTION_OK;
   overlay_canvas.pressed = down;
   if (right || action == MENU_ACTION_CANCEL)
      focus = 0;
   else if (press && x >= 0 && x < w && y >= 0 && y < h)
   {
      int top = h * 9 / 20;
      if (y >= top)
         focus = ((y - top + 1) * OVERLAY_BUTTONS_LAST - 1) / (h - top) + 1;
      else if (y < h / 10)
      {
         if (x < w / 5)
            focus = 0;
         else if (x >= w * 4 / 5)
            accept = true;
      }
   }
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_LEFT)
      focus = focus == 1 ? OVERLAY_BUTTONS_LAST : focus-1;
   else if (action == MENU_ACTION_DOWN || action == MENU_ACTION_RIGHT)
      focus = focus % OVERLAY_BUTTONS_LAST + 1;
   if (accept && focus)
   {
      settings_t *settings = config_get_ptr();
      if (overlay_canvas.style_scope != MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE)
      {
         unsigned style = focus == OVERLAY_BUTTONS_AUTO + 1 ? 0 : focus;
         bool ok = overlay_canvas.style_scope == MSG_OVERLAY_EDIT_CONTROL_STYLE
               ? overlay_editor_set_control_style(*overlay_canvas.selection, style)
               : overlay_canvas.style_scope == MSG_OVERLAY_EDIT_PAGE_STYLE
               ? overlay_editor_set_page_style(style) : overlay_editor_set_layout_style(style);
         if (!ok)
         {
            overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
            return;
         }
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
      else if (settings->uints.input_overlay_editor_button_style != focus-1)
         configuration_set_uint(settings, settings->uints.input_overlay_editor_button_style, focus-1);
      focus = 0;
   }
   if (!overlay_canvas.bank->refresh && focus == overlay_canvas.style_focus &&
         overlay_canvas.bank->preview_style == overlay_canvas_auto_style(menu_state_get_ptr()))
      return;
   overlay_canvas.style_focus = focus;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_style_page(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_span_t blend, const struct canvas_frame *frame,
      int top, int bottom)
{
   int w = VIDEO_SCALE_W(dims), h = bottom - top;
   int x, y;
   unsigned i;
   if (w < 1 || h < 1)
      return;
   if (frame->aspect > 0)
   {
      w = MIN(w, MAX(1, (int)(h * frame->aspect + 0.5f)));
      h = MIN(h, MAX(1, (int)(w / frame->aspect + 0.5f)));
   }
   x = (VIDEO_SCALE_W(dims) - w) / 2;
   y = top + (bottom - top - h) / 2;
   rect(ctx, dims, x, y, w, h, frame->light ? 0xffe6e2d7u : 0xff293440u);
   for (i = 0; i < frame->count; i++)
   {
      const struct canvas_control *c = &frame->controls[i];
      const float *v = c->bounds;
      float crop[4], a = v[2] * c->scale, b = v[3] * c->scale;
      int l, r, t, d;
      if (c->hidden || (!c->texture && !c->software) || a <= 0 || b <= 0 ||
            v[0]+a <= 0 || v[0]-a >= 1 || v[1]+b <= 0 || v[1]-b >= 1)
         continue;
      l = (int)(MAX(0.0f, v[0]-a) * w);
      r = (int)(MIN(1.0f, v[0]+a) * w);
      t = (int)(MAX(0.0f, v[1]-b) * h);
      d = (int)(MIN(1.0f, v[1]+b) * h);
      crop[0] = MAX(0.0f, (a-v[0]) / (2*a));
      crop[1] = MAX(0.0f, (b-v[1]) / (2*b));
      crop[2] = MIN(1.0f, (1-v[0]+a) / (2*a));
      crop[3] = MIN(1.0f, (1-v[1]+b) / (2*b));
      overlay_canvas_sprite(ctx, dims, rect, blend, crop, c,
            x+l, y+t, r-l, d-t);
      if (frame->style_scope == MSG_OVERLAY_EDIT_CONTROL_STYLE && i == frame->selected)
      {
         rect(ctx, dims, x+l, y+t, r-l, 1, 0xff48dacc);
         rect(ctx, dims, x+l, y+d-1, r-l, 1, 0xff48dacc);
         rect(ctx, dims, x+l, y+t, 1, d-t, 0xff48dacc);
         rect(ctx, dims, x+r-1, y+t, 1, d-t, 0xff48dacc);
      }
   }
}

static void overlay_canvas_style_selector_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend,
      const struct canvas_frame *frame)
{
   static const enum msg_hash_enums names[] = {
      MENU_ENUM_LABEL_VALUE_RETROPAD, MENU_ENUM_LABEL_VALUE_PIX16_BUTTONS_XBOX,
      MENU_ENUM_LABEL_VALUE_PIX16_BUTTONS_PLAYSTATION, MENU_ENUM_LABEL_VALUE_PIX16_BUTTONS_NINTENDO,
      MENU_ENUM_LABEL_VALUE_AUTO
   };
   static const float full[] = {0, 0, 1, 1};
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int rows = OVERLAY_BUTTONS_LAST;
   int list = h * 9 / 20;
   int font = MAX(1, MIN(w/60, (h-list)/(rows*4)));
   unsigned i;
   rect(ctx, dims, 0, 0, w, h, 0xff101418);
   label(ctx, dims, w/10, h/20, font,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xff48dacc);
   label(ctx, dims, w/2, h/20, font,
         msg_hash_to_str(frame->style_scope), 0xffffffff);
   label(ctx, dims, w*9/10, h/20, font,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_OK), 0xff48dacc);
   overlay_canvas_style_page(ctx, dims, rect, blend, frame, h/10, list);
   for (i = 0; i < OVERLAY_BUTTONS_LAST; i++)
   {
      int top = list + i*(h-list)/rows, bottom = list + (i+1)*(h-list)/rows;
      int mid = (top+bottom)/2, height = bottom-top;
      int size = MIN(height*2/5, w/19);
      bool focus = i+1 == frame->style_focus;
      bool current = i == frame->style_current;
      unsigned style = i == OVERLAY_BUTTONS_AUTO ? frame->style_auto : i;
      uint32_t ink = focus ? 0xff48dacc : 0xffc7d2de;
      int j;
      rect(ctx, dims, 0, top, w, height, focus ? 0xff204957 : i%2 ? 0xff1c222b : 0xff222a33);
      if (focus)
         rect(ctx, dims, 0, top, MAX(1,w/160), height, ink);
      if (current)
         label(ctx, dims, w/24, mid, font, "*", 0xffffce54);
      label(ctx, dims, w/6, i == OVERLAY_BUTTONS_AUTO ? mid-font/2 : mid,
            font, msg_hash_to_str(i != OVERLAY_BUTTONS_AUTO ? names[i] :
                  frame->style_scope == MSG_OVERLAY_EDIT_CONTROL_STYLE ? MSG_OVERLAY_EDIT_USE_PAGE :
                  frame->style_scope == MSG_OVERLAY_EDIT_PAGE_STYLE ? MSG_OVERLAY_EDIT_USE_LAYOUT :
                  frame->style_scope == MSG_OVERLAY_EDIT_LAYOUT_STYLE ? MSG_OVERLAY_EDIT_USE_GLOBAL :
                  names[i]), ink);
      if (i == OVERLAY_BUTTONS_AUTO)
      {
         label(ctx, dims, w/6, mid+font, MAX(1,font*3/4),
               msg_hash_to_str(frame->original_art ? MSG_OVERLAY_EDIT_TRACE_ORIGINAL
                  : names[style]), 0xffffffff);
         if (frame->original_art)
            continue;
      }
      for (j = 0; j < (int)ARRAY_SIZE(overlay_button_marks); j++)
      {
         int x = j < 4 ? w*7/20 + (j == 0 ? -size : j == 3 ? size : 0) :
               j < 8 ? w*(j%2 ? 62 : 52)/100 : w*(j == 8 ? 75 : 91)/100;
         int y = j < 4 ? mid + (j == 1 ? -size*2/3 : j == 2 ? size*2/3 : 0) :
               j < 8 ? mid + (j < 6 ? -height/5 : height/5) : mid;
         const struct canvas_control *tile =
               &frame->marks[style * ARRAY_SIZE(overlay_button_marks) + j];
         int a = j < 4 ? size : j < 8 ? MIN(w/12, height/2) : MIN(w/7, height);
         int b = j < 4 ? size : j < 8 ? MIN(a, height/3) : MIN(a*2/3, height/2);
         if (tile->texture || tile->software)
            overlay_canvas_sprite(ctx, dims, rect, blend, full, tile,
                  x-a/2, y-b/2, a, b);
         else
            overlay_canvas_binding_glyphs(ctx, dims, rect, label, style, x, y,
                  a, b, overlay_button_marks[j].binding, ink);
      }
   }
}

static void overlay_canvas_mask_binding(unsigned mask, char *out, size_t size)
{
   unsigned i;
   *out = 0;
   for (i = 0; i < canvas_pick_first[2]; i++)
   {
      unsigned bit = overlay_canvas_picker_mask(i);
      if (!(bit & (bit-1)) && (bit & mask))
      {
         size_t len = strlen(out);
         snprintf(out+len, size-len, "%s%s", len ? "|" : "", canvas_sequence_buttons[i]);
      }
   }
}

static const char *overlay_canvas_capture_caption(const struct canvas_repeat *r,
      char *out, size_t size)
{
   if (r->capture_key)
      return canvas_sequence_buttons[r->capture_key];
   overlay_canvas_mask_binding(r->capture_mask, out, size);
   return out;
}

static void overlay_canvas_picker_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_repeat *r)
{
   static const enum msg_hash_enums tabs[] = {
      MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK,
      MENU_ENUM_LABEL_VALUE_RETROPAD, MSG_OVERLAY_EDIT_PICK_DIRECTIONS,
      MSG_OVERLAY_EDIT_PICK_HOTKEYS, MSG_OVERLAY_EDIT_PICK_KEYBOARD
   };
   struct canvas_pick_key keys[CANVAS_PICK_CAPACITY];
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int font = MAX(1, MIN(w/38, h/23));
   unsigned i, n = overlay_canvas_picker_keys(r->pick_tab, w, h, keys);
   unsigned current = overlay_canvas_binding_id(r->direct ? r->binding : r->custom.buttons[r->cell]);
   char text[96];
   uint32_t accent = 0xff48dacc;
   rect(ctx, dims, 0, 0, w, h, 0xff101820);
   if (w < 80 || h < 60)
      return;
   if (r->capture_until || r->test_until)
   {
      snprintf(text, sizeof(text), "%s   %u", msg_hash_to_str(r->capture_until ?
               MSG_OVERLAY_EDIT_PICK_CAPTURE : MSG_OVERLAY_EDIT_PICK_LIVE),
            r->seconds);
      label(ctx, dims, w/8, h/16, font,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xffffffff);
      label(ctx, dims, w/2, h/16, font, text, accent);
   }
   else for (i = 0; i < 5; i++)
   {
      const char *name = msg_hash_to_str(tabs[i]);
      bool active = i == r->pick_tab+1;
      rect(ctx, dims, i*w/5, 0, w/5, h/8, active ? 0xff204957 : 0xff1a2934);
      if (active)
         rect(ctx, dims, i*w/5, h/8-3, w/5, 3, accent);
      label(ctx, dims, (2*i+1)*w/10, h/16, MAX(1, MIN(font, (int)(w/5/MAX(1,strlen(name))))),
            name, active && r->pick_tabs ? 0xffffce64 : active ? accent : 0xffedf4fa);
   }
   if (!r->pick_tab)
   {
      int width = MIN(w, h*14/10), height = width*52/100;
      int left = (w-width)/2, top = (h-height)/2;
      /* Shoulder bridge and two stepped grips. */
      int j;
      rect(ctx, dims, left+width/6, top+height/4, width*2/3, height/2, 0xff293c4b);
      for (j = 0; j < 12; j++)
      {
         int inset = width*(j < 4 ? 6-j : 2)/100;
         int span = width*(j < 8 ? 35 : 35-(j-7)*3)/100;
         int y = top+height*(24+j*6)/100;
         rect(ctx, dims, left+inset, y, span, height*6/100+1, 0xff293c4b);
         rect(ctx, dims, left+width-inset-span, y, span, height*6/100+1, 0xff293c4b);
      }
   }
   for (i = 0; i < n; i++)
   {
      const struct canvas_pick_key *k = &keys[i];
      const char *name = overlay_canvas_button_caption(k->id, r->button_style);
      unsigned mask = overlay_canvas_picker_mask(k->id);
      bool focus = !r->test_until && !r->footer && !r->pick_tabs && i == r->pick_key;
      bool bound = r->direct ? (mask ? (r->selected_mask & mask) == mask :
            !strcmp(r->binding, canvas_sequence_buttons[k->id])) : current == k->id;
      unsigned live = r->capture_until ? r->capture_mask : r->held_mask;
      bool held = (r->capture_until || r->test_until) && mask && (live & mask) == mask;
      int x = k->x-k->w/2, y = k->y-k->h/2;
      int size = MIN(font, MIN(k->h/2, (int)(k->w/strlen(name))));
      uint32_t color = focus || held ? accent : bound ? 0xff895d24 : 0xff3a5061;
      if (!r->pick_tab && (i < 4 || i == 8 || i == 9))
         overlay_canvas_round_button(ctx, dims, rect, k->x, k->y, MIN(k->w,k->h)/2, color);
      else
         rect(ctx, dims, x, y, k->w, k->h, color);
      if (!overlay_canvas_face_symbol(ctx, dims, rect, r->button_style, k->id,
               k->x, k->y, MIN(k->w,k->h)*3/5, focus || held ? 0xff101820 : 0xffffffff))
         label(ctx, dims, k->x, k->y, MAX(1,size), name, focus || held ? 0xff101820 : 0xffffffff);
   }
   if (r->direct)
   {
      if (r->capture_until)
      {
         char binding[96];
         const char *prompt = msg_hash_to_str(!r->capture_ready ? MSG_INPUT_BIND_RELEASE :
                  r->capture_invalid ? MSG_OVERLAY_EDIT_PICK_UNSUPPORTED :
                  r->combine ? MSG_OVERLAY_EDIT_PICK_CHORD : MSG_OVERLAY_EDIT_PICK_LISTEN);
         if (r->capture_key || r->capture_mask)
            overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, w/2, h*15/16,
                  w*3/4, h/12, overlay_canvas_capture_caption(r, binding, sizeof(binding)), accent);
         else
            label(ctx, dims, w/2, h*15/16, MAX(1, MIN(font, (int)(w/MAX(1,strlen(prompt))))),
                  prompt, r->capture_invalid ? 0xffffce64 : accent);
      }
      else if (r->test_until)
      {
         bool matched = (r->held_mask & r->selected_mask) == r->selected_mask;
         label(ctx, dims, w/2, h*15/16, font, msg_hash_to_str(matched ?
               MSG_OVERLAY_EDIT_PICK_MATCH : MSG_OVERLAY_EDIT_PICK_HOLD),
               matched ? accent : 0xffedf4fa);
      }
      else
      {
         for (i = 0; i < 5; i++)
         {
            int span = w/5;
            const char *name = msg_hash_to_str(!i ? MSG_OVERLAY_EDIT_MORE_BINDS :
                  i == 1 ? (r->combine ? MSG_OVERLAY_EDIT_PICK_SINGLE :
                     MSG_OVERLAY_EDIT_PICK_COMBINE) :
                  i == 2 ? MSG_OVERLAY_EDIT_PICK_LIVE :
                  i == 3 ? MSG_OVERLAY_EDIT_PICK_CAPTURE : MSG_OVERLAY_EDIT_REPEAT_APPLY);
            bool active = r->footer && r->tool == i;
            bool disabled = (i == 2 && !r->selected_mask) || (i == 4 && !*r->binding);
            rect(ctx, dims, i*w/5, h*7/8, span, h/8, active ? 0xff204957 : 0xff1a2934);
            label(ctx, dims, (2*i+1)*w/10, i == 4 ? h*29/32 : h*15/16,
                  MAX(1, MIN(font, (int)(span/MAX(1,strlen(name))))), name,
                  disabled ? 0xff85939e : active ? accent :
                  i == 1 && r->combine ? 0xffffce64 : 0xffedf4fa);
            if (i == 4 && *r->binding)
               overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, 9*w/10, h*31/32,
                     span*9/10, h/20, r->binding, accent);
         }
      }
      return;
   }
   snprintf(text, sizeof(text), "%u / %u    %s    >    %s", r->cell+1, r->custom.count,
         overlay_canvas_button_caption(current, r->button_style),
         overlay_canvas_button_caption(keys[r->pick_key].id, r->button_style));
   label(ctx, dims, w/2, h*15/16, MAX(1, MIN(font, (int)(w/strlen(text)))), text, 0xffedf4fa);
}

/* Only the current target and caption cross into the render snapshot. */
static void overlay_canvas_batch_publish(void)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   if (r->batch_count && !r->testing)
   {
      char value[96];
      struct overlay_binding_edit *e = &overlay_canvas.bank->edits[r->batch_pos];
      const char *binding = *e->binding ? e->binding :
            overlay_editor_value(e->index, OVERLAY_EDIT_BINDING, value, sizeof(value));
      r->batch_active = e->index;
      if (r->conflict_options)
         binding = r->binding;
      else if (r->capture_until && (r->capture_key || r->capture_mask))
         binding = overlay_canvas_capture_caption(r, value, sizeof(value));
      snprintf(r->display_binding, sizeof(r->display_binding), "%s", binding);
      snprintf(r->batch_label, sizeof(r->batch_label), "%u/%u   #%u %s%s",
            r->batch_pos+1, r->batch_count, e->index+1, overlay_editor_control_label(e->index),
            *e->binding ? " *" : "");
   }
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static bool overlay_canvas_batch_scan(struct canvas_repeat *r);

static void overlay_canvas_batch_open(struct menu_state *menu_st, unsigned index, bool listen)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_repeat *r = &overlay_canvas.repeat;
   unsigned j;
   memset(r, 0, sizeof(*r));
   free(bank->edits);
   bank->edits = (struct overlay_binding_edit*)calloc(bank->count, sizeof(*bank->edits));
   if (!bank->binding_flags)
      bank->binding_flags = (unsigned char*)calloc(bank->count, 1);
   if (bank->binding_flags)
      memset(bank->binding_flags, 0, bank->count);
   if (bank->edits && bank->binding_flags)
      for (j = 0; j < bank->count; j++)
      {
         unsigned i = (index+j) % bank->count;
         if ((bank->marked_count > 1 && !bank->marked[i]) ||
               overlay_editor_hidden(i) || overlay_editor_locked(i) ||
               !overlay_editor_can_sequence(i))
            continue;
         bank->edits[r->batch_count++].index = i;
      }
   if (!bank->edits || !bank->binding_flags || (r->batch_count && !overlay_canvas_batch_scan(r)))
   {
      r->batch_count = 0;
      overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
   }
   else if (!r->batch_count)
      overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_BATCH_EMPTY);
   else
   {
      r->tool = 3;
      if (listen)
         overlay_canvas_capture_begin(r, menu_st, overlay_canvas.pressed);
   }
   overlay_canvas_batch_publish();
}

/* Chord order is immaterial. Compare whole tokens so a single button
 * does not collide with a chord that contains it. */
static bool overlay_canvas_same_binding(const char *a, const char *b)
{
   if (!strcmp(a, b))
      return true;
   if (!strchr(a, '|') || strlen(a) != strlen(b))
      return false;
   while (*a)
   {
      size_t len = strcspn(a, "|");
      const char *part = b;
      while (strcspn(part, "|") != len || strncmp(a, part, len))
      {
         part = strchr(part, '|');
         if (!part)
            return false;
         part++;
      }
      a += len;
      if (*a)
         a++;
   }
   return true;
}

static const char *overlay_canvas_batch_value(const struct overlay_binding_edit *edit,
      char *buf, size_t size)
{
   return *edit->binding ? edit->binding :
         overlay_editor_value(edit->index, OVERLAY_EDIT_BINDING, buf, size);
}

enum canvas_binding_flag
{
   CANVAS_DUPLICATE = 1,
   CANVAS_UNASSIGNED = 2,
   CANVAS_MODIFIED = 4,
   CANVAS_TESTED = 8
};

/* Only rebuild on entry or a draft change. Match against the whole page,
 * but only mark and count controls in the editable queue. */
static bool overlay_canvas_batch_scan(struct canvas_repeat *r)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   const struct overlay_binding_edit *edits = bank->edits;
   struct binding_slot
   {
      char key[96];
      unsigned index;
      bool editable;
   };
   size_t capacity = (size_t)bank->count * 2 + 1;
   struct binding_slot *slots = (struct binding_slot*)calloc(capacity, sizeof(*slots));
   unsigned j, pos = 0;
   r->duplicates = r->unassigned = r->modified = 0;
   r->tested = r->testable = 0;
   if (!slots)
   {
      memset(bank->binding_flags, 0, bank->count);
      return false;
   }
   for (j = 0; j < bank->count; j++)
   {
      unsigned index = (edits[0].index+j) % bank->count;
      unsigned char *flags = &bank->binding_flags[index];
      bool editable = pos < r->batch_count && edits[pos].index == index;
      char saved[96];
      const char *key = overlay_editor_value(index, OVERLAY_EDIT_BINDING, saved, sizeof(saved));
      const unsigned char *p;
      size_t hash = 0;
      struct binding_slot *slot;
      bool tested = (*flags & CANVAS_TESTED) != 0;
      *flags = 0;
      if (editable)
      {
         const char *draft = edits[pos++].binding;
         if (*draft && !overlay_canvas_same_binding(draft, key))
         {
            *flags |= CANVAS_MODIFIED;
            r->modified++;
            key = draft;
         }
      }
      if (!*key || !strcmp(key, "nul"))
      {
         if (editable)
         {
            *flags |= CANVAS_UNASSIGNED;
            r->unassigned++;
         }
         continue;
      }
      if (*flags & CANVAS_MODIFIED)
      {
         r->testable++;
         if (tested)
         {
            *flags |= CANVAS_TESTED;
            r->tested++;
         }
      }
      /* Order-independent hash for chords. Resolve collisions by comparing
       * complete bindings, including token boundaries. */
      for (p = (const unsigned char*)key; *p; p++)
         hash += *p * (*p + 31u);
      hash %= capacity;
      while (*slots[hash].key && !overlay_canvas_same_binding(key, slots[hash].key))
         hash = (hash+1) % capacity;
      slot = &slots[hash];
      if (!*slot->key)
      {
         snprintf(slot->key, sizeof(slot->key), "%s", key);
         slot->index = index;
         slot->editable = editable;
      }
      else
      {
         if (slot->editable)
            bank->binding_flags[slot->index] |= CANVAS_DUPLICATE;
         if (editable)
            *flags |= CANVAS_DUPLICATE;
      }
   }
   free(slots);
   for (j = 0; j < r->batch_count; j++)
      if (bank->binding_flags[edits[j].index] & CANVAS_DUPLICATE)
         r->duplicates++;
   return true;
}

static bool overlay_canvas_batch_conflict(struct canvas_repeat *r)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   const struct overlay_binding_edit *edits = bank->edits;
   char value[96];
   unsigned j, pos = 0, matches = 0, other = 0;
   if (overlay_canvas_same_binding(r->binding,
            overlay_canvas_batch_value(&edits[r->batch_pos], value, sizeof(value))))
      return false;

   /* Merge the sparse draft queue with the page in capture order. */
   for (j = 0; j < bank->count; j++)
   {
      unsigned index = (edits[0].index+j) % bank->count;
      bool editable = pos < r->batch_count && edits[pos].index == index;
      const char *binding = editable ? overlay_canvas_batch_value(&edits[pos], value, sizeof(value)) :
            overlay_editor_value(index, OVERLAY_EDIT_BINDING, value, sizeof(value));
      if (index != edits[r->batch_pos].index && overlay_canvas_same_binding(r->binding, binding))
      {
         matches++;
         other = index;
         r->conflict_pos = editable ? pos : r->batch_count;
      }
      if (editable)
         pos++;
   }
   if (!matches)
      return false;
   r->tool = 0;
   r->conflict_options = matches == 1 && r->conflict_pos < r->batch_count ? 4 : 2;
   if (matches == 1)
      snprintf(r->conflict_label, sizeof(r->conflict_label),
            msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_DUPLICATE),
            other+1, overlay_editor_control_label(other));
   else
      snprintf(r->conflict_label, sizeof(r->conflict_label),
            msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_MULTIPLE), matches);
   return true;
}

/* The filter changes review navigation and badges only. The queue stays
 * intact so Apply includes drafts outside the current filter. */
static const unsigned canvas_batch_filters[] = {
   0, CANVAS_DUPLICATE, CANVAS_UNASSIGNED, CANVAS_MODIFIED
};

static void overlay_canvas_batch_jump(struct canvas_repeat *r)
{
   const struct canvas_bank *bank = overlay_canvas.bank;
   unsigned mask = canvas_batch_filters[r->batch_filter];
   unsigned i, pos = r->batch_pos;
   if (!mask)
      mask = CANVAS_DUPLICATE | CANVAS_UNASSIGNED;
   for (i = 0; i < r->batch_count; i++)
   {
      pos = (pos+1) % r->batch_count;
      if (bank->binding_flags[bank->edits[pos].index] & mask)
      {
         r->batch_pos = pos;
         r->issue_target = true;
         r->no_match = false;
         return;
      }
   }
   r->issue_target = false;
   r->no_match = true;
}

/* Coverage belongs to a particular control and binding, including when
 * a swap changes a second control. Preserve it for equivalent chords. */
static void overlay_canvas_batch_stage(struct canvas_repeat *r,
      struct overlay_binding_edit *edit, const char *binding)
{
   if (!*edit->binding)
      r->batch_done++;
   if (!overlay_canvas_same_binding(binding, edit->binding))
      overlay_canvas.bank->binding_flags[edit->index] &= ~CANVAS_TESTED;
   snprintf(edit->binding, sizeof(edit->binding), "%s", binding);
}

static bool overlay_canvas_batch_accept(struct canvas_repeat *r, unsigned choice)
{
   struct overlay_binding_edit *edits = overlay_canvas.bank->edits;
   struct overlay_binding_edit *target = &edits[r->batch_pos];
   if (choice >= 2)
   {
      struct overlay_binding_edit *other = &edits[r->conflict_pos];
      char value[96];
      overlay_canvas_batch_stage(r, other, choice == 2 ?
            overlay_canvas_batch_value(target, value, sizeof(value)) : "nul");
   }
   overlay_canvas_batch_stage(r, target, r->binding);
   if (!overlay_canvas_batch_scan(r))
      overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
   if (r->issue_target)
   {
      r->issue_target = false;
      r->tool = 7;
      return false;
   }
   if (r->batch_pos+1 == r->batch_count)
   {
      r->tool = 8;
      return false;
   }
   r->batch_pos++;
   return true;
}

/* Only publish the visible page. The render thread never reads drafts. */
static void overlay_canvas_review_snapshot(struct canvas_frame *frame)
{
   const struct canvas_bank *bank = frame->bank;
   const struct canvas_repeat *r = &frame->repeat;
   unsigned first = r->review_pos / CANVAS_REVIEW_ROWS * CANVAS_REVIEW_ROWS;
   unsigned i, n = 0;
   for (i = 0; i < r->batch_count && n < first+CANVAS_REVIEW_ROWS; i++)
   {
      const struct overlay_binding_edit *e = &bank->edits[i];
      struct canvas_review_row *row;
      if (!(bank->binding_flags[e->index] & CANVAS_MODIFIED))
         continue;
      if (n++ < first)
         continue;
      row = &frame->review[n-first-1];
      row->flags = bank->binding_flags[e->index];
      snprintf(row->name, sizeof(row->name), "#%u %s", e->index+1, overlay_editor_control_label(e->index));
      overlay_editor_value(e->index, OVERLAY_EDIT_BINDING, row->before, sizeof(row->before));
      snprintf(row->after, sizeof(row->after), "%s", e->binding);
   }
}

/* Walk the same sparse queue as Review. A matched target stays current
 * until all inputs are released, even when two rows share a binding. */
static bool overlay_canvas_guide_next(struct canvas_repeat *r, retro_time_t now)
{
   const struct canvas_bank *bank = overlay_canvas.bank;
   while (r->guide_next < r->batch_count)
   {
      const struct overlay_binding_edit *edit = &bank->edits[r->guide_next++];
      unsigned flags = bank->binding_flags[edit->index];
      if (!(flags & CANVAS_MODIFIED) || (flags & (CANVAS_TESTED | CANVAS_UNASSIGNED)))
         continue;
      r->batch_active = edit->index;
      r->binding[0] = 0;
      r->capture_key = r->capture_mask = 0;
      r->capture_invalid = false;
      snprintf(r->batch_label, sizeof(r->batch_label),
            msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_TARGET), edit->index+1,
            overlay_editor_control_label(edit->index));
      snprintf(r->display_binding, sizeof(r->display_binding), "%s", edit->binding);
      r->seconds = 20;
      r->capture_until = now + 20000000;
      return true;
   }
   return false;
}

/* Use the lab's hit boxes and transient input state. No descriptor writes
 * or simulated gameplay input are needed to try the pending map. */
static void overlay_canvas_batch_test_begin(struct menu_state *menu_st, bool down, bool guided)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_repeat *r = &overlay_canvas.repeat;
   unsigned i;
   if (guided && r->tested == r->testable)
   {
      overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_BATCH_COMPLETE);
      return;
   }
   overlay_canvas_lab_init(bank);
   for (i = 0; i < bank->count; i++)
   {
      struct canvas_sprite *s = &bank->sprites[i];
      s->test_edit = s->test_key = 0;
      s->lab_down = false;
   }
   for (i = 0; i < r->batch_count; i++)
      bank->sprites[bank->edits[i].index].test_edit = i+1;
   for (i = 0; i < bank->count; i++)
   {
      struct canvas_sprite *s = &bank->sprites[i];
      char value[96];
      const char *binding = s->test_edit ?
            overlay_canvas_batch_value(&bank->edits[s->test_edit-1], value, sizeof(value)) :
            overlay_editor_value(i, OVERLAY_EDIT_BINDING, value, sizeof(value));
      if (s->test_edit)
      {
         s->lab_binding.mask = overlay_editor_lab_mask(binding);
         if (!overlay_editor_lab_binding_box(i, binding, s->lab_box, &s->lab_radial))
            s->lab_box[2] = 0;
      }
      if (!strncmp(binding, "retrok_", 7))
         s->test_key = input_config_translate_str_to_rk(binding+7, strlen(binding+7));
   }
   r->reviewing = false;
   r->testing = true;
   r->live_count = 0;
   r->guided = guided;
   r->guide_next = 0;
   r->batch_label[0] = 0;
   overlay_canvas_capture_begin(r, menu_st, down);
   r->seconds = 20;
   r->capture_until = menu_st->current_time_us + 20000000;
   if (guided)
      overlay_canvas_guide_next(r, menu_st->current_time_us);
}

static void overlay_canvas_batch_test_end(struct canvas_repeat *r)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned i;
   overlay_canvas_capture_end(r);
   r->testing = r->guided = r->mismatch = false;
   r->reviewing = true;
   for (i = 0; i < bank->count; i++)
      bank->sprites[i].lab_down = false;
   overlay_canvas_batch_publish();
}

/* Record the fullest chord seen before release. A partial chord can
 * still become the expected input, so it must not open a dialog yet. */
static void overlay_canvas_guide_sample(struct canvas_repeat *r, unsigned pad,
      unsigned key, bool neutral)
{
   if (key && !r->capture_mask && !r->capture_key)
   {
      r->capture_key = overlay_canvas_capture_id(key);
      r->capture_invalid = !r->capture_key;
   }
   if (pad && !r->capture_key && (pad & r->capture_mask) == r->capture_mask)
      r->capture_mask = pad;
   if (!neutral || (!r->capture_key && !r->capture_mask &&
            !r->capture_invalid && !*r->binding))
      return;
   if (r->capture_key)
      snprintf(r->binding, sizeof(r->binding), "%s", canvas_sequence_buttons[r->capture_key]);
   else if (r->capture_mask)
      overlay_canvas_mask_binding(r->capture_mask, r->binding, sizeof(r->binding));
   overlay_canvas_capture_end(r);
   r->mismatch = true;
   r->tool = 0;
   overlay_canvas.bank->refresh = true;
}

/* Return corrections to Review, including changes to a second control
 * made by Swap or Replace. Nothing is applied to the document here. */
static void overlay_canvas_guide_correct(struct canvas_repeat *r, unsigned choice)
{
   r->correcting = false;
   r->issue_target = true;
   overlay_canvas_batch_accept(r, choice);
   r->reviewing = r->modified != 0;
   r->review_pos = 0;
   r->review_tool = 5;
}

static void overlay_canvas_guide_prompt(struct menu_state *menu_st,
      enum menu_action action, bool tap, bool down, bool right, int x, int w)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   unsigned slots = *r->binding ? 3 : 2;
   if (right || action == MENU_ACTION_CANCEL)
      r->tool = slots-1;
   else if (tap)
      r->tool = (unsigned)x*slots/w;
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      r->tool = (r->tool + (action == MENU_ACTION_LEFT ? slots-1 : 1)) % slots;
      overlay_canvas_batch_publish();
      return;
   }
   else if (down || action != MENU_ACTION_OK)
      return;
   if (!r->tool)
   {
      r->mismatch = false;
      r->guide_next--;
      overlay_canvas_capture_begin(r, menu_st, down);
      overlay_canvas_guide_next(r, menu_st->current_time_us);
   }
   else if (r->tool == slots-1)
   {
      overlay_canvas_batch_test_end(r);
      return;
   }
   else
   {
      r->testing = r->guided = r->mismatch = false;
      r->batch_pos = r->guide_next-1;
      r->correcting = overlay_canvas_batch_conflict(r);
      if (!r->correcting)
         overlay_canvas_guide_correct(r, 1);
   }
   overlay_canvas_batch_publish();
}

static void overlay_canvas_batch_test_input(struct menu_state *menu_st,
      bool tap, bool down, bool right, int px, int py, const struct canvas_view *view)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   struct canvas_bank *bank = overlay_canvas.bank;
   uint32_t keys[(RETROK_LAST+31)/32] = {0};
   uint32_t pos = overlay_canvas.second_pos;
   float x = (px-view->x)/(float)MAX(1, view->w);
   float y = (py-view->y)/(float)MAX(1, view->h);
   float sx = ((int)VIDEO_POS_X(pos)-view->x)/(float)MAX(1, view->w);
   float sy = ((int)VIDEO_POS_Y(pos)-view->y)/(float)MAX(1, view->h);
   bool second = overlay_canvas.second_down &&
         menu_st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
   unsigned i, key = 0, buttons = 0, pad = menu_st->legend_held[0] & 0xffff;
   retro_time_t remain = r->capture_until-menu_st->current_time_us;
   if (input_driver_has_device_state())
      input_driver_bind_capture_keys(0, keys);
   if (tap || right || remain <= 0 ||
         (keys[RETROK_ESCAPE/32] & (1u << (RETROK_ESCAPE%32))))
   {
      overlay_canvas_batch_test_end(r);
      return;
   }
   if (!r->capture_ready)
   {
      r->capture_ready = !pad && !down && !second;
      for (i = 0; i < ARRAY_SIZE(keys); i++)
         if (keys[i])
            r->capture_ready = false;
      if (r->capture_ready && r->guided &&
            (bank->binding_flags[r->batch_active] & CANVAS_TESTED))
      {
         if (!overlay_canvas_guide_next(r, menu_st->current_time_us))
         {
            overlay_canvas_batch_test_end(r);
            overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_BATCH_COMPLETE);
            return;
         }
         remain = r->capture_until-menu_st->current_time_us;
         bank->refresh = true;
      }
   }
   if (r->seconds != (unsigned)((remain+999999)/1000000))
   {
      r->seconds = (unsigned)((remain+999999)/1000000);
      bank->refresh = true;
   }
   if (r->capture_ready)
   {
      if (!r->guided)
         r->live_count = 0;
      else
         key = overlay_canvas_first_key(keys);
      for (i = 0; i < bank->count; i++)
      {
         const struct canvas_sprite *s = &bank->sprites[i];
         if (!s->lab_binding.area)
            continue;
         if (down)
            buttons |= overlay_canvas_lab_buttons(s, x, y);
         if (second)
            buttons |= overlay_canvas_lab_buttons(s, sx, sy);
      }
      for (i = 0; i < bank->count; i++)
      {
         struct canvas_sprite *s = &bank->sprites[i];
         unsigned mask = s->lab_binding.mask;
         bool hit = (down && overlay_canvas_lab_hit(s, x, y)) ||
               (second && overlay_canvas_lab_hit(s, sx, sy)) ||
               (mask && ((pad & mask) == mask ||
                  (s->lab_box[2] <= 0 && (buttons & mask) == mask))) ||
               (s->test_key && s->test_key < RETROK_LAST &&
                  (keys[s->test_key/32] & (1u << (s->test_key%32))));
         if (r->guided && i != r->batch_active)
         {
            if (hit && (down || second) && s->test_edit && (mask || s->test_key))
            {
               char value[96];
               const char *binding = overlay_canvas_batch_value(&bank->edits[s->test_edit-1],
                     value, sizeof(value));
               if (!overlay_canvas_same_binding(binding, bank->edits[r->guide_next-1].binding))
                  snprintf(r->binding, sizeof(r->binding), "%s", binding);
            }
            hit = false;
         }
         if (hit != s->lab_down)
            bank->refresh = true;
         s->lab_down = hit;
         if (hit && (bank->binding_flags[i] & CANVAS_MODIFIED) &&
               !(bank->binding_flags[i] & (CANVAS_TESTED | CANVAS_UNASSIGNED)))
         {
            bank->binding_flags[i] |= CANVAS_TESTED;
            r->tested++;
            if (r->guided)
            {
               r->capture_ready = false;
               r->display_binding[0] = 0;
               snprintf(r->batch_label, sizeof(r->batch_label), "%s",
                     msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_RELEASE));
            }
            bank->refresh = true;
         }
         if (!r->guided && hit && s->test_edit)
         {
            if (r->live_count < ARRAY_SIZE(r->live))
            {
               char value[96];
               struct overlay_binding_edit *live = &r->live[r->live_count];
               live->index = i;
               snprintf(live->binding, sizeof(live->binding), "%s",
                     overlay_canvas_batch_value(&bank->edits[s->test_edit-1], value, sizeof(value)));
            }
            r->live_count++;
         }
      }
      if (r->guided && r->capture_ready)
         overlay_canvas_guide_sample(r, pad, key, !pad && !key && !down && !second);
   }
   overlay_canvas_publish();
}

static void overlay_canvas_batch_test_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_repeat *r, int bar)
{
   int w = VIDEO_SCALE_W(dims);
   int font = MAX(1, MIN(w/64, bar/3));
   char timer[16], progress[96];
   if (r->mismatch)
   {
      unsigned i, slots = *r->binding ? 3 : 2;
      for (i = 0; i < slots; i++)
      {
         enum msg_hash_enums id = !i ? MSG_OVERLAY_EDIT_BATCH_RETRY :
               i == slots-1 ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK :
               MSG_OVERLAY_EDIT_BATCH_USE_INPUT;
         bool focus = i == r->tool;
         rect(ctx, dims, i*w/slots, 0, w/slots, bar, focus ? 0xff48dacc : 0xff343c47);
         label(ctx, dims, (2*i+1)*w/(2*slots), bar/2, font,
               msg_hash_to_str(id), focus ? 0xff101418 : 0xffffffff);
      }
      {
         int row = MIN(bar, (int)VIDEO_SCALE_H(dims)-bar);
         rect(ctx, dims, 0, bar, w, row, 0xff101418);
         label(ctx, dims, w/10, bar+row/2, font,
               msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_EXPECTED), 0xffadb6c0);
         overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, w*7/20, bar+row/2,
               w/4, row*3/4, r->display_binding, 0xff48dacc);
         label(ctx, dims, w*6/10, bar+row/2, font,
               msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_RECEIVED), 0xffadb6c0);
         if (*r->binding)
            overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, w*17/20, bar+row/2,
                  w/4, row*3/4, r->binding, 0xffff926a);
         else
            label(ctx, dims, w*17/20, bar+row/2, MAX(1, MIN(font,w/72)),
                  msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_UNKNOWN), 0xffff926a);
      }
      return;
   }
   snprintf(progress, sizeof(progress), msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_COVERAGE),
         r->tested, r->testable);
   snprintf(timer, sizeof(timer), "%us", r->seconds);
   rect(ctx, dims, 0, 0, w/6, bar, 0xff48dacc);
   label(ctx, dims, w/12, r->live_count > ARRAY_SIZE(r->live) ? bar/4 : bar/2, font,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xff101418);
   label(ctx, dims, 11*w/12, r->live_count ? bar/4 : bar/2, font, timer, 0xffffffff);
   if (!r->guided && r->live_count)
   {
      unsigned i, shown = MIN(r->live_count, ARRAY_SIZE(r->live));
      int span = (w*2/3)/(int)shown;
      char number[32];
      label(ctx, dims, 11*w/12, bar*3/4, MAX(1, MIN(font, w/96)), progress, 0xff48dacc);
      for (i = 0; i < shown; i++)
      {
         int left = w/6+(int)i*span;
         snprintf(number, sizeof(number), "#%u", r->live[i].index+1);
         label(ctx, dims, left+span/8, bar/2, MAX(1, MIN(font, (span/4)/((int)strlen(number)+1))),
               number, 0xffadb6c0);
         overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, left+span*5/8,
               bar/2, span*2/3, bar*3/4, r->live[i].binding, 0xff48dacc);
      }
      if (shown < r->live_count)
      {
         snprintf(number, sizeof(number), "+%u", r->live_count-shown);
         label(ctx, dims, w/12, bar*3/4, font, number, 0xff101418);
      }
      return;
   }
   if (r->guided && *r->display_binding)
   {
      label(ctx, dims, w/3, bar/4, font, progress, 0xffffce54);
      label(ctx, dims, w/3, 3*bar/4, MAX(1, MIN(font, (w/3)/((int)strlen(r->batch_label)+1))),
            r->batch_label, 0xffffffff);
      overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, w*2/3, bar/2,
            w/4, bar*3/4, r->display_binding, 0xffffce54);
      return;
   }
   label(ctx, dims, w/2, bar/4, font, progress,
         r->tested < r->testable ? 0xffffce54 : 0xff48dacc);
   if (*r->batch_label)
      font = MAX(1, MIN(font, (w*2/3)/((int)strlen(r->batch_label)+1)));
   label(ctx, dims, w/2, 3*bar/4, font, *r->batch_label ? r->batch_label :
         msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_TEST_HINT), 0xffffffff);
}

static void overlay_canvas_review_input(struct menu_state *menu_st,
      enum menu_action action, bool press, bool down, bool right,
      int x, int y, int w, int h)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned i, n = 0;
   bool activate = !down && action == MENU_ACTION_OK;
   if (right || action == MENU_ACTION_CANCEL)
      r->reviewing = false;
   else if (press && x >= 0 && x < w && y >= 0 && y < h)
   {
      unsigned line = (unsigned)y*(CANVAS_REVIEW_ROWS+3)/h;
      if (!line)
      {
         r->review_tool = (unsigned)x*7/w;
         activate = true;
      }
      else if (line >= 2 && line < CANVAS_REVIEW_ROWS+2)
      {
         unsigned pos = r->review_pos / CANVAS_REVIEW_ROWS * CANVAS_REVIEW_ROWS + line-2;
         if (pos < r->modified)
         {
            r->review_pos = pos;
            r->review_tool = 3;
         }
      }
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      r->review_tool = (r->review_tool + (action == MENU_ACTION_LEFT ? 6 : 1)) % 7;
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      r->review_pos = (r->review_pos + (action == MENU_ACTION_UP ? r->modified-1 : 1)) % r->modified;
   else if (!activate)
      return;

   if (activate && r->reviewing)
   {
      switch (r->review_tool)
      {
         case 0:
            r->reviewing = false;
            break;
         case 1:
            r->review_pos = (r->review_pos+r->modified-1) % r->modified;
            break;
         case 2:
            r->review_pos = (r->review_pos+1) % r->modified;
            break;
         case 3:
            for (i = 0; i < r->batch_count; i++)
            {
               struct overlay_binding_edit *e = &bank->edits[i];
               if (!(bank->binding_flags[e->index] & CANVAS_MODIFIED) || n++ != r->review_pos)
                  continue;
               e->binding[0] = 0;
               r->batch_done--;
               if (!overlay_canvas_batch_scan(r))
                  overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
               if (!r->modified)
                  r->reviewing = false;
               else if (r->review_pos >= r->modified)
                  r->review_pos--;
               /* Require an explicit selection before another revert. */
               r->review_tool = 0;
               break;
            }
            break;
         case 4:
         case 5:
            overlay_canvas_batch_test_begin(menu_st, down, r->review_tool == 5);
            break;
         case 6:
            /* A repeated capture of the original binding must not
             * rewrite artwork or add an invisible change to Undo. */
            for (i = 0; i < r->batch_count; i++)
            {
               struct overlay_binding_edit *e = &bank->edits[i];
               if (*e->binding && !(bank->binding_flags[e->index] & CANVAS_MODIFIED))
               {
                  e->binding[0] = 0;
                  r->batch_done--;
               }
            }
            if (overlay_editor_bind_batch(bank->edits, r->batch_count))
            {
               r->reviewing = false;
               r->batch_count = 0;
               overlay_canvas_inserted(menu_st, *overlay_canvas.selection, true);
               overlay_canvas.pressed = down;
               return;
            }
            overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
            break;
      }
   }
   overlay_canvas_batch_publish();
}

static void overlay_canvas_review_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_frame *frame)
{
   static const enum msg_hash_enums tools[] = {
      MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK, MSG_OVERLAY_EDIT_BATCH_PREV,
      MSG_OVERLAY_EDIT_BATCH_NEXT, MSG_OVERLAY_EDIT_BATCH_REVERT,
      MSG_OVERLAY_EDIT_BATCH_TEST, MSG_OVERLAY_EDIT_BATCH_GUIDED, MSG_OVERLAY_EDIT_REPEAT_APPLY
   };
   static const enum msg_hash_enums columns[] = {
      MSG_OVERLAY_EDIT_CONTROL, MSG_OVERLAY_EDIT_BATCH_BEFORE, MSG_OVERLAY_EDIT_BATCH_AFTER,
      MSG_OVERLAY_EDIT_BATCH_STATUS
   };
   const struct canvas_repeat *r = &frame->repeat;
   unsigned first = r->review_pos / CANVAS_REVIEW_ROWS * CANVAS_REVIEW_ROWS;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int lines = CANVAS_REVIEW_ROWS+3;
   int font = MAX(1, MIN(w/48, h/(lines*3)));
   int i;
   char status[96];
   rect(ctx, dims, 0, 0, w, h, 0xff101418);
   for (i = 0; i < 7; i++)
   {
      bool focus = (unsigned)i == r->review_tool;
      rect(ctx, dims, i*w/7, 0, (i+1)*w/7-i*w/7, h/lines, focus ? 0xff48dacc : 0xff343c47);
      label(ctx, dims, (2*i+1)*w/14, h/(2*lines), MIN(font, MAX(1, w/84)), msg_hash_to_str(tools[i]),
            focus ? 0xff101418 : 0xffffffff);
   }
   for (i = 0; i < 4; i++)
      label(ctx, dims, (2*i+1)*w/8, 3*h/(2*lines), font, msg_hash_to_str(columns[i]), 0xffadb6c0);
   for (i = 0; i < CANVAS_REVIEW_ROWS && first+i < r->modified; i++)
   {
      const struct canvas_review_row *row = &frame->review[i];
      bool selected = first+i == r->review_pos;
      int top = (i+2)*h/lines, height = (i+3)*h/lines-top;
      int j;
      rect(ctx, dims, 0, top, w, height, selected ? 0xff25444c : i%2 ? 0xff1c222b : 0xff222a33);
      if (selected)
         rect(ctx, dims, 0, top, MAX(1, w/160), height, 0xff48dacc);
      for (j = 0; j < 4; j++)
      {
         const char *value = !j ? row->name : j == 1 ? row->before : j == 2 ? row->after :
               msg_hash_to_str(row->flags & CANVAS_UNASSIGNED ? MSG_OVERLAY_EDIT_BATCH_UNBOUND :
               row->flags & CANVAS_TESTED ? MSG_OVERLAY_EDIT_BATCH_TESTED : MSG_OVERLAY_EDIT_BATCH_UNTESTED);
         uint32_t color = !j ? 0xffffffff : j == 1 ? 0xffadb6c0 :
               j == 3 && !(row->flags & CANVAS_UNASSIGNED) ?
                  (row->flags & CANVAS_TESTED ? 0xff48dacc : 0xffffce54) :
               row->flags & CANVAS_DUPLICATE ? 0xffff926a :
               row->flags & CANVAS_UNASSIGNED ? 0xffc7b5ff : 0xff48dacc;
         int size = MAX(1, MIN(font, w/(4*((int)strlen(value)+1))));
         if (j == 1 || j == 2)
            overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, (2*j+1)*w/8,
                  top+height/2, w*7/32, MIN(height*2/3, font*2), value, color);
         else
            label(ctx, dims, (2*j+1)*w/8, top+height/2, size, value, color);
      }
   }
   snprintf(status, sizeof(status), msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_CHANGES),
         r->review_pos+1, r->modified);
   label(ctx, dims, w/4, h-h/(2*lines), font, status, 0xffffffff);
   snprintf(status, sizeof(status), msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_COVERAGE),
         r->tested, r->testable);
   label(ctx, dims, 3*w/4, h-h/(2*lines), font, status,
         r->tested < r->testable ? 0xffffce54 : 0xff48dacc);
}

static void overlay_canvas_batch_input(struct menu_state *menu_st,
      enum menu_action action, bool press, bool down, bool right,
      int x, int y, int w, int h, const struct canvas_view *view)
{
   int bar = view->bar;
   struct canvas_repeat *r = &overlay_canvas.repeat;
   struct overlay_binding_edit *edits = overlay_canvas.bank->edits;
   char *draft = edits[r->batch_pos].binding;
   bool listen = r->capture_until != 0;
   bool tap = press && x >= 0 && x < w && y >= 0 && y < bar;
   if (r->testing)
   {
      if (r->mismatch)
         overlay_canvas_guide_prompt(menu_st, action, tap, down, right, x, w);
      else
         overlay_canvas_batch_test_input(menu_st, tap, down, right, x, y, view);
      return;
   }
   if (r->reviewing)
   {
      overlay_canvas_review_input(menu_st, action, press, down, right, x, y, w, h);
      return;
   }
   if (r->conflict_options)
   {
      unsigned n = r->conflict_options;
      if (right || action == MENU_ACTION_CANCEL)
      {
         r->conflict_options = 0;
         if (r->correcting)
         {
            r->correcting = false;
            r->reviewing = true;
         }
         r->tool = 3;
      }
      else if (tap || (!down && action == MENU_ACTION_OK))
      {
         unsigned choice = tap ? (unsigned)x*n/w : r->tool;
         r->conflict_options = 0;
         if (r->correcting && choice)
            overlay_canvas_guide_correct(r, choice);
         else if (r->correcting)
         {
            r->correcting = false;
            overlay_canvas_batch_test_begin(menu_st, down, true);
         }
         else
            listen = !choice || overlay_canvas_batch_accept(r, choice);
      }
      else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         r->tool = (r->tool + (action == MENU_ACTION_LEFT ? n-1 : 1)) % n;
      else
         return;
   }
   else if (press && !listen && !tap && view->w > 1 && view->h > 1)
   {
      unsigned i;
      float px = (float)(x-view->x)/(view->w-1);
      float py = (float)(y-view->y)/(view->h-1);
      unsigned best = 0;
      for (i = 0; i < r->batch_count; i++)
      {
         unsigned id = edits[i].index;
         float cx, cy, rw, rh;
         if (id >= best && overlay_editor_bounds(id, true, &cx, &cy, &rw, &rh) &&
               fabsf(px-cx) <= rw && fabsf(py-cy) <= rh)
         {
            best = id;
            r->no_match = false;
            r->issue_target = false;
            r->batch_pos = i;
            r->tool = 3;
         }
      }
   }
   else if (listen && !tap)
   {
      unsigned seconds = r->seconds, key = r->capture_key, mask = r->capture_mask;
      bool invalid = r->capture_invalid;
      overlay_canvas_capture_input(r, menu_st, right);
      if (r->capture_until)
      {
         if (seconds != r->seconds || invalid != r->capture_invalid ||
               key != r->capture_key || mask != r->capture_mask)
            overlay_canvas_batch_publish();
         return;
      }
      if (!r->changed)
         listen = false;
      else
      {
         r->changed = false;
         listen = !overlay_canvas_batch_conflict(r) && overlay_canvas_batch_accept(r, 1);
      }
   }
   else if (right || action == MENU_ACTION_CANCEL)
   {
      overlay_canvas_capture_end(r);
      r->batch_count = 0;
   }
   else if (tap || (!down && action == MENU_ACTION_OK))
   {
      overlay_canvas_capture_end(r);
      if (tap)
      {
         r->tool = (unsigned)x*(listen ? 7 : 9)/w;
         if (listen && r->tool == 6)
            r->tool = 8;
      }
      r->no_match = false;
      switch (r->tool)
      {
         case 0:
            r->batch_count = 0;
            break;
         case 1:
            r->issue_target = false;
            r->batch_pos = (r->batch_pos+r->batch_count-1) % r->batch_count;
            break;
         case 2:
            r->issue_target = false;
            r->batch_pos = (r->batch_pos+1) % r->batch_count;
            break;
         case 3:
            listen = !listen;
            break;
         case 4:
            r->combine = !r->combine;
            break;
         case 5:
            if (*draft)
            {
               *draft = 0;
               r->batch_done--;
               if (!overlay_canvas_batch_scan(r))
                  overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
            }
            break;
         case 6:
            r->batch_filter = (r->batch_filter+1) % ARRAY_SIZE(canvas_batch_filters);
            r->issue_target = false;
            break;
         case 7:
            overlay_canvas_batch_jump(r);
            break;
         case 8:
            listen = false;
            if (!r->modified)
               overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_BATCH_NONE);
            else
            {
               r->reviewing = true;
               r->review_pos = r->review_tool = 0;
            }
            break;
      }
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      r->no_match = false;
      r->tool = (r->tool + (action == MENU_ACTION_LEFT ? 8 : 1)) % 9;
   }
   else
      return;
   if (listen && r->batch_count)
   {
      r->tool = 3;
      overlay_canvas_capture_begin(r, menu_st, down);
   }
   overlay_canvas_batch_publish();
}

static void overlay_canvas_batch_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_frame *frame,
      const struct canvas_view *view)
{
   const struct canvas_repeat *r = &frame->repeat;
   const float *v = frame->controls[r->batch_active].bounds;
   int w = VIDEO_SCALE_W(dims), bar = view->bar;
   int x = view->x + (int)(v[0]*(view->w-1));
   int y = view->y + (int)(v[1]*(view->h-1));
   int dx = MAX(4, (int)(v[2]*view->w)+3);
   int dy = MAX(4, (int)(v[3]*view->h)+3);
   int l = MAX(0,x-dx), t = MAX(bar,y-dy);
   int right = MIN(w-1,x+dx), bottom = MIN((int)VIDEO_SCALE_H(dims)-1,y+dy);
   int i, font = MAX(1, MIN(bar/3,w/72));
   int banner = y > (int)VIDEO_SCALE_H(dims)/2 ? bar : (int)VIDEO_SCALE_H(dims)-bar;
   char status[256], count[80];
   int slots = r->conflict_options ? (int)r->conflict_options : r->capture_until ? 7 : 9;
   unsigned filter = canvas_batch_filters[r->batch_filter];
   static const enum msg_hash_enums filters[] = {
      MSG_OVERLAY_EDIT_BATCH_ALL, MSG_OVERLAY_EDIT_BATCH_DUPES,
      MSG_OVERLAY_EDIT_BATCH_UNBOUND, MSG_OVERLAY_EDIT_BATCH_CHANGED
   };
   static const enum msg_hash_enums choices[] = {
      MSG_OVERLAY_EDIT_BATCH_RETRY, MSG_OVERLAY_EDIT_BATCH_KEEP,
      MSG_OVERLAY_EDIT_BATCH_SWAP, MSG_OVERLAY_EDIT_BATCH_REPLACE
   };
   for (i = 0; i < slots; i++)
   {
      enum msg_hash_enums id = r->conflict_options ? choices[i] : !i ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL :
            i == 1 ? MSG_OVERLAY_EDIT_BATCH_PREV :
            i == 2 ? (r->capture_until ? MSG_OVERLAY_EDIT_BATCH_SKIP : MSG_OVERLAY_EDIT_BATCH_NEXT) :
            i == 3 ? (r->capture_until ? MSG_OVERLAY_EDIT_BATCH_PAUSE : MSG_OVERLAY_EDIT_PICK_CAPTURE) :
            i == 4 ? (r->combine ? MSG_OVERLAY_EDIT_PICK_SINGLE : MSG_OVERLAY_EDIT_PICK_COMBINE) :
            i == 5 ? MSG_OVERLAY_EDIT_BATCH_CLEAR :
            i == 6 && slots == 9 ? filters[r->batch_filter] :
            i == 7 ? (filter == CANVAS_MODIFIED ? MSG_OVERLAY_EDIT_BATCH_NEXT_EDIT :
                  MSG_OVERLAY_EDIT_BATCH_ISSUE) : MSG_OVERLAY_EDIT_BATCH_REVIEW;
      bool focus = (unsigned)i == r->tool;
      if (focus)
         rect(ctx, dims, i*w/slots, 0, w/slots, bar, 0xff48dacc);
      label(ctx, dims, (2*i+1)*w/(2*slots), bar/2,
            MAX(1, MIN(font, w/(slots*10))), msg_hash_to_str(id),
            focus ? 0xff101418 : 0xffffffff);
   }
   /* Paint after artwork so neighbouring sprites cannot cover a badge. */
   for (i = 0; i < (int)frame->count; i++)
   {
      const struct canvas_control *c = &frame->controls[i];
      unsigned flags = c->binding_flags;
      int bx, by, size, width;
      const char *symbol;
      uint32_t color;
      if (!flags || (filter && !(flags & filter)) || c->hidden || c->bounds[2] <= 0 || c->bounds[3] <= 0)
         continue;
      symbol = flags & CANVAS_DUPLICATE ? (flags & CANVAS_MODIFIED ? "!*" : "!") :
            flags & CANVAS_UNASSIGNED ? (flags & CANVAS_MODIFIED ? "-*" : "-") : "*";
      color = flags & CANVAS_DUPLICATE ? 0xffff926a :
            flags & CANVAS_UNASSIGNED ? 0xffc7b5ff : 0xff48dacc;
      size = MIN(bar, 2*font);
      width = symbol[1] ? size+font : size;
      bx = view->x + (int)((c->bounds[0]+c->bounds[2])*(view->w-1)) - width;
      by = view->y + (int)((c->bounds[1]-c->bounds[3])*(view->h-1));
      if (size < 2 || width > w || by+size < bar || bx+width < 0 ||
            bx >= w || by >= (int)VIDEO_SCALE_H(dims))
         continue;
      bx = MAX(0, MIN(w-width, bx));
      /* Keep the status strip from hiding edge controls' badges. */
      by = MAX(banner == bar ? 2*bar : bar,
            MIN((banner == bar ? (int)VIDEO_SCALE_H(dims) : banner)-size, by));
      if (by+size > (int)VIDEO_SCALE_H(dims))
         continue;
      rect(ctx, dims, bx, by, width, size, color);
      label(ctx, dims, bx+width/2, by+size/2, font, symbol, 0xff101418);
   }
   if (right > l && bottom > t)
   {
      rect(ctx, dims, l, t, right-l, 2, 0xffffce54);
      rect(ctx, dims, l, bottom-1, right-l, 2, 0xffffce54);
      rect(ctx, dims, l, t, 2, bottom-t, 0xffffce54);
      rect(ctx, dims, right-1, t, 2, bottom-t, 0xffffce54);
   }
   snprintf(count, sizeof(count), msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_COUNT),
         r->batch_done, r->batch_count);
   if (r->conflict_options)
      snprintf(status, sizeof(status), "%s", r->conflict_label);
   else if (r->capture_until)
      snprintf(status, sizeof(status), "%s   %s  %us", count,
            msg_hash_to_str(r->capture_invalid ? MSG_OVERLAY_EDIT_PICK_UNSUPPORTED :
            r->combine ? MSG_OVERLAY_EDIT_PICK_CHORD : MSG_OVERLAY_EDIT_PICK_LISTEN), r->seconds);
   else if (r->no_match)
      snprintf(status, sizeof(status), "%s", msg_hash_to_str(filter == CANVAS_MODIFIED ?
            MSG_OVERLAY_EDIT_BATCH_NO_EDIT : MSG_OVERLAY_EDIT_BATCH_NO_ISSUE));
   else
      snprintf(status, sizeof(status), msg_hash_to_str(MSG_OVERLAY_EDIT_BATCH_SUMMARY),
            r->duplicates, r->unassigned, r->modified);
   rect(ctx, dims, 0, banner, w, bar, 0xee101418);
   label(ctx, dims, w/3, banner+bar/4, MAX(1, MIN(font, (w*3/5)/((int)strlen(r->batch_label)+1))),
         r->batch_label, 0xffffce54);
   label(ctx, dims, w/3, banner+3*bar/4, MAX(1, MIN(font, (w*3/5)/((int)strlen(status)+1))),
         status, r->conflict_options ? 0xffff926a : 0xffffffff);
   overlay_canvas_binding_glyphs(ctx, dims, rect, label, r->button_style, w*5/6, banner+bar/2,
         w*3/10, bar*3/4, r->display_binding, r->conflict_options ? 0xffff926a : 0xff48dacc);
}
