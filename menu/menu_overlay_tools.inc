/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Capture the visible envelope once at pointer down. The scratch mask
 * is indexed by group parent, including unmarked linked members. */
static void overlay_canvas_snap_selection(unsigned index)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   float l = 400, r = -400, t = 400, b = -400;
   unsigned i;
   overlay_canvas_selection_mask(bank, index);
   for (i = 0; i < bank->count; i++)
   {
      float x, y, w, h;
      if (!bank->modified[i] ||
            (i != index && (overlay_editor_hidden(i) || !*overlay_editor_art(i))) ||
            !overlay_editor_bounds(i, true, &x, &y, &w, &h))
         continue;
      x += overlay_editor_switch_offset(i);
      l = MIN(l, x-w);
      r = MAX(r, x+w);
      t = MIN(t, y-h);
      b = MAX(b, y+h);
   }
   if (l > r || t > b)
      return;
   overlay_canvas.snap_selection = true;
   overlay_canvas.snap_x = (l+r)*0.5f;
   overlay_canvas.snap_y = (t+b)*0.5f;
   overlay_canvas.w = (r-l)*0.5f;
   overlay_canvas.h = (b-t)*0.5f;
}

struct canvas_neighbors
{
   float near_edge, far_edge, next;
   unsigned count;
};

/* Use increasing coordinates towards the dragged selection on either side. */
static void overlay_canvas_neighbor(struct canvas_neighbors *side, float center, float radius)
{
   float edge = center + radius;
   if (!side->count || edge > side->near_edge)
   {
      side->next = side->near_edge;
      side->near_edge = edge;
      side->far_edge = center - radius;
   }
   else if (side->count == 1 || edge > side->next)
      side->next = edge;
   side->count++;
}

static void overlay_canvas_match_gap(const struct canvas_neighbors *s,
      float pos, float radius, float best, float *delta, float *guide,
      struct canvas_gap *gap)
{
   unsigned i;
   float left = s[0].near_edge, right = -s[1].near_edge;
   float target = (left+right)*0.5f;
   if (s[0].count && s[1].count && right-left >= 2*radius &&
         fabsf(target-pos) <= best)
   {
      gap->a = left;
      gap->b = target-radius;
      gap->c = target+radius;
      gap->d = right;
      *guide = target;
      *delta = target-pos;
      return;
   }
   for (i = 0; i < 2; i++)
   {
      float space = s[i].far_edge - s[i].next;
      if (s[i].count < 2 || space <= 0)
         continue;
      target = (i ? -1 : 1)*(s[i].near_edge + space + radius);
      if (target < radius || target > 1-radius || fabsf(target-pos) >= best ||
            (s[1-i].count && (i ? target-radius < left : target+radius > right)))
         continue;
      best = fabsf(target-pos);
      gap->a = i ? target+radius : s[i].next;
      gap->b = i ? -s[i].near_edge : s[i].far_edge;
      gap->c = i ? -s[i].far_edge : s[i].near_edge;
      gap->d = i ? -s[i].next : target-radius;
      *guide = target;
      *delta = target-pos;
   }
}

static void overlay_canvas_snap(const struct canvas_view *view, unsigned index,
      float *x, float *y)
{
   float radius = (float)overlay_canvas_radius();
   float best_x = radius / view->w, best_y = radius / view->h;
   float dx = 0, dy = 0;
   struct canvas_neighbors horizontal[2] = {{0}}, vertical[2] = {{0}};
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned i, parent = overlay_canvas.snap_selection ? 0 : overlay_editor_group_parent(index);
   overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
   memset(overlay_canvas.gaps, 0, sizeof(overlay_canvas.gaps));
   if (overlay_canvas.snap == 2)
   {
      *x = overlay_canvas.guide_x = overlay_canvas_grid_point(*x);
      *y = overlay_canvas.guide_y = overlay_canvas_grid_point(*y);
      return;
   }
   for (i = 0; i <= overlay_canvas.bank->count; i++)
   {
      int edge;
      float cx = 0.5f, cy = 0.5f, w = 0.5f, h = 0.5f;
      if (i < overlay_canvas.bank->count &&
            (i == index || !*overlay_editor_art(i) ||
             (overlay_canvas.snap_selection ? bank->modified[i] :
                  overlay_editor_group_parent(i) == parent) || overlay_editor_hidden(i) ||
             !overlay_editor_bounds(i, true, &cx, &cy, &w, &h)))
         continue;
      /* Track the nearest flanking edges in the same row or column. */
      if (i < overlay_canvas.bank->count)
      {
         cx += overlay_editor_switch_offset(i);
         if (fabsf(cy - *y) < h + overlay_canvas.h && cx != *x)
            overlay_canvas_neighbor(&horizontal[cx > *x], cx > *x ? -cx : cx, w);
         if (fabsf(cx - *x) < w + overlay_canvas.w && cy != *y)
            overlay_canvas_neighbor(&vertical[cy > *y], cy > *y ? -cy : cy, h);
      }
      for (edge = -1; edge <= 1; edge++)
      {
         float ax = cx + edge * w, ay = cy + edge * h;
         float offset_x = ax - (*x + edge * overlay_canvas.w);
         float offset_y = ay - (*y + edge * overlay_canvas.h);
         if (fabsf(offset_x) < best_x)
         {
            best_x = fabsf(offset_x);
            dx = offset_x;
            overlay_canvas.guide_x = ax;
         }
         if (fabsf(offset_y) < best_y)
         {
            best_y = fabsf(offset_y);
            dy = offset_y;
            overlay_canvas.guide_y = ay;
         }
      }
   }
   overlay_canvas_match_gap(horizontal, *x, overlay_canvas.w, best_x,
         &dx, &overlay_canvas.guide_x, &overlay_canvas.gaps[0]);
   overlay_canvas_match_gap(vertical, *y, overlay_canvas.h, best_y,
         &dy, &overlay_canvas.guide_y, &overlay_canvas.gaps[1]);
   overlay_canvas.gaps[0].cross = *y + dy;
   overlay_canvas.gaps[1].cross = *x + dx;
   *x += dx;
   *y += dy;
}

