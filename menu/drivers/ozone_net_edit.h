#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
#include "../ozone_net_layout.h"

#ifdef HAVE_OVERLAY
static bool ozone_overlay_home(void)
{
   const char *path = NULL;
   menu_entries_get_last_stack(&path, NULL, NULL, NULL, NULL);
   return string_is_equal(path, OZ_OVERLAY_HOME_PATH);
}

static bool ozone_overlay_picker(void)
{
   const char *path = NULL;
   menu_entries_get_last_stack(&path, NULL, NULL, NULL, NULL);
   return string_is_equal(path, OVERLAY_V2_PICKER_PATH) || menu_overlay_is_chooser(path);
}

static bool ozone_template_picker(void)
{
   const char *path = NULL;
   menu_entries_get_last_stack(&path, NULL, NULL, NULL, NULL);
   return string_is_equal(path, OZ_OVERLAY_TEMPLATE_PATH);
}

static unsigned ozone_assignment_picker(void)
{
   const char *path = NULL;
   menu_entries_get_last_stack(&path, NULL, NULL, NULL, NULL);
   return menu_overlay_picker_scope(path);
}
#endif

static unsigned ozone_net_page_id(const ozone_handle_t *ozone)
{
#ifdef HAVE_NETWORKING
   const char *label = NULL;
#ifdef HAVE_OVERLAY
   if (ozone_overlay_home())
      return OZ_OVERLAY_HOME;
   if (ozone_overlay_picker())
      return OZ_OVERLAY_PICKER;
#endif
   if (ozone->depth == 1)
      return OZ_NET_HUB;
   if (ozone_net_host_page())
      return OZ_NET_HOST;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_NETPLAY_LOBBY_FILTERS_LIST_STR))
      return OZ_NET_FILTERS;
#ifdef HAVE_PYROWAVE
   if (ozone->depth == 2 && string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST_STR))
      return OZ_NET_PYRO;
#endif
#ifdef HAVE_REMOTE_RETROPAD
#ifdef HAVE_OVERLAY
   if (ozone->depth == 3 && string_is_equal(label, msg_hash_to_str(MSG_REMOTE_PAD_LAYOUT)))
      return OZ_NET_PICKER;
#endif
   if (string_is_equal(label, msg_hash_to_str(MSG_REMOTE_PAD_MENU)))
      return OZ_NET_PAD;
   if (string_is_equal(label, msg_hash_to_str(MSG_REMOTE_PAD_RECEIVE)))
      return OZ_NET_RECEIVER;
#endif
   return ozone_room_browser() ? OZ_NET_ROOMS : OZ_NET_LINK;
#else
   return ozone_overlay_home() ? OZ_OVERLAY_HOME : OZ_OVERLAY_PICKER;
#endif
}

static void ozone_net_save(unsigned page, const menu_main_state_t *state)
{
   settings_t *settings = config_get_ptr();
   char *out = settings->arrays.ozone_net_layout[page];
   unsigned i;
   for (i = 0; i < OZ_NET_KEYS; i++)
   {
      unsigned key = state->order[i];
      out[i] = (state->hidden & (1u << key) ? 'a' : 'A') + key;
   }
   snprintf(out + i, sizeof(settings->arrays.ozone_net_layout[page]) - i,
         ",%u,%u,%u", state->scale[0], state->scale[1], state->scale[2]);
   settings->flags |= SETTINGS_FLG_MODIFIED;
}

static void ozone_net_scale(unsigned page, unsigned *scale)
{
   const char *sizes = strchr(config_get_ptr()->arrays.ozone_net_layout[page], ',');
   unsigned icon, height, spacing;
   scale[0] = scale[1] = scale[2] = 100;
   if (sizes && sscanf(sizes, ",%3u,%3u,%3u", &icon, &height, &spacing) == 3)
   {
      scale[0] = MIN(150, MAX(50, icon));
      scale[1] = MIN(160, MAX(80, height));
      scale[2] = MIN(250, spacing);
   }
}
#endif

