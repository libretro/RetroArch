/* Layout actions share Ozone's overflow panel, including touch and
 * controller navigation. Keep file operations tied to the selected row. */
#include "../../input/overlay_editor.h"

static void ozone_layout_error(void)
{
   const char *msg = msg_hash_to_str(MSG_OZONE_LAYOUT_ERROR);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static void ozone_layout_rename(void *userdata, const char *name)
{
   struct menu_state *st = menu_state_get_ptr();
   ozone_handle_t *ozone = (ozone_handle_t*)st->userdata;
   if (ozone && name && *name)
   {
      if (overlay_editor_manage(ozone->layout_path, name))
         menu_driver_request_entries_refresh();
      else
         ozone_layout_error();
   }
   menu_input_dialog_end();
}

static void ozone_layout_add(ozone_handle_t *ozone, enum msg_hash_enums id)
{
   size_t i = ozone->more_count++;
   ozone->layout_actions[i] = id;
   ozone->more_items[i].label = msg_hash_to_str(id);
   ozone->more_items[i].action = MENU_ACTION_NOOP;
}

static void ozone_layout_panel(ozone_handle_t *ozone, struct menu_state *st,
      enum msg_hash_enums title)
{
   ozone->layout_menu = title;
   ozone->more_count = 0;
   ozone->more_label_width = VIDEO_PX(480 * ozone->last_scale_factor);
   if (title == MSG_OZONE_LAYOUT_CONFIRM)
   {
      const char *path = MENU_LIST_GET_SELECTION(st->entries.list, 0)->list[st->selection_ptr].path;
      strlcpy(ozone->layout_path, path, sizeof(ozone->layout_path));
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_CANCEL);
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_DELETE);
      ozone->more_items[1].label = path_basename_nocompression(ozone->layout_path);
   }
   else if (title == MSG_OZONE_LAYOUT_CREATE)
   {
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_BLANK);
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_TEMPLATE);
      if (*config_overlay_path())
         ozone_layout_add(ozone, MSG_OZONE_LAYOUT_CURRENT);
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_FILE);
#ifdef HAVE_RQR
      if (config_get_ptr()->bools.qr_code_enable)
         ozone_layout_add(ozone, MSG_OVERLAY_QR_IMPORT);
#endif
   }
   else
   {
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_USE);
      ozone_layout_add(ozone, MSG_OVERLAY_EDIT_LAYOUT);
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_COPY);
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_RENAME);
      if (ozone_net_page_id(ozone) == OZ_NET_PICKER)
         ozone_layout_add(ozone, MSG_OZONE_LAYOUT_DEFAULT);
#ifdef HAVE_RQR
      if (config_get_ptr()->bools.qr_code_enable)
         ozone_layout_add(ozone, MSG_OVERLAY_QR_SHARE_PAGE);
#endif
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_DELETE);
   }
   ozone_begin_more(ozone, st);
}

static void ozone_layout_edit(ozone_handle_t *ozone, struct menu_state *st,
      const char *path, unsigned mode)
{
   bool remote = ozone_net_page_id(ozone) == OZ_NET_PICKER;
   ozone->layout_template = false;
   if (generic_action_ok_displaylist_push(path, NULL,
            remote ? "remote_pad_editor_from" : "overlay_editor_from",
            MENU_SETTING_ACTION, st->selection_ptr, mode, ACTION_OK_DL_OVERLAY_EDITOR_LIST))
      ozone_layout_error();
}

