/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The input thread owns the pending controls. Published frames receive
 * only the visible page of bindings. The QR session draws its own packed grid. */
static size_t overlay_canvas_qr_write(char *out, size_t cap, void *ctx)
{
   const struct canvas_bank *bank = overlay_canvas.bank;
   return overlay_editor_qr_write(out, cap, *overlay_canvas.selection,
         bank->marked_count > 1 ? bank->marked : NULL, (enum overlay_qr_error*)ctx);
}

static size_t overlay_canvas_qr_write_page(char *out, size_t cap, void *ctx)
{
   return overlay_editor_qr_write_page(out, cap, (enum overlay_qr_error*)ctx);
}

static void overlay_canvas_qr_receive(char *text, void *ctx)
{
   struct canvas_qr_view *qr = (struct canvas_qr_view*)ctx;
   const char *name;
   overlay_canvas.pending_qr = overlay_editor_qr_read(text);
   name = overlay_editor_qr_page_name(overlay_canvas.pending_qr);
   qr->page = name != NULL;
   snprintf(qr->name, sizeof(qr->name), "%s", name ? name : "");
   qr->first = 0;
   qr->total = overlay_editor_qr_page(overlay_canvas.pending_qr,
         0, qr->rows, ARRAY_SIZE(qr->rows));
}

static unsigned overlay_canvas_qr_buttons(const struct canvas_qr_view *qr)
{
   return qr->mode == CANVAS_QR_IMPORT || (qr->mode == CANVAS_QR_CONFIRM
         && qr->total > ARRAY_SIZE(qr->rows)) ? 3 : 2;
}