static enum overlay_editor_property overlay_canvas_style_prop(enum msg_hash_enums id)
{
   switch (id)
   {
      case MSG_OVERLAY_EDIT_HIT_WIDTH: return OVERLAY_EDIT_HIT_WIDTH;
      case MSG_OVERLAY_EDIT_HIT_HEIGHT: return OVERLAY_EDIT_HIT_HEIGHT;
      case MSG_OVERLAY_EDIT_WIDTH: return OVERLAY_EDIT_WIDTH;
      case MSG_OVERLAY_EDIT_HEIGHT: return OVERLAY_EDIT_HEIGHT;
      case MSG_OVERLAY_EDIT_GRADIENT_STRENGTH: return OVERLAY_EDIT_GRADIENT_STRENGTH;
      case MSG_OVERLAY_EDIT_GLOSS: return OVERLAY_EDIT_GLOSS;
      case MSG_OVERLAY_EDIT_ILLUMINATION: return OVERLAY_EDIT_ILLUMINATION;
      case MSG_OVERLAY_EDIT_FINISH: return OVERLAY_EDIT_FINISH;
      case MSG_OVERLAY_EDIT_GRADIENT: return OVERLAY_EDIT_GRADIENT;
      case MSG_OVERLAY_EDIT_EFFECT_SPEED: return OVERLAY_EDIT_EFFECT_SPEED;
      case MSG_OVERLAY_EDIT_PULSE: return OVERLAY_EDIT_PULSE;
      case MSG_OVERLAY_EDIT_RADIUS: return OVERLAY_EDIT_RADIUS;
      case MSG_OVERLAY_EDIT_SHAPE: return OVERLAY_EDIT_SHAPE;
      case MSG_OVERLAY_EDIT_FILL: return OVERLAY_EDIT_FILL;
      case MSG_OVERLAY_EDIT_STROKE_WIDTH: return OVERLAY_EDIT_STROKE_WIDTH;
      case MSG_OVERLAY_EDIT_STROKE: return OVERLAY_EDIT_STROKE;
      case MSG_OVERLAY_EDIT_ANALOG_OUTPUT: return OVERLAY_EDIT_ANALOG_OUTPUT;
      case MSG_OVERLAY_EDIT_DETENTS: return OVERLAY_EDIT_DETENTS;
      case MSG_OVERLAY_EDIT_TRACK_LIGHT: return OVERLAY_EDIT_TRACK_LIGHT;
      case MSG_OVERLAY_EDIT_STICK_DEADZONE: return OVERLAY_EDIT_STICK_DEADZONE;
      case MSG_OVERLAY_EDIT_STICK_SENSITIVITY: return OVERLAY_EDIT_STICK_SENSITIVITY;
      case MSG_OVERLAY_EDIT_STICK_TRAVEL: return OVERLAY_EDIT_STICK_TRAVEL;
      case MSG_OVERLAY_EDIT_STICK_SPRING: return OVERLAY_EDIT_STICK_SPRING;
      case MSG_OVERLAY_EDIT_STICK_DAMPING: return OVERLAY_EDIT_STICK_DAMPING;
      case MSG_OVERLAY_EDIT_STICK_REACTIVE: return OVERLAY_EDIT_STICK_REACTIVE;
      case MSG_OVERLAY_EDIT_STICK_HAPTICS: return OVERLAY_EDIT_STICK_HAPTICS;
      case MSG_OVERLAY_EDIT_GRIP_BUTTON: return OVERLAY_EDIT_GRIP_BUTTON;
      case MSG_OVERLAY_EDIT_STICK_GATE: return OVERLAY_EDIT_STICK_GATE;
      case MSG_OVERLAY_EDIT_STICK_FLOATING: return OVERLAY_EDIT_STICK_FLOATING;
      case MSG_OVERLAY_EDIT_TRACK_WIDTH: return OVERLAY_EDIT_TRACK_WIDTH;
      case MSG_OVERLAY_EDIT_TURN_LIMIT: return OVERLAY_EDIT_TURN_LIMIT;
      case MSG_OVERLAY_EDIT_HOLD_POSITION: return OVERLAY_EDIT_HOLD_POSITION;
      case MSG_OVERLAY_EDIT_DEPTH: return OVERLAY_EDIT_DEPTH;
      case MSG_OVERLAY_EDIT_SLIDE: return OVERLAY_EDIT_SLIDE;
      case MSG_OVERLAY_EDIT_DETENT: return OVERLAY_EDIT_DETENT;
      case MSG_OVERLAY_EDIT_DIGITAL_THRESHOLD: return OVERLAY_EDIT_DIGITAL_THRESHOLD;
      default: return OVERLAY_EDIT_OPACITY;
   }
}

static unsigned overlay_canvas_shape_rows(enum msg_hash_enums *rows,
      unsigned index, bool appearance)
{
   unsigned n = 0;
   rows[n++] = MSG_OVERLAY_EDIT_SHAPE;
   if (appearance)
   {
      rows[n++] = MSG_OVERLAY_EDIT_FILL;
      rows[n++] = MSG_OVERLAY_EDIT_STROKE;
      rows[n++] = MSG_OVERLAY_EDIT_OPACITY;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_STROKE_WIDTH))
         rows[n++] = MSG_OVERLAY_EDIT_STROKE_WIDTH;
   }
   if (overlay_editor_can_adjust(index, OVERLAY_EDIT_RADIUS))
      rows[n++] = MSG_OVERLAY_EDIT_RADIUS;
   if (appearance)
   {
      rows[n++] = MSG_OVERLAY_EDIT_FINISH;
      rows[n++] = MSG_OVERLAY_EDIT_GLOSS;
      rows[n++] = MSG_OVERLAY_EDIT_ILLUMINATION;
      rows[n++] = MSG_OVERLAY_EDIT_GRADIENT;
      rows[n++] = MSG_OVERLAY_EDIT_GRADIENT_STRENGTH;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_PULSE))
      {
         rows[n++] = MSG_OVERLAY_EDIT_PULSE;
         rows[n++] = MSG_OVERLAY_EDIT_EFFECT_SPEED;
      }
   }
   if (!appearance && !overlay_editor_locked(index))
   {
      float x, y, w, h;
      rows[n++] = MSG_OVERLAY_EDIT_WIDTH;
      rows[n++] = MSG_OVERLAY_EDIT_HEIGHT;
      if (overlay_editor_can_bind(index) && overlay_editor_hitbox(index, &x, &y, &w, &h))
      {
         rows[n++] = MSG_OVERLAY_EDIT_HIT_WIDTH;
         rows[n++] = MSG_OVERLAY_EDIT_HIT_HEIGHT;
         rows[n++] = MSG_OVERLAY_EDIT_MATCH_TOUCH;
      }
   }
   if (!appearance)
      rows[n++] = MSG_OVERLAY_EDIT_FINISH;
   return n;
}

