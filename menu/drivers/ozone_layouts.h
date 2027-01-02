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

static void ozone_layout_apply_rule(ozone_handle_t *ozone, const char *path)
{
   unsigned scope = ozone->layout_assign - 1;
   bool dedicated = ozone_assignment_picker() != 0;
   bool ok = menu_overlay_apply_assignment(scope, path);
   if (ok || !dedicated)
      ozone->layout_assign = 0;
   if (ok && dedicated)
      menu_entries_pop_stack(&menu_state_get_ptr()->selection_ptr, 0, true);
}

static void ozone_layout_rules(ozone_handle_t *ozone)
{
   static const enum msg_hash_enums scopes[] = {
      MSG_OZONE_LAYOUT_GAME, MSG_OZONE_LAYOUT_CORE, MSG_OZONE_LAYOUT_SYSTEM
   };
   struct overlay_assignment_info info;
   unsigned i;
   if (!input_overlay_assignments(&info, NULL))
      return;
   for (i = 0; i < OVERLAY_ASSIGN_COUNT; i++)
   {
      const char *scope = msg_hash_to_str(scopes[i]);
      char *text = ozone->layout_rule_text[i];
      if (!*info.target[i])
         continue;
      snprintf(text, sizeof(ozone->layout_rule_text[i]), "%s  |  %s%s%s", scope,
            info.target[i], *info.layout[i] ? "  -  " : "", info.layout[i]);
      ozone->layout_scope[ozone->more_count] = (unsigned char)i;
      ozone_layout_add(ozone, scopes[i]);
      ozone->more_items[ozone->more_count - 1].label = text;
   }
   for (i = 0; i < OVERLAY_ASSIGN_COUNT; i++)
      if (*info.layout[i])
      {
         char *text = ozone->layout_rule_text[OVERLAY_ASSIGN_COUNT + i];
         snprintf(text, sizeof(ozone->layout_rule_text[0]), "%s  -  %s",
               msg_hash_to_str(MSG_OZONE_LAYOUT_CLEAR), msg_hash_to_str(scopes[i]));
         ozone->layout_scope[ozone->more_count] = (unsigned char)i;
         ozone_layout_add(ozone, MSG_OZONE_LAYOUT_CLEAR);
         ozone->more_items[ozone->more_count - 1].label = text;
      }
}

static void ozone_layout_panel(ozone_handle_t *ozone, struct menu_state *st,
      enum msg_hash_enums title)
{
   ozone->layout_direct = false;
   ozone->layout_menu = title;
   ozone->more_count = 0;
   ozone->more_label_width = VIDEO_PX(480 * ozone->last_scale_factor);
   if (title == MSG_OZONE_LAYOUT_ASSIGN)
   {
      ozone->more_label_width = VIDEO_PX(820 * ozone->last_scale_factor);
      ozone_layout_rules(ozone);
   }
   else if (title == MSG_OZONE_LAYOUT_CONFIRM)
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
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_CURRENT);
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_FILE);
#ifdef HAVE_RQR
      if (config_get_ptr()->bools.qr_code_enable)
         ozone_layout_add(ozone, MSG_OVERLAY_QR_IMPORT);