static void ozone_layout_choose(ozone_handle_t *ozone, struct menu_state *st)
{
   enum msg_hash_enums choice = ozone->layout_actions[ozone->more_selection];
   const struct menu_row *row;
   const char *path;
   if (st->selection_ptr >= ozone->more_target_list->size)
      return;
   row = &ozone->more_target_list->list[st->selection_ptr];
   path = row->path;
   switch (choice)
   {
      case MSG_OZONE_LAYOUT_CANCEL:
         return;
      case MSG_OZONE_LAYOUT_TEMPLATE:
         ozone->layout_template = true;
         if (st->selection_ptr + 1 < ozone->more_target_list->size)
            ozone_net_focus(ozone, (int)st->selection_ptr + 1);
         return;
      case MSG_OZONE_LAYOUT_FILE:
         st->overlay_template_depth = MENU_LIST_GET(st->entries.list, 0)->size;
         generic_action_ok_displaylist_push("", NULL, MENU_ENUM_LABEL_OVERLAY_PRESET_STR,
               FILE_TYPE_OVERLAY_BROWSE, st->selection_ptr, 0, ACTION_OK_DL_OVERLAY_PRESET);
         return;
      case MSG_OZONE_LAYOUT_CURRENT:
         ozone_layout_edit(ozone, st, config_overlay_path(), MSG_OZONE_LAYOUT_COPY);
         return;
      case MSG_OZONE_LAYOUT_BLANK:
      case MSG_OVERLAY_QR_IMPORT:
         ozone_layout_edit(ozone, st, "builtin:blank", choice);
         return;
      case MSG_OZONE_LAYOUT_USE:
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)row->actiondata;
         if (cbs && cbs->action_ok)
            cbs->action_ok(path, row->label, row->type, st->selection_ptr, row->entry_idx);
         return;
      }
      case MSG_OZONE_LAYOUT_DEFAULT:
         if (!overlay_editor_use(path, false))
            ozone_layout_error();
         return;
      case MSG_OZONE_LAYOUT_RENAME:
      {
         menu_input_ctx_line_t line = {0};
         char initial[NAME_MAX_LENGTH];
         strlcpy(initial, path_basename_nocompression(path), sizeof(initial));
         path_remove_extension(initial);
         line.label = msg_hash_to_str(choice);
         strlcpy(ozone->layout_path, path, sizeof(ozone->layout_path));
         line.initial_text = initial;
         line.text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
         line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
         line.cb = ozone_layout_rename;
         menu_input_dialog_start(&line);
         return;
      }
      case MSG_OZONE_LAYOUT_DELETE:
         if (ozone->layout_menu != MSG_OZONE_LAYOUT_CONFIRM)
            ozone_layout_panel(ozone, st, MSG_OZONE_LAYOUT_CONFIRM);
         else if (!strcmp(path, ozone->layout_path) && overlay_editor_manage(path, NULL))
            menu_driver_request_entries_refresh();
         else
            ozone_layout_error();
         return;
      default:
         ozone_layout_edit(ozone, st, path, choice == MSG_OVERLAY_EDIT_LAYOUT ? 0 : choice);
         return;
   }
}

static bool ozone_layout_input(ozone_handle_t *ozone, struct menu_state *st,
      enum menu_action action)
{
   menu_rows_t *rows;
   const struct menu_row *row;
   const menu_file_list_cbs_t *cbs;
   size_t key;
   unsigned page;
   if (action != MENU_ACTION_OK && action != MENU_ACTION_CANCEL)
      return false;
   page = ozone_net_page_id(ozone);
   if (page != OZ_NET_PICKER && page != OZ_OVERLAY_PICKER)
      return false;
   if (action == MENU_ACTION_CANCEL)
   {
      bool choosing = ozone->layout_template;
      ozone->layout_template = false;
      return choosing;
   }
   rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   if (st->selection_ptr >= rows->size)
      return false;
   row = &rows->list[st->selection_ptr];
   cbs = (const menu_file_list_cbs_t*)row->actiondata;
   if (cbs && cbs->enum_idx == MSG_OZONE_LAYOUT_CREATE)
   {
      ozone->layout_template = false;
      ozone_layout_panel(ozone, st, MSG_OZONE_LAYOUT_CREATE);
      return true;
   }
   key = row->entry_idx;
   if (page == OZ_NET_PICKER)
   {
      if (key < 2)
      {
         if (!ozone->layout_template)
            return false;
         if (!key)
            ozone_layout_edit(ozone, st, config_overlay_path(), MSG_OZONE_LAYOUT_COPY);
         return true;
      }
      key -= 2;
   }
   else if (row->type != FILE_TYPE_OVERLAY_BUILTIN)
   {
      if (ozone->layout_template && row->type == FILE_TYPE_OVERLAY_BROWSE)
      {
         ozone->layout_template = false;
         st->overlay_template_depth = MENU_LIST_GET(st->entries.list, 0)->size;
      }
      return false;
   }
   if (ozone->layout_template && key <= ARRAY_SIZE(overlay_builtin_pads))
      ozone_layout_edit(ozone, st, key == ARRAY_SIZE(overlay_builtin_pads)
            ? row->path : overlay_builtin_pads[key].path, MSG_OZONE_LAYOUT_COPY);
   else if (key == ARRAY_SIZE(overlay_builtin_pads))
      ozone_layout_panel(ozone, st, MSG_OZONE_LAYOUT_MANAGE);
   else
      return false;
   return true;
}
