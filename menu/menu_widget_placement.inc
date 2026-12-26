/* Widget placement shares the overlay canvas drawing callbacks and toolbar.
 * Publish only the anchor. The normal widget renderer supplies the live sample. */
/* A single atomic snapshot keeps the target and position together. */
#define WIDGET_LOAD_BIT 64
#define WIDGET_NOTIFICATION_BIT 32
#define WIDGET_CORE_MESSAGE_BIT 16
#define WIDGET_POSITION_MASK 15

int menu_load_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pos = config_get_ptr()->uints.widget_load_position;
   widget_latched = true;
   retro_atomic_store_release_int(&widget_anchor, WIDGET_LOAD_BIT |
         (pos >= 1 && pos <= 3 ? pos : 2));
   return 0;
}

int menu_notification_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pos = config_get_ptr()->uints.widget_notification_position;
   widget_latched = true;
   retro_atomic_store_release_int(&widget_anchor, WIDGET_NOTIFICATION_BIT |
         (pos >= 6 && pos <= 8 ? pos : RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT));
   return 0;
}

int menu_core_message_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pos = config_get_ptr()->uints.widget_core_message_position;
   widget_latched = true;
   retro_atomic_store_release_int(&widget_anchor, WIDGET_CORE_MESSAGE_BIT |
         (pos >= 1 && pos <= 8 ? pos : RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT));
   return 0;
}

int menu_widget_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pos = config_get_ptr()->uints.widget_volume_position;
   widget_latched = true;
   retro_atomic_store_release_int(&widget_anchor, pos >= 1 && pos <= 8 ? pos : 1);
   return 0;
}

bool menu_widget_placement_preview(video_frame_info_t *frame)
{
   int pos = retro_atomic_load_acquire_int(&widget_anchor);
   if (!pos)
      return false;
   if (pos & WIDGET_LOAD_BIT)
   {
      frame->widget_load_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_load_placing = true;
      return true;
   }
   if (pos & WIDGET_NOTIFICATION_BIT)
   {
      frame->widget_notification_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_notification_placing = true;
      return true;
   }
   if (pos & WIDGET_CORE_MESSAGE_BIT)
   {
      frame->widget_core_message_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_core_message_placing = true;
      return true;
   }
   frame->widget_volume_position = (uint8_t)pos;
   frame->widget_volume_placing = true;
   return true;
}

static bool widget_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   int draft = retro_atomic_load_acquire_int(&widget_anchor);
   int pos = draft & WIDGET_POSITION_MASK;
   enum msg_hash_enums name = draft & WIDGET_LOAD_BIT
         ? (pos == 1 ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP
            : pos == 3 ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM
            : MSG_WIDGET_CENTER)
         : (enum msg_hash_enums)(MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP_LEFT + pos - 1);
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h);
   if (!pos || !w || h <= bar)
      return false;
   rect(ctx, dims, 0, bar, w, h-bar, 0xff10212b);
   rect(ctx, dims, 0, 0, w, bar, 0xff354f61);
   label(ctx, dims, w/8, bar/2, bar/3,
         msg_hash_to_str(MSG_OVERLAY_EDIT_TRACE_CANCEL), 0xffffffff);
   label(ctx, dims, w/2, bar/2, bar/3, msg_hash_to_str(name), 0xff48d8cc);
   label(ctx, dims, 7*w/8, bar/2, bar/3,
         msg_hash_to_str(MSG_WIDGET_APPLY), 0xffffffff);
   return true;
}

static void widget_placement_input(struct menu_state *menu_st,
      enum menu_action action, unsigned dims)
{
   menu_input_pointer_hw_state_t *hw = &menu_st->input_pointer_hw_state;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h);
   int draft = retro_atomic_load_acquire_int(&widget_anchor);
   int target = draft & ~WIDGET_POSITION_MASK;
   int pos = draft & WIDGET_POSITION_MASK;
   int cell = target == WIDGET_LOAD_BIT ? (pos - 1) * 3 : (pos <= 4 ? pos - 1 : pos);
   int x = cell % 3, y = cell / 3;
   bool down = menu_st->input_state.pointer.type != MENU_POINTER_DISABLED
         && (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT);
   static bool dragging;
   if (!down)
   {
      widget_latched = false;
      dragging = false;
   }
   if (down && !widget_latched && w && h > bar)
   {
      int px = VIDEO_POS_X(hw->pos), py = VIDEO_POS_Y(hw->pos);
      if (py < bar && !dragging)
      {
         if (px < w/4)
            action = MENU_ACTION_CANCEL;
         else if (px >= 3*w/4)
            action = MENU_ACTION_OK;
      }
      else
      {
         dragging = true;
         x = MIN(2, MAX(0, px * 3 / w));
         y = MIN(2, MAX(0, (py-bar) * 3 / (h-bar)));
      }
   }
   switch (action)
   {
      case MENU_ACTION_LEFT:  x = MAX(0, x-1); if (y == 1) x = 0; break;
      case MENU_ACTION_RIGHT: x = MIN(2, x+1); if (y == 1) x = 2; break;
      case MENU_ACTION_UP:    y = MAX(0, y-1); if (x == 1) y = 0; break;
      case MENU_ACTION_DOWN:  y = MIN(2, y+1); if (x == 1) y = 2; break;
      case MENU_ACTION_OK:
      case MENU_ACTION_CANCEL:
         if (action == MENU_ACTION_OK)
         {
            settings_t *s = config_get_ptr();
            unsigned *setting = target == WIDGET_LOAD_BIT
                  ? &s->uints.widget_load_position
                  : target == WIDGET_NOTIFICATION_BIT
                  ? &s->uints.widget_notification_position
                  : target == WIDGET_CORE_MESSAGE_BIT
                  ? &s->uints.widget_core_message_position
                  : &s->uints.widget_volume_position;
            if (*setting != (unsigned)pos)
            {
               *setting = pos;
               s->flags |= SETTINGS_FLG_MODIFIED;
            }
         }
         retro_atomic_store_release_int(&widget_anchor, 0);
         dragging = false;
         color_grid.closing = true;
         settings_redraw = true;
         return;
      default: break;
   }
   if (target == WIDGET_LOAD_BIT)
   {
      retro_atomic_store_release_int(&widget_anchor, target | (y + 1));
      return;
   }
   /* The queue grows upward from the bottom edge. */
   if (target == WIDGET_NOTIFICATION_BIT)
      y = 2;
   cell = y * 3 + x;
   if (cell != 4)
      retro_atomic_store_release_int(&widget_anchor, target | (cell < 4 ? cell+1 : cell));
}