static void overlay_canvas_style_values(struct canvas_context *ctx, unsigned index)
{
   unsigned i;
   struct canvas_labels *labels = overlay_canvas_begin_labels(ctx);
   for (i = 0; i + 1 < ctx->tool_count; i++)
   {
      char buf[48];
      const char *value;
      if (ctx->tools[i] == MSG_OVERLAY_EDIT_MATCH_TOUCH)
         continue;
      if (ctx->tools[i] == MSG_OVERLAY_EDIT_TEST_STICK)
      {
         overlay_editor_stick(index, &ctx->stick, &ctx->stick_saturation);
         continue;
      }
      if (ctx->tools[i] == MSG_OVERLAY_EDIT_TEST_TRAVEL)
      {
         overlay_editor_feel(index, &ctx->depth, &ctx->threshold, &ctx->digital);
         overlay_editor_pedal_offset(index, &ctx->pedal_x, &ctx->pedal_y);
         ctx->track_light = overlay_editor_track_light(index);
         ctx->detents = overlay_editor_detents(index);
         ctx->hold_position = overlay_editor_holds_position(index);
         ctx->testing_travel = ctx->hold_position;
         ctx->digital_pressed = false;
         ctx->travel = 0;
         ctx->latched = false;
         continue;
      }
      value = overlay_editor_value(index,
            overlay_canvas_style_prop(ctx->tools[i]), buf, sizeof(buf));
      if (ctx->multi)
      {
         struct canvas_bank *bank = overlay_canvas.bank;
         unsigned j;
         for (j = 0; j < bank->count; j++)
         {
            char other[48];
            if (bank->marked[j] && j != index &&
                  strcmp(value, overlay_editor_value(j, overlay_canvas_style_prop(ctx->tools[i]),
                        other, sizeof(other))))
            {
               value = "--";
               break;
            }
         }
      }
      snprintf(labels->rows[i], sizeof(labels->rows[i]),
            (ctx->tools[i] == MSG_OVERLAY_EDIT_SHAPE || ctx->tools[i] == MSG_OVERLAY_EDIT_FILL ||
             ctx->tools[i] == MSG_OVERLAY_EDIT_FINISH ||
             ctx->tools[i] == MSG_OVERLAY_EDIT_GRADIENT || ctx->tools[i] == MSG_OVERLAY_EDIT_STROKE) ? "%s  %s  ..." : "-  %s  %s  +",
            msg_hash_to_str(ctx->tools[i]), value);
   }
}

/* The picker reads immutable binding names on the render thread. */
static void overlay_canvas_binding_text(char *out, size_t size,
      const char *name, bool current)
{
   bool upper = true;
   size_t used = 0;
   if (current && size > 2)
   {
      out[used++] = '>';
      out[used++] = ' ';
   }
   for (; *name && used + 1 < size; name++)
   {
      char c = *name;
      if (c == '|')
         c = '+';
      else if (c == '_')
         c = ' ';
      else if (upper && c >= 'a' && c <= 'z')
         c -= 'a' - 'A';
      out[used++] = c;
      upper = c == '+' || c == ' ';
   }
   out[used] = 0;
}

static void overlay_canvas_refresh_motion(struct overlay_v2_motion *m,
      unsigned index, enum msg_hash_enums choice)
{
   unsigned old_ms = m->duration_ms, old_phase = m->phase_us;
   unsigned trigger;
   memset(m, 0, sizeof(*m));
   overlay_editor_animation(index, &trigger, &m->duration_ms, &m->scale, &m->opacity);
   if (choice == MSG_OVERLAY_EDIT_EFFECT_SPEED && old_ms && m->duration_ms)
      m->phase_us = (unsigned)((uint64_t)old_phase * m->duration_ms / old_ms);
   m->loop = trigger >= 2;
   m->rainbow = trigger == 3;
   if (!trigger)
      m->duration_ms = 0;
}

static bool overlay_canvas_all_adjustable(const struct canvas_bank *bank,
      enum overlay_editor_property prop)
{
   unsigned i;
   for (i = 0; i < bank->count; i++)
      if (bank->marked[i] && !overlay_editor_can_adjust(i, prop))
         return false;
   return true;
}

static unsigned overlay_canvas_selection_rows(enum msg_hash_enums *rows,
      const struct canvas_bank *bank)
{
   unsigned n = 0;
   if (overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_FILL))
   {
      rows[n++] = MSG_OVERLAY_EDIT_SHAPE;
      rows[n++] = MSG_OVERLAY_EDIT_FILL;
      rows[n++] = MSG_OVERLAY_EDIT_STROKE;
      rows[n++] = MSG_OVERLAY_EDIT_OPACITY;
      if (overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_STROKE_WIDTH))
         rows[n++] = MSG_OVERLAY_EDIT_STROKE_WIDTH;
      if (overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_RADIUS))
         rows[n++] = MSG_OVERLAY_EDIT_RADIUS;
      rows[n++] = MSG_OVERLAY_EDIT_FINISH;
      rows[n++] = MSG_OVERLAY_EDIT_GLOSS;
      rows[n++] = MSG_OVERLAY_EDIT_ILLUMINATION;
      rows[n++] = MSG_OVERLAY_EDIT_GRADIENT;
      rows[n++] = MSG_OVERLAY_EDIT_GRADIENT_STRENGTH;
   }
   if (overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_PULSE))
   {
      rows[n++] = MSG_OVERLAY_EDIT_PULSE;
      rows[n++] = MSG_OVERLAY_EDIT_EFFECT_SPEED;
   }
   return n;
}

