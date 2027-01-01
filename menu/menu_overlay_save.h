#ifndef MENU_OVERLAY_SAVE_H
#define MENU_OVERLAY_SAVE_H

static void menu_overlay_save_done(void *userdata, const char *name)
{
   if (name && *name)
   {
      const char *msg = msg_hash_to_str(overlay_editor_save_as(name)
            ? MSG_OVERLAY_EDIT_SAVING : MSG_OVERLAY_EDIT_ERROR);
      runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   menu_input_dialog_end();
}

static bool menu_overlay_save_as(void)
{
   menu_input_ctx_line_t line = {0};
   line.label = msg_hash_to_str(MSG_OVERLAY_EDIT_SAVE_COPY);
   line.initial_text = "";
   line.text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
   line.cb = menu_overlay_save_done;
   return menu_input_dialog_start(&line);
}

#endif