static void ozone_net_edit(ozone_handle_t *ozone, bool details)
{
#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
   menu_main_editor_t *e = &ozone->classic_editor;
#ifdef HAVE_NETWORKING
   const struct ozone_net_slot *slot;
#endif
   if (config_get_ptr()->bools.kiosk_mode_enable)
      return;
   e->page = details ? OZ_OVERLAY_DETAILS : ozone_net_page_id(ozone);
   e->save_layout = ozone_net_save;
   e->open = true;
   e->advanced = false;
   e->at = e->last = e->selection = e->first = e->available = 0;
   e->press = -1;
   e->pointer = ozone->pointer.pos;
   menu_main_defaults(e->history);
   ozone_net_order(e->page, e->history->order, &e->history->hidden);
   ozone_net_scale(e->page, e->history->scale);
#ifdef HAVE_OVERLAY
   if (e->page == OZ_OVERLAY_DETAILS)
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(ozone_detail_actions); i++)
      {
         if (ozone_detail_actions[i] == MSG_OVERLAY_QR_SHARE_PAGE && !ozone_overlay_qr_enabled())
            continue;
         e->available |= 1u << i;
         strlcpy(e->labels[i], msg_hash_to_str(ozone_detail_actions[i]), sizeof(e->labels[i]));
      }
      menu_main_index(e);
      return;
   }
   if (e->page == OZ_OVERLAY_HOME)
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(ozone_overlay_actions); i++)
         if (ozone_overlay_available(i))
         {
            e->available |= 1u << i;
            strlcpy(e->labels[i], msg_hash_to_str(ozone_overlay_actions[i]), sizeof(e->labels[i]));
         }
      menu_main_index(e);
      return;
   }
   if (e->page == OZ_NET_PICKER || e->page == OZ_OVERLAY_PICKER)
   {
      unsigned i;
      for (i = 0; i < OZ_PAD_GROUPS; i++)
      {
         e->available |= 1u << i;
         strlcpy(e->labels[i], msg_hash_to_str(ozone_pad_groups[i]), sizeof(e->labels[i]));
      }
      menu_main_index(e);
      return;
   }
#endif
#ifdef HAVE_NETWORKING
   if (e->page == OZ_NET_RECEIVER)
   {
      unsigned i;
      for (i = 0; i < OZ_NET_KEYS && i < config_get_ptr()->uints.input_max_users; i++)
      {
         e->available |= 1u << i;
         snprintf(e->labels[i], sizeof(e->labels[i]),
               msg_hash_to_str(MSG_OZONE_PAD_PLAYER), i + 1);
      }
      menu_main_index(e);
      return;
   }
   for (slot = ozone_net_slots(e->page); slot->key; slot++)
   {
      unsigned key = slot->key - 'A';
      enum msg_hash_enums label = slot->label;
      if (slot->id == MSG_OZONE_JOIN_ADDRESS && e->page != OZ_NET_ROOMS
            && !*config_get_ptr()->paths.netplay_server)
         continue;
      if (slot->id == MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT && *config_get_ptr()->paths.netplay_server)
         label = MSG_OZONE_JOIN_SAVED;
#ifdef HAVE_PYROWAVE
      if (slot->id == MENU_ENUM_LABEL_RECORDING_SETTINGS && !config_get_ptr()->bools.settings_show_recording)
         continue;
      if (slot->id == MENU_ENUM_LABEL_PYROWAVE_SHADER_DIRECTORY &&
            !config_get_ptr()->bools.menu_show_advanced_settings)
         continue;
#endif
#ifdef HAVE_OVERLAY
      if (slot->id == MENU_ENUM_LABEL_VIBRATE_ON_KEYPRESS && !input_driver_has_keypress_vibrate())
         continue;
#endif
#ifdef HAVE_RQR
      if ((slot->id == MSG_PROFILE_QR_JOIN_SCAN || slot->id == MSG_REMOTE_PAD_SCAN)
            && !config_get_ptr()->bools.qr_code_enable)
         continue;
#endif
      e->available |= 1u << key;
      strlcpy(e->labels[key], msg_hash_to_str(label), sizeof(e->labels[key]));
   }
   menu_main_index(e);
#endif
#endif
}

static bool ozone_net_edit_hit(ozone_handle_t *ozone, int x, int y)
{
   int bottom = VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height;
   return x >= 0 && x < (int)VIDEO_SCALE_W(ozone->last_dims) / 5 && y < bottom
         && y >= bottom - 2 * (int)ozone->fonts.entries_label.line_height
         && !config_get_ptr()->bools.kiosk_mode_enable;
}