static void overlay_canvas_style_feedback(enum msg_hash_enums id)
{
   const char *msg = msg_hash_to_str(id);
   runloop_msg_queue_push(msg, strlen(msg), 1, 90, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static void overlay_canvas_tool_action(struct menu_state *menu_st, unsigned dims,
      enum msg_hash_enums choice, enum menu_action action)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_bank *bank = overlay_canvas.bank;
   struct overlay_v2_style saved;
   const struct overlay_v2_style *source = &overlay_canvas.copied_style;
   unsigned index = *overlay_canvas.selection, first = index, total = 0;
   enum msg_hash_enums *rows = ctx->tools;
   unsigned n = 0;
   bool changed = false;
   int delta = (action == MENU_ACTION_LEFT ||
         (action == MENU_ACTION_NOOP && ctx->decrement)) ? -1 : 1;
   if (choice >= MSG_OVERLAY_EDIT_SLOT_1 && choice <= MSG_OVERLAY_EDIT_SLOT_3)
   {
      ctx->style_slot = choice - MSG_OVERLAY_EDIT_SLOT_1;
      if (!ctx->saving_style)
      {
         source = &bank->slots[ctx->style_slot];
         choice = MSG_OVERLAY_EDIT_PASTE_STYLE;
      }
      else if (overlay_editor_load_style(ctx->style_slot, &saved))
      {
         rows[0] = MSG_OVERLAY_EDIT_CONFIRM_STYLE;
         rows[1] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
         ctx->tool_count = 2;
         ctx->focus = 1;
         ctx->open = bank->refresh = true;
         overlay_canvas_publish();
         return;
      }
      else
         choice = MSG_OVERLAY_EDIT_CONFIRM_STYLE;
   }
   if (choice == MSG_OVERLAY_EDIT_CONFIRM_STYLE)
   {
      overlay_canvas_style_feedback(overlay_editor_store_style(index, ctx->style_slot)
            ? MSG_OVERLAY_STYLE_SAVED : MSG_OVERLAY_STYLE_WRITE_FAILED);
      return;
   }
   if (choice == MSG_OVERLAY_EDIT_STYLES)
   {
      if (!ctx->multi)
         rows[n++] = MSG_OVERLAY_EDIT_COPY_STYLE;
      if (*overlay_canvas.copied_style.kind)
         rows[n++] = MSG_OVERLAY_EDIT_PASTE_STYLE;
      if (!ctx->multi)
         rows[n++] = MSG_OVERLAY_EDIT_STORE_STYLE;
      rows[n++] = MSG_OVERLAY_EDIT_LOAD_STYLE;
   }
   else if (choice == MSG_OVERLAY_EDIT_LOAD_STYLE || choice == MSG_OVERLAY_EDIT_STORE_STYLE)
   {
      unsigned j;
      ctx->saving_style = choice == MSG_OVERLAY_EDIT_STORE_STYLE;
      for (j = 0; j < ARRAY_SIZE(bank->slots); j++)
         if (ctx->saving_style || overlay_editor_load_style(j, &bank->slots[j]))
            rows[n++] = (enum msg_hash_enums)(MSG_OVERLAY_EDIT_SLOT_1 + j);
      if (!n)
      {
         overlay_canvas_style_feedback(MSG_OVERLAY_STYLE_READ_FAILED);
         return;
      }
      if (!ctx->saving_style)
      {
         float w, h;
         ctx->browsing_styles = true;
         ctx->at_pointer = false;
         overlay_editor_bounds(index, true, &ctx->x, &ctx->y, &w, &h);
      }
   }
   else if (choice == MSG_OVERLAY_EDIT_TOOLS || choice == MSG_OVERLAY_EDIT_ARRANGE)
   {
      bool multi = bank->marked_count > 1;
      bool can_style = multi ? overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_FILL)
            : overlay_editor_can_adjust(index, OVERLAY_EDIT_FILL);
      bool locked = overlay_editor_locked(index);
      bool grouped = overlay_editor_grouped(index);
      unsigned j;
      if (multi)
         for (j = 0; j < bank->count; j++)
            if (bank->marked[j])
            {
               locked |= overlay_editor_locked(j);
               grouped |= overlay_editor_grouped(j);
            }
      ctx->bindings = false;
      if (multi)
      {
         rows[n++] = MSG_OVERLAY_EDIT_ALIGN;
         if (can_style || overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_PULSE))
            rows[n++] = MSG_OVERLAY_EDIT_STYLE;
      }
      else
      {
         if (overlay_editor_can_adjust(index, OVERLAY_EDIT_ANALOG_OUTPUT))
            rows[n++] = MSG_OVERLAY_EDIT_ANALOG_SETTINGS;
         if (overlay_editor_can_bind(index))
            rows[n++] = MSG_OVERLAY_EDIT_BINDING;
         if (can_style)
            rows[n++] = MSG_OVERLAY_EDIT_STYLE;
         if (overlay_editor_is_toggle(index))
         {
            rows[n++] = MSG_OVERLAY_EDIT_TEST_TOGGLE;
            ctx->toggle_dx = -2.0f * overlay_editor_switch_offset(index);
            overlay_editor_feel(index, &ctx->depth, &ctx->threshold, &ctx->digital);
         }
         else if (overlay_editor_can_adjust(index, OVERLAY_EDIT_DEPTH))
            rows[n++] = MSG_OVERLAY_EDIT_FEEL;
      }
      if (can_style)
         rows[n++] = MSG_OVERLAY_EDIT_STYLES;
      if (!locked)
      {
         if (multi || grouped)
            rows[n++] = MSG_OVERLAY_EDIT_TRANSFORM;
         rows[n++] = MSG_OVERLAY_EDIT_GROW;
         rows[n++] = MSG_OVERLAY_EDIT_SHRINK;
      }
      if (multi)
         rows[n++] = MSG_OVERLAY_EDIT_GROUP;
      if (grouped)
         rows[n++] = MSG_OVERLAY_EDIT_UNGROUP;
      rows[n++] = MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE;
      rows[n++] = MSG_OVERLAY_EDIT_LAYOUT_STYLE;
      rows[n++] = MSG_OVERLAY_EDIT_PAGE_STYLE;
      if (!multi && !locked)
      {
         bool eligible = overlay_editor_control_style(index) != 0;
         if (!eligible && overlay_button_paint(overlay_editor_art(index)))
         {
            char binding[96];
            unsigned j;
            overlay_editor_value(index, OVERLAY_EDIT_BINDING, binding, sizeof(binding));
            for (j = 0; j < ARRAY_SIZE(overlay_button_marks); j++)
               if (!strcmp(binding, overlay_button_marks[j].binding))
               {
                  eligible = true;
                  break;
               }
         }
         if (eligible)
            rows[n++] = MSG_OVERLAY_EDIT_CONTROL_STYLE;
      }
      rows[n++] = MSG_OVERLAY_EDIT_BATCH_OVERVIEW;
      rows[n++] = MSG_OVERLAY_EDIT_BATCH_OPEN;
      rows[n++] = MSG_OVERLAY_EDIT_REPEAT_OPEN;
      rows[n++] = MSG_OVERLAY_EDIT_FRONT;
      rows[n++] = MSG_OVERLAY_EDIT_BACK;
      rows[n++] = locked ? MSG_OVERLAY_EDIT_UNLOCK : MSG_OVERLAY_EDIT_LOCK;
      rows[n++] = MSG_OVERLAY_EDIT_SNAPPING;
      rows[n++] = MSG_OVERLAY_EDIT_ZOOM;
      rows[n++] = MSG_OVERLAY_EDIT_FIT_SELECTION;
      rows[n++] = MSG_OVERLAY_EDIT_LAYERS;
   }
   else if (choice == MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE
         || choice == MSG_OVERLAY_EDIT_LAYOUT_STYLE || choice == MSG_OVERLAY_EDIT_PAGE_STYLE
         || choice == MSG_OVERLAY_EDIT_CONTROL_STYLE)
   {
      unsigned current = choice == MSG_OVERLAY_EDIT_CONTROL_STYLE
            ? overlay_editor_control_style(index) : choice == MSG_OVERLAY_EDIT_PAGE_STYLE
            ? overlay_editor_page_style() : overlay_editor_layout_style();
      ctx->open = false;
      overlay_canvas.style_scope = choice;
      overlay_canvas.style_focus = choice == MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE
            ? overlay_canvas_configured_style()+1
            : (current ? current : OVERLAY_BUTTONS_AUTO + 1);
      bank->refresh = true;
      overlay_canvas_publish();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_BATCH_OPEN || choice == MSG_OVERLAY_EDIT_BATCH_OVERVIEW)
   {
      ctx->open = false;
      overlay_canvas_batch_open(menu_st, index, choice == MSG_OVERLAY_EDIT_BATCH_OPEN);
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_REPEAT_OPEN)
   {
      ctx->open = false;
      overlay_canvas_repeat_open(index);
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_SNAPPING)
   {
      rows[n++] = MSG_OVERLAY_EDIT_SNAP_BAR;
      if (overlay_canvas.snap != 1)
         rows[n++] = MSG_OVERLAY_EDIT_SNAP;
      if (overlay_canvas.snap != 2)
         rows[n++] = MSG_OVERLAY_EDIT_GRID;
      if (overlay_canvas.snap)
         rows[n++] = MSG_OVERLAY_EDIT_NO_SNAP;
   }
   else if (choice == MSG_OVERLAY_EDIT_COPY_STYLE)
   {
      struct overlay_v2_style style;
      if (input_overlay_v2_style_parse(overlay_editor_art(index), &style))
      {
         overlay_canvas.copied_style = style;
         overlay_canvas_style_feedback(MSG_OVERLAY_STYLE_COPIED);
         return;
      }
   }
   else if (choice == MSG_OVERLAY_EDIT_TRANSFORM)
   {
      rows[n++] = MSG_OVERLAY_EDIT_GROW;
      rows[n++] = MSG_OVERLAY_EDIT_SHRINK;
      rows[n++] = MSG_OVERLAY_EDIT_TURN_RIGHT;
      rows[n++] = MSG_OVERLAY_EDIT_TURN_LEFT;
      rows[n++] = MSG_OVERLAY_EDIT_MIRROR_X;
      rows[n++] = MSG_OVERLAY_EDIT_MIRROR_Y;
      rows[n++] = MSG_OVERLAY_EDIT_WIDEN;
      rows[n++] = MSG_OVERLAY_EDIT_NARROW;
      rows[n++] = MSG_OVERLAY_EDIT_TALLER;
      rows[n++] = MSG_OVERLAY_EDIT_SHORTER;
   }
   else if (choice == MSG_OVERLAY_EDIT_ALIGN)
   {
      if (!bank->alignment)
         bank->alignment = (struct overlay_arrange_preview*)calloc(
               bank->count, sizeof(*bank->alignment));
      if (bank->alignment)
      {
         ctx->open = false;
         overlay_canvas.align_drag = false;
         overlay_canvas_align_focus(1);
         return;
      }
   }
   else if (choice == MSG_OVERLAY_EDIT_ANALOG_SETTINGS)
   {
      ctx->style = true;
      ctx->track_light = overlay_editor_track_light(index);
      rows[n++] = MSG_OVERLAY_EDIT_ANALOG_OUTPUT;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_STICK_DEADZONE))
      {
         rows[n++] = MSG_OVERLAY_EDIT_STICK_DEADZONE;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_SENSITIVITY;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_TRAVEL;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_FLOATING;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_GATE;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_SPRING;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_DAMPING;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_REACTIVE;
         rows[n++] = MSG_OVERLAY_EDIT_STICK_HAPTICS;
         if (overlay_editor_can_adjust(index, OVERLAY_EDIT_GRIP_BUTTON))
            rows[n++] = MSG_OVERLAY_EDIT_GRIP_BUTTON;
         rows[n++] = MSG_OVERLAY_EDIT_TEST_STICK;
      }
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_TURN_LIMIT))
         rows[n++] = MSG_OVERLAY_EDIT_TURN_LIMIT;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_HOLD_POSITION))
         rows[n++] = MSG_OVERLAY_EDIT_HOLD_POSITION;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_DETENTS))
         rows[n++] = MSG_OVERLAY_EDIT_DETENTS;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_TRACK_WIDTH))
         rows[n++] = MSG_OVERLAY_EDIT_TRACK_WIDTH;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_TRACK_LIGHT))
         rows[n++] = MSG_OVERLAY_EDIT_TRACK_LIGHT;
   }
   else if ((choice >= MSG_OVERLAY_EDIT_STICK_DEADZONE && choice <= MSG_OVERLAY_EDIT_GRIP_BUTTON) ||
         choice == MSG_OVERLAY_EDIT_ANALOG_OUTPUT ||
         choice == MSG_OVERLAY_EDIT_TRACK_WIDTH || choice == MSG_OVERLAY_EDIT_TRACK_LIGHT ||
         choice == MSG_OVERLAY_EDIT_DETENTS ||
         choice == MSG_OVERLAY_EDIT_TURN_LIMIT || choice == MSG_OVERLAY_EDIT_HOLD_POSITION)
   {
      bool at_limit;
      changed = overlay_editor_adjust_step(index, overlay_canvas_style_prop(choice), delta, &at_limit);
      if (changed && choice == MSG_OVERLAY_EDIT_TRACK_WIDTH)
         bank->geometry_revision++;
      if (changed && (choice == MSG_OVERLAY_EDIT_TURN_LIMIT || choice == MSG_OVERLAY_EDIT_DETENTS))
      {
         unsigned ring = overlay_editor_group_parent(index);
         if (ring < bank->count && ring != index &&
               !strncmp(overlay_editor_art(ring), "@shape/dial-", 12))
         {
            bank->sprites[ring].restyled = true;
            overlay_canvas_invalidate_preview(&bank->sprites[ring]);
            bank->next_preview = MIN(ring, bank->next_preview);
         }
      }
      if (changed || at_limit)
      {
         ctx->open = bank->refresh = true;
         ctx->track_light = overlay_editor_track_light(index);
         overlay_canvas_style_values(ctx, index);
         if (at_limit)
         {
            overlay_canvas_publish();
            return;
         }
      }
   }
   else if (choice == MSG_OVERLAY_EDIT_FEEL)
   {
      ctx->style = true;
      rows[n++] = MSG_OVERLAY_EDIT_DEPTH;
      rows[n++] = overlay_editor_can_adjust(index, OVERLAY_EDIT_DETENT)
            ? MSG_OVERLAY_EDIT_DETENT : MSG_OVERLAY_EDIT_SLIDE;
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_DIGITAL_THRESHOLD))
         rows[n++] = MSG_OVERLAY_EDIT_DIGITAL_THRESHOLD;
      rows[n++] = MSG_OVERLAY_EDIT_TEST_TRAVEL;
   }
   else if (choice == MSG_OVERLAY_EDIT_SHAPE && !ctx->style)
   {
      float w, h;
      ctx->style = true;
      ctx->at_pointer = false;
      overlay_editor_bounds(index, true, &ctx->x, &ctx->y, &w, &h);
      n = overlay_canvas_shape_rows(rows, index, false);
   }
   else if ((choice == MSG_OVERLAY_EDIT_FILL || choice == MSG_OVERLAY_EDIT_STROKE)
         && !ctx->gallery && action != MENU_ACTION_LEFT && action != MENU_ACTION_RIGHT)
   {
      struct overlay_v2_style style;
      float w, h;
      overlay_editor_bounds(index, true, &ctx->x, &ctx->y, &w, &h);
      ctx->finishes = ctx->gradients = false;
      ctx->open = ctx->gallery = ctx->colors = true;
      ctx->custom = false;
      ctx->color = 0;
      ctx->tile = ARRAY_SIZE(canvas_palette);
      if (input_overlay_v2_style_parse(overlay_editor_art(index), &style))
      {
         unsigned j;
         ctx->color = choice == MSG_OVERLAY_EDIT_FILL ? style.fill : style.stroke;
         for (j = 0; j < ARRAY_SIZE(canvas_palette); j++)
            if (canvas_palette[j] == ctx->color)
               ctx->tile = j;
      }
      bank->refresh = true;
      overlay_canvas_preview_choice(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_publish();
      return;
   }
   else if ((choice == MSG_OVERLAY_EDIT_GRADIENT || choice == MSG_OVERLAY_EDIT_FINISH) && !ctx->gallery &&
         action != MENU_ACTION_LEFT && action != MENU_ACTION_RIGHT)
   {
      struct overlay_v2_style style;
      float w, h;
      overlay_editor_bounds(index, true, &ctx->x, &ctx->y, &w, &h);
      ctx->colors = false;
      ctx->open = ctx->gallery = true;
      ctx->finishes = choice == MSG_OVERLAY_EDIT_FINISH;
      ctx->gradients = !ctx->finishes;
      ctx->tile = input_overlay_v2_style_parse(overlay_editor_art(index), &style)
            ? (ctx->finishes ? style.finish : style.gradient) : 0;
      if (ctx->finishes)
      {
         unsigned j;
         for (j = 0; j < OVERLAY_FINISH_COUNT; j++)
            if (!bank->finishes[j])
            {
               char ref[64];
               snprintf(ref, sizeof(ref), "@shape/circle/1670d6ff/144681ff/4/s%u", j);
               bank->finishes[j] = overlay_canvas_make_preview(
                     j ? ref : "@shape/circle/1670d6ff/144681ff/4", 96, 96,
                     menu_st->driver_ctx->set_texture != NULL);
            }
      }
      bank->refresh = true;
      overlay_canvas_preview_choice(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_publish();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_SHAPE && !ctx->gallery &&
         action != MENU_ACTION_LEFT && action != MENU_ACTION_RIGHT)
   {
      char buf[48];
      const char *current = overlay_editor_value(index, OVERLAY_EDIT_SHAPE, buf, sizeof(buf));
      unsigned j, side;
      float w, h;
      overlay_editor_bounds(index, true, &ctx->x, &ctx->y, &w, &h);
      ctx->finishes = ctx->gradients = ctx->colors = false;
      ctx->open = ctx->gallery = true;
      ctx->tile = 0;
      side = overlay_canvas_shape_resolution(dims, ctx);
      for (j = 0; j < CANVAS_SHAPE_COUNT; j++)
      {
         if (!strcmp(current, canvas_shapes[j]))
            ctx->tile = j;
         if (!bank->tiles[j])
         {
            char ref[64];
            snprintf(ref, sizeof(ref), "@shape/%s", canvas_shapes[j]);
            bank->tiles[j] = overlay_canvas_make_preview(ref, side,
                  !strcmp(canvas_shapes[j], "capsule") ? side / 2 : side,
                  menu_st->driver_ctx->set_texture != NULL);
         }
      }
      bank->refresh = true;
      overlay_canvas_preview_choice(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_publish();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_WIDTH || choice == MSG_OVERLAY_EDIT_HEIGHT ||
         choice == MSG_OVERLAY_EDIT_HIT_WIDTH || choice == MSG_OVERLAY_EDIT_HIT_HEIGHT ||
         choice == MSG_OVERLAY_EDIT_MATCH_TOUCH)
   {
      changed = choice == MSG_OVERLAY_EDIT_MATCH_TOUCH
            ? overlay_editor_match_touch(index)
            : overlay_editor_adjust(index, overlay_canvas_style_prop(choice), delta);
      ctx->open = true;
      if (changed)
      {
         bank->geometry_revision++;
         bank->planned = false;
         overlay_canvas_style_values(ctx, index);
      }
   }
   else if (choice == MSG_OVERLAY_EDIT_STYLE)
   {
      float w, h;
      ctx->style = true;
      ctx->at_pointer = false;
      overlay_editor_bounds(index, true, &ctx->x, &ctx->y, &w, &h);
      if (bank->marked_count > 1)
         n = overlay_canvas_selection_rows(rows, bank);
      else
         n = overlay_canvas_shape_rows(rows, index, true);
   }
   else if (choice == MSG_OVERLAY_EDIT_BINDING && !ctx->bindings)
   {
      ctx->open = false;
      overlay_canvas_binding_open(index);
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_MORE_BINDS)
   {
      unsigned count = overlay_editor_binding_count();
      unsigned start = ctx->bindings ? ctx->binding_first + 6 : 0;
      overlay_editor_value(index, OVERLAY_EDIT_BINDING, ctx->current_binding, sizeof(ctx->current_binding));
      if (!ctx->bindings)
      {
         unsigned j;
         for (j = 0; j < count; j++)
            if (!strcmp(overlay_editor_binding_label(j), ctx->current_binding))
            {
               start = j / 6 * 6;
               break;
            }
      }
      ctx->bindings = true;
      ctx->binding_first = start < count ? start : 0;
      while (n < 6 && ctx->binding_first + n < count)
         rows[n++] = MSG_OVERLAY_EDIT_BINDING;
      if (count > 6)
         rows[n++] = MSG_OVERLAY_EDIT_MORE_BINDS;
   }
   else if (choice == MSG_OVERLAY_EDIT_BINDING)
      changed = overlay_editor_bind(index, ctx->binding_first + ctx->focus);
   else if (choice == MSG_OVERLAY_EDIT_LAYERS)
   {
      overlay_canvas_layers_open();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_FIT_SELECTION)
   {
      overlay_canvas_fit_selection();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_ZOOM)
   {
      overlay_canvas_navigate_open();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_SNAP_BAR)
   {
      overlay_canvas_snap_open();
      return;
   }
   else if (choice == MSG_OVERLAY_EDIT_SNAP || choice == MSG_OVERLAY_EDIT_GRID ||
         choice == MSG_OVERLAY_EDIT_NO_SNAP)
   {
      overlay_canvas.snap = choice == MSG_OVERLAY_EDIT_SNAP ? 1 :
            choice == MSG_OVERLAY_EDIT_GRID ? 2 : 0;
      bank->refresh = true;
      overlay_canvas_publish();
      return;
   }
   else if (choice >= MSG_OVERLAY_EDIT_ROW && choice <= MSG_OVERLAY_EDIT_SHORTER)
   {
      static const enum overlay_arrange_action actions[] = {
         OVERLAY_ARRANGE_ROW, OVERLAY_ARRANGE_COLUMN, OVERLAY_ARRANGE_SPACE_X,
         OVERLAY_ARRANGE_SPACE_Y, OVERLAY_ARRANGE_GROW, OVERLAY_ARRANGE_SHRINK,
         OVERLAY_ARRANGE_GROUP, OVERLAY_ARRANGE_UNGROUP, OVERLAY_ARRANGE_LOCK,
         OVERLAY_ARRANGE_UNLOCK, OVERLAY_ARRANGE_FRONT, OVERLAY_ARRANGE_BACK,
         OVERLAY_ARRANGE_TURN_RIGHT, OVERLAY_ARRANGE_TURN_LEFT,
         OVERLAY_ARRANGE_MIRROR_X, OVERLAY_ARRANGE_MIRROR_Y,
         OVERLAY_ARRANGE_WIDEN, OVERLAY_ARRANGE_NARROW,
         OVERLAY_ARRANGE_TALLER, OVERLAY_ARRANGE_SHORTER
      };
      enum overlay_arrange_action op = actions[choice - MSG_OVERLAY_EDIT_ROW];
      changed = overlay_editor_arrange(index, bank->marked_count > 1 ? bank->marked : NULL,
            bank->count, op, &first, &total);
      if (changed && (op == OVERLAY_ARRANGE_GROUP || op == OVERLAY_ARRANGE_UNGROUP))
      {
         free(bank->layer_index);
         bank->layer_index = NULL;
      }
      /* Keep the same action focused for repeated adjustments. */
      if (ctx->tool_count && ctx->tools[0] == MSG_OVERLAY_EDIT_GROW)
      {
         ctx->open = true;
         if (!changed)
         {
            overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_TRANSFORM_LIMIT);
            bank->refresh = true;
            overlay_canvas_publish();
            return;
         }
      }
      if (changed && (op == OVERLAY_ARRANGE_GROW || op == OVERLAY_ARRANGE_SHRINK))
         bank->planned = false;
      if (changed && (op == OVERLAY_ARRANGE_FRONT || op == OVERLAY_ARRANGE_BACK))
      {
         unsigned j;
         overlay_canvas_inserted(menu_st, first, true);
         bank = overlay_canvas.bank;
         if (bank && total > 1)
         {
            for (j = first; j < first + total; j++)
               bank->marked[j] = true;
            bank->marked_count = total;
            bank->refresh = true;
            overlay_canvas_publish();
         }
         return;
      }
   }
   else if (choice == MSG_OVERLAY_EDIT_EFFECT_SPEED ||
         choice == MSG_OVERLAY_EDIT_PULSE || choice == MSG_OVERLAY_EDIT_DEPTH ||
         choice == MSG_OVERLAY_EDIT_SLIDE ||
         choice == MSG_OVERLAY_EDIT_DETENT || choice == MSG_OVERLAY_EDIT_DIGITAL_THRESHOLD)
   {
      bool at_limit;
      bool multi = bank->marked_count > 1;
      changed = multi ? overlay_editor_adjust_effect(index, bank->marked, bank->count,
            overlay_canvas_style_prop(choice), delta, &at_limit, bank->modified)
            : overlay_editor_adjust_step(index, overlay_canvas_style_prop(choice), delta, &at_limit);
      if (at_limit)
      {
         ctx->open = true;
         bank->refresh = true;
         overlay_canvas_publish();
         return;
      }
      if (changed)
      {
         unsigned j;
         for (j = multi ? 0 : index; j < (multi ? bank->count : index + 1); j++)
         {
            if (multi && (!bank->marked[j] || !bank->modified[j]))
               continue;
            bank->test_index = 0;
            overlay_canvas_refresh_motion(&bank->sprites[j].motion, j, choice);
         }
         ctx->open = true;
         overlay_canvas_style_values(ctx, index);
      }
   }
   else
   {
      if (choice == MSG_OVERLAY_EDIT_PASTE_STYLE)
      {
         if (overlay_editor_paste_style(index, ctx->multi ? bank->marked : NULL,
                  bank->count, source, &changed, bank->modified))
         {
            overlay_canvas_style_feedback(changed ? MSG_OVERLAY_STYLE_APPLIED : MSG_OVERLAY_STYLE_MATCH);
            if (!changed)
               return;
         }
      }
      else if (ctx->multi || (ctx->gallery && (ctx->gradients || ctx->finishes)))
      {
         uint32_t picked = ctx->color;
         if (ctx->gallery && !ctx->custom)
            picked = ctx->colors ? canvas_palette[ctx->tile] : ctx->tile;
         changed = overlay_editor_selection_style(index, ctx->multi ? bank->marked : NULL, bank->count,
               overlay_canvas_style_prop(choice), picked, ctx->gallery ? 0 : delta, bank->modified);
         ctx->custom = ctx->gallery = false;
      }
      else if (ctx->gallery)
      {
         changed = ctx->colors ? overlay_editor_choose_color(index,
               overlay_canvas_style_prop(choice), ctx->custom ? ctx->color : canvas_palette[ctx->tile])
               : overlay_editor_choose_shape(index, canvas_shapes[ctx->tile]);
         ctx->custom = ctx->gallery = false;
      }
      else
      {
         bool at_limit;
         changed = overlay_editor_adjust_step(index, overlay_canvas_style_prop(choice),
               delta, &at_limit);
         if (at_limit)
         {
            ctx->open = true;
            bank->refresh = true;
            overlay_canvas_publish();
            return;
         }
      }
      if (changed)
      {
         unsigned j;
         if (choice == MSG_OVERLAY_EDIT_SHAPE)
         {
            unsigned count = ctx->multi ? overlay_canvas_selection_rows(rows, bank)
                  : overlay_canvas_shape_rows(rows, index, ctx->tools[1] == MSG_OVERLAY_EDIT_FILL);
            rows[count++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
            ctx->tool_count = count;
            /* Choosing a capsule can also resize the artwork. */
            bank->geometry_revision++;
            bank->planned = false;
         }
         /* Published frames retain their previews. */
         for (j = ctx->multi ? 0 : index; j < (ctx->multi ? bank->count : index + 1); j++)
         {
            struct canvas_sprite *sprite = &bank->sprites[j];
            if (ctx->multi && (!bank->marked[j] || !bank->modified[j]))
               continue;
            bank->test_index = 0;
            sprite->restyled = true;
            overlay_canvas_invalidate_preview(sprite);
            bank->next_preview = MIN(j, bank->next_preview);
         }
         if (choice != MSG_OVERLAY_EDIT_PASTE_STYLE)
         {
            ctx->open = true;
            overlay_canvas_style_values(ctx, index);
         }
      }
   }
   if (n)
   {
      rows[n++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
      ctx->tool_count = n;
      if (ctx->style)
         overlay_canvas_style_values(ctx, index);
      ctx->focus = 0;
      ctx->open = true;
      if (ctx->browsing_styles)
         overlay_canvas_preview_choice(menu_st->driver_ctx->set_texture != NULL);
   }
   else if (changed)
   {
      if (!ctx->style && choice != MSG_OVERLAY_EDIT_PASTE_STYLE)
         bank->geometry_revision++;
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
   else
   {
      const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_ERROR);
      runloop_msg_queue_push(msg, strlen(msg), 1, 150, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   bank->refresh = true;
   overlay_canvas_publish();
}