static void overlay_canvas_qr_message(enum msg_hash_enums id)
{
   const char *msg = msg_hash_to_str(id);
   runloop_msg_queue_push(msg, strlen(msg), 1, 150, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static void overlay_canvas_qr_open(enum msg_hash_enums choice)
{
   bool share = choice != MSG_OVERLAY_QR_IMPORT;
   bool page = choice == MSG_OVERLAY_QR_SHARE_PAGE;
   enum overlay_qr_error error = OVERLAY_QR_OK;
   if (!menu_qr_open(page ? overlay_canvas_qr_write_page :
            share ? overlay_canvas_qr_write : NULL, &error))
   {
      enum msg_hash_enums msg = MSG_OVERLAY_QR_FAILED;
      switch (error)
      {
         case OVERLAY_QR_RASTER: msg = MSG_OVERLAY_QR_RASTER; break;
         case OVERLAY_QR_TOO_MANY: msg = MSG_OVERLAY_QR_TOO_MANY; break;
         case OVERLAY_QR_TOO_LARGE: msg = MSG_OVERLAY_QR_TOO_LARGE; break;
         case OVERLAY_QR_UNSUPPORTED: msg = MSG_OVERLAY_QR_INVALID; break;
         default: break;
      }
      if (page && error != OVERLAY_QR_OK && error != OVERLAY_QR_RASTER)
         msg = MSG_OVERLAY_QR_PAGE_FAILED;
      overlay_canvas_qr_message(msg);
      return;
   }
   overlay_canvas.qr.page = page;
   overlay_canvas.qr.mode = share ? CANVAS_QR_SHARE : CANVAS_QR_IMPORT;
   overlay_canvas.qr.focus = share ? 0 : 1;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_qr_input(struct menu_state *menu_st,
      enum menu_action action, unsigned dims, bool down, bool right, int x, int y)
{
   struct canvas_qr_view *qr = &overlay_canvas.qr;
   unsigned count = overlay_canvas_qr_buttons(qr);
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   bool inside = x >= 0 && x < (int)w && y < (int)h
         && y >= (int)h - overlay_canvas_compare_bar(dims);
   unsigned button = inside ? (((unsigned)x + 1) * count - 1) / w : count;
   bool accept = action == MENU_ACTION_OK;
   bool cancel = action == MENU_ACTION_CANCEL || right ||
         (qr->mode != CANVAS_QR_CONFIRM && !menu_qr_active());
   unsigned old = qr->focus;
   if (action == MENU_ACTION_LEFT)
      qr->focus = (old + count - 1) % count;
   if (action == MENU_ACTION_RIGHT)
      qr->focus = (old + 1) % count;
   if (down && !overlay_canvas.pressed)
   {
      overlay_canvas.choosing = inside;
      if (inside)
         qr->focus = button;
   }
   if (overlay_canvas.choosing)
   {
      if (down && button != qr->focus)
         overlay_canvas.choosing = false;
      else if (!down)
         accept = true;
   }
   overlay_canvas.pressed = down;
   if (cancel || (accept && !qr->focus))
      overlay_canvas_qr_end();
   else if (qr->mode == CANVAS_QR_IMPORT)
   {
      if (menu_qr_consume(overlay_canvas_qr_receive, qr))
      {
         const char *missing = overlay_editor_qr_missing_target(overlay_canvas.pending_qr);
         overlay_canvas.choosing = false;
         if (missing)
         {
            char msg[256];
            snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_OVERLAY_QR_MISSING_PAGE), missing);
            runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
            overlay_editor_qr_free(overlay_canvas.pending_qr);
            overlay_canvas.pending_qr = NULL;
         }
         else if (overlay_canvas.pending_qr)
         {
            menu_qr_close();
            qr->mode = CANVAS_QR_CONFIRM;
            qr->focus = 0;
         }
         else
            overlay_canvas_qr_message(MSG_OVERLAY_QR_INVALID);
         overlay_canvas.bank->refresh = true;
      }
      else if (accept)
         menu_qr_request_paste(qr->focus == 2);
   }
   else if (accept && qr->mode == CANVAS_QR_SHARE)
      menu_qr_request_copy_image();
   else if (accept && count == 3 && qr->focus == 1)
   {
      qr->first += ARRAY_SIZE(qr->rows);
      if (qr->first >= qr->total)
         qr->first = 0;
      overlay_editor_qr_page(overlay_canvas.pending_qr, qr->first,
            qr->rows, ARRAY_SIZE(qr->rows));
      overlay_canvas.bank->refresh = true;
   }
   else if (accept)
   {
      unsigned added;
      bool page = qr->page;
      bool ok = overlay_editor_qr_insert(overlay_canvas.pending_qr,
            overlay_canvas.context.x, overlay_canvas.context.y, &added);
      overlay_canvas_qr_end();
      if (ok)
      {
         overlay_canvas_inserted(menu_st, added, page);
         overlay_canvas.pressed = down;
         return;
      }
      overlay_canvas_qr_message(MSG_OVERLAY_QR_INVALID);
   }
   if (accept || cancel)
      overlay_canvas.choosing = false;
   if (!qr->mode || old != qr->focus)
      overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_qr_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_label_t label, const struct canvas_qr_view *qr)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_compare_bar(dims);
   bool share = qr->mode == CANVAS_QR_SHARE;
   bool confirm = qr->mode == CANVAS_QR_CONFIRM;
   int count = overlay_canvas_qr_buttons(qr);
   int i;
   rect(ctx, dims, 0, 0, w, h, 0xff191e24);
   label(ctx, dims, w / 2, bar / 2, MIN(bar / 2, w / 14),
         msg_hash_to_str(share ? (qr->page ? MSG_OVERLAY_QR_SHARE_PAGE : MSG_OVERLAY_QR_SHARE)
            : confirm && qr->page ? MSG_OVERLAY_QR_ADD_PAGE : MSG_OVERLAY_QR_IMPORT),
         0xffffffff);
   if (confirm)
   {
      char range[96];
      int rows = MIN(qr->total - qr->first, ARRAY_SIZE(qr->rows));
      int step = MIN(bar, (h - 2 * bar) / (rows + 1));
      int y = (h - rows * step) / 2;
      snprintf(range, sizeof(range), "%s%s%u - %u / %u",
            qr->name, *qr->name ? "   " : "",
            qr->first + 1, qr->first + rows, qr->total);
      label(ctx, dims, w / 2, y, MIN(step / 2,
               MAX(1, (int)(w * 3 / (2 * (strlen(range) + 1))))), range, 0xff48dacc);
      for (i = 0; i < rows; i++)
      {
         const char *text = qr->rows[i];
         y += step;
         label(ctx, dims, w / 2, y, MIN(step / 2,
               MAX(1, (int)(w * 3 / (2 * (strlen(text) + 1))))), text, 0xffffffff);
      }
   }
   else if (!share)
   {
      const char *text = msg_hash_to_str(MSG_OVERLAY_QR_HELP);
      label(ctx, dims, w / 2, h / 2, MIN(bar / 2,
               MAX(1, (int)(w * 3 / (2 * (strlen(text) + 1))))), text, 0xffffffff);
   }
   for (i = 0; i < count; i++)
   {
      int x = i * w / count;
      int width = (i + 1) * w / count - x;
      bool focus = (unsigned)i == qr->focus;
      enum msg_hash_enums id = !i ? MSG_OVERLAY_QR_CLOSE :
            share ? MSG_OVERLAY_QR_COPY :
            confirm ? (i != count - 1 ? MENU_ENUM_LABEL_VALUE_MEDIA_NEXT_PAGE :
                  qr->page ? MSG_OVERLAY_QR_ADD_PAGE : MSG_OVERLAY_QR_INSERT) :
            i == 1 ? MSG_OVERLAY_QR_PASTE : MSG_OVERLAY_QR_SCAN;
      rect(ctx, dims, x, h - bar, width, bar, focus ? 0xff48dacc : 0xff343c47);
      label(ctx, dims, x + width / 2, h - bar / 2, MIN(bar / 2, width / 9),
            msg_hash_to_str(id), focus ? 0xff101418 : 0xffffffff);
   }
}