#endif
   }
   else if (ozone_overlay_picker())
   {
      const struct menu_row *row = &MENU_LIST_GET_SELECTION(st->entries.list, 0)->list[st->selection_ptr];
      bool saved = row->entry_idx == ARRAY_SIZE(overlay_builtin_pads);
      unsigned char order[OZ_NET_KEYS];
      unsigned hidden, i;
      struct overlay_assignment_info info;
      const char *preset = saved ? row->path : overlay_builtin_pads[row->entry_idx].path;
      ozone->detail_scopes = input_overlay_assignments(&info, preset) ? info.matching_scopes : 0;
      ozone_net_order(OZ_OVERLAY_DETAILS, order, &hidden);
      ozone_net_scale(OZ_OVERLAY_DETAILS, ozone->detail_scale);
      for (i = 0; i < OZ_NET_KEYS; i++)
      {
         unsigned key = order[i];
         enum msg_hash_enums id;
         if (key >= ARRAY_SIZE(ozone_detail_actions) || (hidden & (1u << key)))
            continue;
         id = ozone_detail_actions[key];
         if ((!saved && (id == MSG_OZONE_LAYOUT_RENAME || id == MSG_OZONE_LAYOUT_DELETE
                        || id == MSG_OVERLAY_EDIT_LAYOUT))
               || (id == MSG_OVERLAY_QR_SHARE_PAGE && !ozone_overlay_qr_enabled())
               || (id == MSG_OZONE_LAYOUT_ASSIGN && path_is_empty(RARCH_PATH_CORE)))
            continue;
         ozone_layout_add(ozone, id);
      }
      /* Always leave a way to restore hidden actions. */
      ozone_layout_add(ozone, MSG_OZONE_LAYOUT_CUSTOMIZE);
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

static void ozone_layout_library(struct menu_state *st)
{
   generic_action_ok_displaylist_push("", NULL, MENU_ENUM_LABEL_OVERLAY_PRESET_STR,
         MENU_SETTING_ACTION, st->selection_ptr, 0, ACTION_OK_DL_OVERLAY_PRESET);
}

static void ozone_layout_choose(ozone_handle_t *ozone, struct menu_state *st)
{
   enum msg_hash_enums choice = ozone->layout_actions[ozone->more_selection];
   const struct menu_row *row;
   const char *path;
   if (st->selection_ptr >= ozone->more_target_list->size)
      return;
   row = &ozone->more_target_list->list[st->selection_ptr];
   path = row->type == FILE_TYPE_OVERLAY_BUILTIN && row->entry_idx < ARRAY_SIZE(overlay_builtin_pads)
         ? overlay_builtin_pads[row->entry_idx].path : row->path;
   switch (choice)
   {
      case MSG_OZONE_LAYOUT_TRY:
         ozone_layout_edit(ozone, st, path, choice);
         return;
      case MSG_OZONE_LAYOUT_CUSTOMIZE:
         ozone_net_edit(ozone, true);
         return;
      case MSG_OZONE_LAYOUT_ASSIGN:
         ozone_layout_panel(ozone, st, MSG_OZONE_LAYOUT_ASSIGN);
         ozone->layout_direct = true;
         return;
      case MSG_OZONE_LAYOUT_GAME:
      case MSG_OZONE_LAYOUT_CORE:
      case MSG_OZONE_LAYOUT_SYSTEM:
      case MSG_OZONE_LAYOUT_CLEAR:
      {
         ozone->layout_assign = ozone->layout_scope[ozone->more_selection] + 1;
         if (choice == MSG_OZONE_LAYOUT_CLEAR)
            ozone_layout_apply_rule(ozone, NULL);
         else if (ozone->layout_direct)
            ozone_layout_apply_rule(ozone, path);
         else
         {
            snprintf(ozone->layout_prompt, sizeof(ozone->layout_prompt),
                  msg_hash_to_str(MSG_OZONE_LAYOUT_PICK), msg_hash_to_str(choice));
            if (ozone_overlay_home())
               generic_action_ok_displaylist_push(menu_overlay_picker_path(ozone->layout_assign),
                     NULL, MENU_ENUM_LABEL_OVERLAY_PRESET_STR, MENU_SETTING_ACTION,
                     st->selection_ptr, 0, ACTION_OK_DL_OVERLAY_PRESET);
            else if (st->selection_ptr + 1 < ozone->more_target_list->size)
               ozone_net_focus(ozone, (int)st->selection_ptr + 1);
         }
         return;
      }
      case MSG_OZONE_LAYOUT_CANCEL:
         return;
      case MSG_OZONE_LAYOUT_TEMPLATE:
         if (ozone_overlay_home())
         {
            generic_action_ok_displaylist_push(OZ_OVERLAY_TEMPLATE_PATH, NULL,
                  MENU_ENUM_LABEL_OVERLAY_PRESET_STR, MENU_SETTING_ACTION,
                  st->selection_ptr, 0, ACTION_OK_DL_OVERLAY_PRESET);
            return;
         }
         else if (st->selection_ptr + 1 < ozone->more_target_list->size)
            ozone_net_focus(ozone, (int)st->selection_ptr + 1);
         ozone->layout_template = true;
         return;
      case MSG_OZONE_LAYOUT_FILE:
         st->overlay_picker_assignment = 0;
         st->overlay_picker_depth = MENU_LIST_GET(st->entries.list, 0)->size;
         generic_action_ok_displaylist_push("", NULL, MENU_ENUM_LABEL_OVERLAY_PRESET_STR,
               FILE_TYPE_OVERLAY_BROWSE, st->selection_ptr, 0, ACTION_OK_DL_OVERLAY_PRESET);
         return;
      case MSG_OZONE_LAYOUT_CURRENT:
         ozone_layout_edit(ozone, st, ozone_overlay_current(), MSG_OZONE_LAYOUT_COPY);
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
   if (page != OZ_NET_PICKER && page != OZ_OVERLAY_PICKER && page != OZ_OVERLAY_HOME)
      return false;
   if (action == MENU_ACTION_CANCEL)
   {
      bool choosing = ozone->layout_template || ozone->layout_assign;
      ozone->layout_assign = 0;
      ozone->layout_template = false;
      return choosing && !ozone_assignment_picker() && !ozone_template_picker();
   }
   rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   if (st->selection_ptr >= rows->size)
      return false;
   row = &rows->list[st->selection_ptr];
   cbs = (const menu_file_list_cbs_t*)row->actiondata;
   if (page == OZ_OVERLAY_HOME && cbs)
   {
      switch (cbs->enum_idx)
      {
         case MSG_OZONE_OVERLAY_LIBRARY:
            ozone_layout_library(st);
            return true;
         case MSG_OZONE_OVERLAY_APPEARANCE:
            generic_action_ok_displaylist_push("", NULL, MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS_STR,
                  MENU_SETTING_ACTION, st->selection_ptr, 0, ACTION_OK_DL_ONSCREEN_OVERLAY_SETTINGS_LIST);
            return true;
         case MSG_OZONE_OVERLAY_EDIT:
         case MSG_OVERLAY_QR_SHARE_PAGE:
         {
            ozone_layout_edit(ozone, st, ozone_overlay_current(),
                  cbs->enum_idx == MSG_OVERLAY_QR_SHARE_PAGE ? MSG_OVERLAY_QR_SHARE_PAGE : 0);
            return true;
         }
         case MSG_OVERLAY_QR_IMPORT:
            ozone_layout_edit(ozone, st, "builtin:blank", MSG_OVERLAY_QR_IMPORT);
            return true;
         case MSG_OZONE_LAYOUT_ASSIGN:
            if (path_is_empty(RARCH_PATH_CORE))
            {
               const char *msg = msg_hash_to_str(MSG_OZONE_OVERLAY_NEED_CORE);
               runloop_msg_queue_push(msg, strlen(msg), 1, 150, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
               return true;
            }
            break;
      }
   }
   if (cbs && cbs->enum_idx == MSG_OZONE_LAYOUT_ASSIGN)
   {
      ozone->layout_template = false;
      ozone->layout_assign = 0;
      ozone_layout_panel(ozone, st, MSG_OZONE_LAYOUT_ASSIGN);
      return true;
   }
   if (ozone->layout_assign)
   {
      if (page == OZ_OVERLAY_PICKER && row->type == FILE_TYPE_OVERLAY_BROWSE)
      {
         st->overlay_picker_depth = MENU_LIST_GET(st->entries.list, 0)->size;
         st->overlay_picker_assignment = ozone->layout_assign;
         ozone->layout_assign = 0;
         return false;
      }
      if (row->type == FILE_TYPE_OVERLAY_BUILTIN ||
            (cbs && cbs->enum_idx == MSG_REMOTE_PAD_CURRENT && row->entry_idx >= 2))
      {
         size_t pad = row->entry_idx - (page == OZ_NET_PICKER ? 2 : 0);
         if (pad <= ARRAY_SIZE(overlay_builtin_pads))
            ozone_layout_apply_rule(ozone, pad == ARRAY_SIZE(overlay_builtin_pads)
                  ? row->path : overlay_builtin_pads[pad].path);
      }
      return true;
   }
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
            ozone_layout_edit(ozone, st, ozone_overlay_current(), MSG_OZONE_LAYOUT_COPY);
         return true;
      }
      key -= 2;
   }
   else if (row->type != FILE_TYPE_OVERLAY_BUILTIN)
   {
      if (ozone->layout_template && row->type == FILE_TYPE_OVERLAY_BROWSE)
      {
         ozone->layout_template = false;
         st->overlay_picker_assignment = 0;
         st->overlay_picker_depth = MENU_LIST_GET(st->entries.list, 0)->size;
      }
      return false;
   }
   if (ozone->layout_template && key <= ARRAY_SIZE(overlay_builtin_pads))
      ozone_layout_edit(ozone, st, key == ARRAY_SIZE(overlay_builtin_pads)
            ? row->path : overlay_builtin_pads[key].path, MSG_OZONE_LAYOUT_COPY);
   else if (key == ARRAY_SIZE(overlay_builtin_pads) ||
            (page == OZ_OVERLAY_PICKER && key < ARRAY_SIZE(overlay_builtin_pads)))
      ozone_layout_panel(ozone, st, MSG_OZONE_LAYOUT_MANAGE);
   else
      return false;
   return true;
}
