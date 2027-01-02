#include "ozone_rooms.h"

/* Netplay uses the Home renderer over the actual menu rows. Keep the
 * indices intact so dynamic peers and QR rows retain their callbacks. */
typedef struct ozone_net_grid
{
   int x, y, pitch, stride, gap, columns, page, first, count;
} ozone_net_grid_t;

static bool ozone_net_root(const ozone_handle_t *ozone)
{
#ifdef HAVE_OVERLAY
   if (ozone->depth > 1 && (ozone_overlay_picker() || ozone_overlay_home()))
      return !config_get_ptr()->uints.menu_ozone_main_menu_layout
            && !config_get_ptr()->bools.kiosk_mode_enable
            && !menu_entries_search_get_terms() && !menu_settings_search_active()
            && GFX_SURFACE_HANDLE(ozone->home.icons[OZ_HOME_CARD]);
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_testing())
      return false;
#endif
   if (ozone->categories_selection_ptr > ozone->system_tab_end
         || ozone_selected_system_tab(ozone) != OZONE_SYSTEM_TAB_NETPLAY
         || (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         || config_get_ptr()->uints.menu_ozone_main_menu_layout
         || menu_entries_search_get_terms() || menu_settings_search_active()
         || !GFX_SURFACE_HANDLE(ozone->home.icons[OZ_HOME_CARD]))
      return false;
   if (ozone->depth == 1)
      return true;
   /* Filters can also be opened from Link Play > Browse Rooms. */
   if (ozone->depth >= 3 && ozone->depth <= 4 && ozone_net_page_id(ozone) == OZ_NET_FILTERS)
      return !config_get_ptr()->bools.kiosk_mode_enable;
   if (ozone->depth == 2 || ozone->depth == 3)
   {
      unsigned page = ozone_net_page_id(ozone);
      if (page == OZ_NET_RECEIVER || page == OZ_NET_PAD || page == OZ_NET_PICKER
            || page == OZ_NET_PYRO || page == OZ_NET_HOST)
         return !config_get_ptr()->bools.kiosk_mode_enable;
   }
   /* Browse Rooms can be opened from the hub or a linked game. */
   if (ozone->depth == 3)
      return ozone_room_browser();
   if (ozone->depth == 2)
   {
      menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
      const menu_file_list_cbs_t *first = rows && rows->size
            ? (const menu_file_list_cbs_t*)rows->list[0].actiondata : NULL;
      /* A running Link Play session may only have a status message. */
      const char *label = NULL;
      menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
      return first && (ozone_room_browser() ||
            (first->enum_idx != MENU_ENUM_LABEL_NETWORK_INFO_ENTRY
               && string_is_equal(label, msg_hash_to_str(MSG_LINK_PLAY))));
   }
   return false;
#else
   return false;
#endif
}

#ifdef HAVE_NETWORKING
/* Hosting can be armed before a game loads. The lobby ID and moderation
 * controls may arrive later, while this screen is still visible. */
static bool ozone_net_host_changed(const menu_rows_t *rows)
{
   bool enabled = netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL);
   bool server = enabled && netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_SERVER, NULL);
   bool active = server && netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_DATA_INITED, NULL);
#ifdef HAVE_RQR
   bool invite = server && config_get_ptr()->bools.qr_code_enable
         && networking_state_get_ptr()->host_room.id > 0;
   if (invite != (menu_main_row(rows, MSG_PROFILE_QR_INVITE) >= 0))
      return true;
#endif
   return (!enabled) != (menu_main_row(rows, MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST) >= 0)
         || server != (menu_main_row(rows, MENU_ENUM_LABEL_NETPLAY_DISCONNECT) >= 0)
         || active != (menu_main_row(rows, MENU_ENUM_LABEL_NETPLAY_KICK) >= 0);
}
#endif

static ozone_net_grid_t ozone_net_layout(ozone_handle_t *ozone, unsigned dims)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   ozone_net_grid_t g;
   int w = VIDEO_SCALE_W(dims);
   int top = ozone->dimensions.header_height;
   int height = (int)VIDEO_SCALE_H(dims) - top - ozone->dimensions.footer_height;
   int line = MAX(1, (int)ozone->fonts.entries_label.line_height);
   int n, across, down;
#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
   unsigned page = ozone_net_page_id(ozone);
   if (page == OZ_NET_RECEIVER || page == OZ_NET_PYRO || page == OZ_NET_HOST
         || page == OZ_NET_FILTERS || page == OZ_NET_PICKER || page == OZ_OVERLAY_PICKER)
   {
      top += 2 * line;
      height -= 2 * line;
   }
#endif
   g.count = rows ? (int)rows->size : 0;
   g.columns = w < height ? 2 : g.count <= 6 ? 3 : 4;
#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
   if (page == OZ_NET_HUB && g.count == 9 && w >= height)
      g.columns = 3;
   if ((page == OZ_NET_PYRO || page == OZ_NET_FILTERS) && g.count == 4)
      g.columns = 2;
#endif
   if (w < 12 * line)
      g.columns = 2;
   across = MIN(g.columns, MAX(1, g.count));
   down = MAX(1, MIN(w < height ? 4 : 3, (height - 2 * line) / MAX(1, 4 * line * (int)ozone->net_scale[1] / 100)));
#ifdef HAVE_OVERLAY
   if (page == OZ_OVERLAY_PICKER)
   {
      g.columns = w < height || w < 12 * line ? 2 : 3;
      across = MIN(g.columns, MAX(1, g.count));
      down = MIN(down, w < height ? 3 : 2);
   }
#endif
   g.page = down * g.columns;
   g.first = (int)st->selection_ptr / g.page * g.page;
   n = MAX(1, MIN(down, (g.count + g.columns - 1) / g.columns));
   g.stride = MAX(1, MIN((height - 2 * line) / n, w / (g.count <= 2 ? 3 : across)));
   g.stride = MAX(1, MIN((height - 2 * line) / n,
            g.stride * (int)ozone->net_scale[1] / 100));
   g.pitch = MAX(1, MIN(w * 9 / (10 * across),
            g.count <= 2 ? g.stride : g.stride * 3 / 2));
   g.gap = MAX(1, MIN(g.pitch, g.stride) * (int)ozone->net_scale[2] / 1800);
   g.x = (w - across * g.pitch) / 2;
   g.y = top + MAX(0, (height - 2 * line - n * g.stride) / 2);
   return g;
}

static int ozone_net_hit(ozone_handle_t *ozone, int x, int y)
{
   ozone_net_grid_t g = ozone_net_layout(ozone, ozone->last_dims);
   int hit;
   if (ozone_net_edit_hit(ozone, x, y))
      return -2;
   if (ozone_room_browser())
      return ozone_room_hit(ozone, x, y);
   x -= g.x;
   y -= g.y;
   if (x < 0 || y < 0 || x / g.pitch >= g.columns
         || x % g.pitch < g.gap || x % g.pitch >= g.pitch - g.gap
         || y % g.stride < g.gap || y % g.stride >= g.stride - g.gap)
      return -1;
   hit = g.first + y / g.stride * g.columns + x / g.pitch;
   return hit < g.count && hit < g.first + g.page ? hit : -1;
}

static void ozone_net_focus(ozone_handle_t *ozone, int index)
{
   struct menu_state *st = menu_state_get_ptr();
   if (index >= 0 && (size_t)index != st->selection_ptr)
   {
      st->selection_ptr = index;
      ozone_selection_changed(ozone, false);
   }
}

static void ozone_net_move(ozone_handle_t *ozone, enum menu_action action)
{
   ozone_net_grid_t g = ozone_net_layout(ozone, ozone->last_dims);
   int i = (int)menu_state_get_ptr()->selection_ptr;
   int col = i % g.columns;
   ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
   if (ozone_room_browser())
   {
      ozone_net_focus(ozone, ozone_room_move(ozone, i, action));
      return;
   }
   switch (action)
   {
      case MENU_ACTION_LEFT:
         if (col) i--;
         break;
      case MENU_ACTION_RIGHT:
         if (col + 1 < g.columns && i + 1 < g.count) i++;
         break;
      case MENU_ACTION_UP:
         if (i >= g.columns) i -= g.columns;
         break;
      case MENU_ACTION_DOWN:
         if (i - col + g.columns < g.count)
            i = MIN(i + g.columns, g.count - 1);
         break;
      case MENU_ACTION_SCROLL_UP:
         i = MAX(0, i - g.page);
         break;
      case MENU_ACTION_SCROLL_DOWN:
         i = MIN(g.count - 1, i + g.page);
         break;
      default:
         return;
   }
   ozone_net_focus(ozone, i);
}

#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
#ifdef HAVE_OVERLAY
#include "ozone_pad_preview.h"

static const char *ozone_overlay_current(void)
{
   const char *path = input_overlay_gameplay_path();
   return string_is_empty(path) ? OVERLAY_V2_BUILTIN_PATH : path;
}

static void ozone_overlay_home_preview(ozone_handle_t *ozone, unsigned dims)
{
   ozone_pad_preview_t *preview = &ozone->pad_previews[0];
   bool portrait = VIDEO_SCALE_H(dims) > VIDEO_SCALE_W(dims);
   if (!preview->key || preview->portrait != portrait)
   {
      const char *path = ozone_overlay_current();
      const struct overlay_builtin_pad *pad = overlay_builtin_find(path);
      strlcpy(ozone->overlay_home_name, pad ? pad->name : path_basename_nocompression(path),
            sizeof(ozone->overlay_home_name));
      ozone_pad_preview_load(preview, pad ? (unsigned)(pad - overlay_builtin_pads) : 0,
            pad ? NULL : path, portrait, false);
      preview->key = 1;
   }
}
#endif
static void ozone_draw_net_grid(ozone_handle_t *ozone, const uintptr_t *icons,
      gfx_display_t *disp, void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   ozone_net_grid_t g = ozone_net_layout(ozone, dims);
   int w = VIDEO_SCALE_W(dims);
   int line = ozone->fonts.entries_label.line_height;
   int bottom = VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height;
   int i, pad = MAX(1, g.gap / 3);
   int width = g.pitch - 2 * g.gap, height = g.stride - 2 * g.gap;
   int size = MIN(width * 3 / 5, (height - line) * 2 / 3);
   bool light = ozone->theme == &ozone_theme_light;
   const char *caption = NULL;
   float ink[16], accent[16], base[16];
   if (width <= 0 || height <= 0)
      return;
   memcpy(ink, ozone->theme->text, sizeof(ink));
   memcpy(accent, ozone->theme_dynamic.cursor_border, sizeof(accent));
   memcpy(base, ozone->theme->selection, sizeof(base));
   gfx_display_set_alpha(ink, 1.0f);
   gfx_display_set_alpha(accent, 1.0f);
   gfx_display_set_alpha(base, 1.0f);
   for (i = g.first; i < g.count && i < g.first + g.page; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)rows->list[i].actiondata;
      enum msg_hash_enums id = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
      const char *label = rows->list[i].path;
      char state_label[128];
      enum msg_hash_enums help = MSG_UNKNOWN;
      int x = g.x + (i % g.columns) * g.pitch + g.gap;
      int y = g.y + ((i - g.first) / g.columns) * g.stride + g.gap;
      int cx = x + width / 2, cy = y + (height - line) / 2;
      bool focused = (size_t)i == st->selection_ptr;
      uint32_t rgb = 0xA882FF;
#ifdef HAVE_OVERLAY
      ozone_pad_preview_t *preview = NULL;
#endif
      float tint[16];
      uintptr_t icon = ozone_entries_icon_get_texture(ozone, icons, id,
            label, rows->list[i].label, rows->list[i].type, false);
#ifdef HAVE_OVERLAY
      if (id == MSG_OZONE_OVERLAY_LIBRARY)
      {
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY];
         rgb = 0x41B6FF;
         help = MSG_OZONE_OVERLAY_LIBRARY_HELP;
      }
      else if (id == MSG_OZONE_OVERLAY_EDIT)
      {
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_RENAME];
         preview = &ozone->pad_previews[0];
         rgb = 0xFFAB54;
      }
      else if (id == MSG_OZONE_OVERLAY_APPEARANCE)
      {
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS];
         rgb = 0x75A6EB;
         help = MSG_OZONE_OVERLAY_APPEARANCE_HELP;
      }
      else if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_ENABLE)
      {
         bool enabled = config_get_ptr()->bools.input_overlay_enable;
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
         rgb = enabled ? 0x32C99D : 0xA0A8B6;
         snprintf(state_label, sizeof(state_label), "%s  -  %s",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_ENABLE),
               msg_hash_to_str(enabled ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
         label = state_label;
         help = MSG_OZONE_OVERLAY_DISPLAY_HELP;
      }
#ifdef HAVE_RQR
      else if (id == MSG_OVERLAY_QR_SHARE_PAGE || id == MSG_OVERLAY_QR_IMPORT)
      {
         bool share = id == MSG_OVERLAY_QR_SHARE_PAGE;
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST +
               (share ? 0 : MENU_SETTING_QR_SCAN - MENU_SETTING_QR_SHARE)];
         rgb = share ? 0xEC759D : 0x50CADB;
         help = share ? MSG_OZONE_OVERLAY_SHARE_HELP : MSG_OZONE_OVERLAY_IMPORT_HELP;
      }
#endif
      else if (id == MSG_OZONE_LAYOUT_CREATE)
      {
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ADD];
         rgb = 0x32C99D;
         help = MSG_OZONE_OVERLAY_CREATE_HELP;
      }
      else if (id == MSG_OZONE_LAYOUT_ASSIGN)
      {
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS];
         rgb = 0xA882FF;
         help = path_is_empty(RARCH_PATH_CORE) ? MSG_OZONE_OVERLAY_NEED_CORE :
               ozone_net_page_id(ozone) == OZ_NET_PICKER
            ? MSG_OZONE_LAYOUT_ASSIGN_REMOTE : MSG_OZONE_LAYOUT_ASSIGN_HELP;
      }
      else if (id == MSG_REMOTE_PAD_CURRENT || rows->list[i].type == FILE_TYPE_OVERLAY_BUILTIN)
      {
         static const uint32_t colors[] = {
            0x41B6FF, 0xA882FF, 0xF57B59, 0xFFAB54, 0xEC759D, 0x50CADB, 0x84CD80
         };
         size_t key = rows->list[i].entry_idx;
         if (id == MSG_REMOTE_PAD_CURRENT && key < 2)
            help = key ? MSG_OZONE_PICK_AUTO : MSG_OZONE_PICK_CURRENT;
         else
         {
            if (id == MSG_REMOTE_PAD_CURRENT)
               key -= 2;
            if (key <= ARRAY_SIZE(overlay_builtin_pads) && (unsigned)(i - g.first) < ARRAY_SIZE(ozone->pad_previews))
            {
               bool saved = key == ARRAY_SIZE(overlay_builtin_pads);
               preview = &ozone->pad_previews[i - g.first];
               if (preview->key != (unsigned)key + (saved ? i : 0) + 1 || !preview->count)
                  preview = NULL;
            }
            if (key == ARRAY_SIZE(overlay_builtin_pads))
            {
               help = MSG_OZONE_PICK_MINE;
               strlcpy(state_label, path_basename_nocompression(label), sizeof(state_label));
               path_remove_extension(state_label);
               label = state_label;
            }
         }
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
         rgb = preview && key < ARRAY_SIZE(overlay_builtin_pads) ? colors[ozone_pad_group(&overlay_builtin_pads[key])] : 0x32C99D;
      }
      else if (rows->list[i].type == FILE_TYPE_OVERLAY_BROWSE)
      {
         icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER];
         rgb = 0xFFAB54;
      }
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_OVERLAY
      else
#endif
      switch (id)
      {
         case MENU_ENUM_LABEL_NETPLAY_LINK:
            snprintf(state_label, sizeof(state_label), "%s  ·  %s",
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_LINK),
                  msg_hash_to_str(config_get_ptr()->bools.netplay_link
                     ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = state_label;
            help = MSG_OZONE_LINK_TOGGLE;
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            rgb = config_get_ptr()->bools.netplay_link ? 0x32C99D : 0x41B6FF;
            break;
         case MENU_ENUM_LABEL_LOAD_CONTENT_LIST:
            label = msg_hash_to_str(MSG_OZONE_LINK_LOAD);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER];
            rgb = 0xFFAB54;
            break;
         case MENU_ENUM_LABEL_SESSION_SETUP:
            label = msg_hash_to_str(MSG_OZONE_LINK_LOCAL);
            help = MSG_OZONE_LINK_LOCAL_HELP;
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
            rgb = 0xA882FF;
            break;
         case MENU_ENUM_LABEL_NETPLAY:
            label = msg_hash_to_str(MSG_OZONE_BROWSE_ROOMS);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ROOM];
            help = MSG_OZONE_NET_ROOMS;
            rgb = 0x41B6FF;
            break;
         case MSG_LINK_PLAY:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
            help = MSG_OZONE_NET_LINK;
            rgb = 0xA882FF;
            break;
         case MENU_ENUM_LABEL_NETPLAY_SHOW_ONLY_CONNECTABLE:
         case MENU_ENUM_LABEL_NETPLAY_SHOW_ONLY_INSTALLED_CORES:
         case MENU_ENUM_LABEL_NETPLAY_SHOW_PASSWORDED:
         {
            const settings_t *settings = config_get_ptr();
            enum msg_hash_enums title;
            bool enabled;
            if (id == MENU_ENUM_LABEL_NETPLAY_SHOW_ONLY_CONNECTABLE)
            {
               enabled = settings->bools.netplay_show_only_connectable;
               title = MSG_OZONE_FILTER_CONNECT;
               help = MSG_OZONE_FILTER_CONNECT_HELP;
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            }
            else if (id == MENU_ENUM_LABEL_NETPLAY_SHOW_ONLY_INSTALLED_CORES)
            {
               enabled = settings->bools.netplay_show_only_installed_cores;
               title = MSG_OZONE_FILTER_CORES;
               help = MSG_OZONE_FILTER_CORES_HELP;
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
            }
            else
            {
               enabled = settings->bools.netplay_show_passworded;
               title = MSG_OZONE_FILTER_LOCKED;
               help = MSG_OZONE_FILTER_LOCKED_HELP;
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_PRIVACY];
            }
            snprintf(state_label, sizeof(state_label), "%s · %s", msg_hash_to_str(title),
                  msg_hash_to_str(enabled ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = state_label;
            rgb = enabled ? 0x32C99D : 0x94A7BC;
            break;
         }
         case MSG_OZONE_FILTER_CLEAR:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
            help = MSG_OZONE_FILTER_CLEAR_HELP;
            rgb = 0xFFAB54;
            break;
         case MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ADD];
            help = MENU_ENUM_SUBLABEL_NETPLAY_ENABLE_HOST;
            rgb = 0x32C99D;
            break;
         case MENU_ENUM_LABEL_NETPLAY_DISCONNECT:
         case MENU_ENUM_LABEL_NETPLAY_KICK:
         case MENU_ENUM_LABEL_NETPLAY_BAN:
            icon = icons[id == MENU_ENUM_LABEL_NETPLAY_KICK
                  ? OZONE_ENTRIES_ICONS_TEXTURE_USER : OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
            rgb = 0xEC759D;
            break;
         case MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE:
         case MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER:
         case MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING:
         case MENU_ENUM_LABEL_NETPLAY_PASSWORD:
         case MENU_ENUM_LABEL_NETPLAY_SPECTATE_PASSWORD:
         {
            const settings_t *settings = config_get_ptr();
            bool enabled;
            enum msg_hash_enums title;
            if (id == MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE)
            {
               title = MSG_OZONE_HOST_PUBLIC;
               enabled = settings->bools.netplay_public_announce;
               help = MSG_OZONE_HOST_LISTED;
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            }
            else if (id == MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER)
            {
               title = MSG_OZONE_HOST_RELAY;
               enabled = settings->bools.netplay_use_mitm_server;
               help = MENU_ENUM_SUBLABEL_NETPLAY_USE_MITM_SERVER;
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ROOM_RELAY];
            }
            else if (id == MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING)
            {
               title = MENU_ENUM_LABEL_VALUE_NETPLAY_ALLOW_PAUSING;
               enabled = settings->bools.netplay_allow_pausing;
               help = MENU_ENUM_SUBLABEL_NETPLAY_ALLOW_PAUSING;
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_PAUSE];
            }
            else
            {
               bool player = id == MENU_ENUM_LABEL_NETPLAY_PASSWORD;
               title = player ? MSG_OZONE_HOST_PLAY : MSG_OZONE_HOST_WATCH;
               enabled = player ? *settings->paths.netplay_password != 0
                     : *settings->paths.netplay_spectate_password != 0;
               help = player ? MENU_ENUM_SUBLABEL_NETPLAY_PASSWORD
                     : MENU_ENUM_SUBLABEL_NETPLAY_SPECTATE_PASSWORD;
               icon = icons[player ? OZONE_ENTRIES_ICONS_TEXTURE_PRIVACY
                     : OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS];
            }
            snprintf(state_label, sizeof(state_label), "%s · %s", msg_hash_to_str(title),
                  msg_hash_to_str(enabled ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = state_label;
            rgb = enabled ? 0x41B6FF : 0x94A7BC;
            break;
         }
         case MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS:
            if (ozone_net_page_id(ozone) == OZ_NET_HOST)
            {
               icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS];
               rgb = 0xFFAB54;
               break;
            }
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ADD];
            help = MSG_OZONE_NET_HOST;
            rgb = 0x32C99D;
            break;
         case MSG_OZONE_JOIN_ADDRESS:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            help = MSG_OZONE_JOIN_ADDRESS_HELP;
            rgb = 0x41B6FF;
            break;
         case MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT:
            label = msg_hash_to_str(*config_get_ptr()->paths.netplay_server
                  ? MSG_OZONE_JOIN_SAVED : MSG_OZONE_DIRECT_CONNECT);
            icon = icons[*config_get_ptr()->paths.netplay_server
                  ? OZONE_ENTRIES_ICONS_TEXTURE_HISTORY : OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            help = MSG_OZONE_NET_CONNECT;
            rgb = 0xFFAB54;
            break;
         case MENU_ENUM_LABEL_START_NET_RETROPAD:
            label = msg_hash_to_str(MSG_REMOTE_PAD_MENU);
            help = MSG_OZONE_NET_SEND;
            rgb = 0xEC759D;
            break;
#ifdef HAVE_REMOTE_RETROPAD
         case MSG_REMOTE_PAD_TEST:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
            label = msg_hash_to_str(MSG_OZONE_PAD_TEST);
            rgb = 0xEC759D;
            break;
         case MSG_REMOTE_PAD_FIND:
            label = msg_hash_to_str(MSG_OZONE_PAD_FIND);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN];
            rgb = 0x32C99D;
            break;
         case MSG_REMOTE_PAD_ADDRESS:
            label = msg_hash_to_str(MSG_OZONE_PAD_ADDRESS);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            rgb = 0x41B6FF;
            break;
         case MSG_REMOTE_PAD_SCAN:
            label = msg_hash_to_str(MSG_OZONE_PAD_SCAN);
            break;
         case MSG_REMOTE_PAD_LAYOUT:
            label = msg_hash_to_str(MSG_REMOTE_PAD_LAYOUT);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY];
            rgb = 0xFFAB54;
            break;
         case MENU_ENUM_LABEL_OVERLAY_EDITOR:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_REMAPPING_OPTIONS];
            rgb = 0x94A7BC;
            break;
         case MENU_ENUM_LABEL_VIBRATE_ON_KEYPRESS:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
            rgb = config_get_ptr()->bools.vibrate_on_keypress ? 0x32C99D : 0x94A7BC;
            snprintf(state_label, sizeof(state_label), "%s · %s", label,
                  msg_hash_to_str(config_get_ptr()->bools.vibrate_on_keypress
                     ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = state_label;
            break;
         case MSG_REMOTE_PAD_RECENT:
         case MSG_REMOTE_PAD_NEARBY:
            icon = icons[id == MSG_REMOTE_PAD_RECENT ? OZONE_ENTRIES_ICONS_TEXTURE_HISTORY
                  : OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN];
            rgb = 0x32C99D;
            break;
         case MSG_REMOTE_PAD_AUTO_ON:
         case MSG_REMOTE_PAD_AUTO_OFF:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
            rgb = id == MSG_REMOTE_PAD_AUTO_OFF ? 0x32C99D : 0x94A7BC;
            break;
         case MSG_REMOTE_PAD_FORGET:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
            rgb = 0xEC759D;
            break;
         case MSG_REMOTE_PAD_NAME:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS];
            label = msg_hash_to_str(MSG_OZONE_PAD_NAME);
            rgb = 0xFFAB54;
            break;
         case MSG_REMOTE_PAD_ENABLE:
         case MSG_REMOTE_PAD_DISABLE:
         {
            bool active = id == MSG_REMOTE_PAD_DISABLE;
            char player[64];
            snprintf(player, sizeof(player), msg_hash_to_str(MSG_OZONE_PAD_PLAYER),
                  (unsigned)rows->list[i].entry_idx + 1);
            snprintf(state_label, sizeof(state_label), "%s · %s", player,
                  msg_hash_to_str(active ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = state_label;
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
            rgb = active ? 0x32C99D : 0x41B6FF;
            break;
         }
         case MENU_ENUM_LABEL_NETWORK_INFO_ENTRY:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            rgb = 0x50CADB;
            break;
         case MSG_REMOTE_PAD_SHOW:
            label = rows->list[i].label;
            break;
#endif
         case MSG_REMOTE_PAD_RECEIVE:
            label = msg_hash_to_str(MSG_OZONE_PAIR_PAD);
            help = MSG_OZONE_NET_RECEIVE;
            rgb = 0x50CADB;
            break;
         case MENU_ENUM_LABEL_NETWORK_SETTINGS:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS];
            help = MSG_OZONE_NET_CONFIG;
            rgb = 0x94A7BC;
            break;
#ifdef HAVE_PYROWAVE
         case MENU_ENUM_LABEL_RECORDING_SETTINGS:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS];
            rgb = 0xFFAB54;
            break;
         case MENU_ENUM_LABEL_PYROWAVE_DISCOVERY_ENABLE:
         case MENU_ENUM_LABEL_PYROWAVE_FULL_OUTPUT:
         {
            bool discovery = id == MENU_ENUM_LABEL_PYROWAVE_DISCOVERY_ENABLE;
            bool enabled = discovery ? config_get_ptr()->bools.pyrowave_discovery_enable
                  : config_get_ptr()->bools.pyrowave_full_output;
            snprintf(state_label, sizeof(state_label), "%s · %s",
                  msg_hash_to_str(discovery ? MSG_OZONE_PYRO_DISCOVERY : MENU_ENUM_LABEL_VALUE_PYROWAVE_FULL_OUTPUT),
                  msg_hash_to_str(enabled ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            label = state_label;
            icon = icons[discovery ? OZONE_ENTRIES_ICONS_TEXTURE_STREAM : OZONE_ENTRIES_ICONS_TEXTURE_VIDEO];
            help = discovery ? MENU_ENUM_SUBLABEL_PYROWAVE_DISCOVERY_ENABLE
                  : MSG_OZONE_PYRO_OUTPUT_HELP;
            rgb = enabled ? 0x32C99D : 0x94A7BC;
            break;
         }
         case MENU_ENUM_LABEL_PYROWAVE_DEVICE_NAME:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_USER];
            label = config_get_ptr()->arrays.pyrowave_device_name;
            if (string_is_empty(label))
               label = msg_hash_to_str(MSG_OZONE_PYRO_NAME);
            help = MENU_ENUM_SUBLABEL_PYROWAVE_DEVICE_NAME;
            rgb = 0x41B6FF;
            break;
         case MENU_ENUM_LABEL_PYROWAVE_SHADER_DIRECTORY:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS];
            help = MENU_ENUM_SUBLABEL_PYROWAVE_SHADER_DIRECTORY;
            break;
         case MENU_ENUM_LABEL_PYROWAVE_SEND:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_STREAM];
            rgb = 0x50CADB;
            break;
         case MENU_ENUM_LABEL_PYROWAVE_ACCEPT:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK];
            label = msg_hash_to_str(MSG_OZONE_PYRO_ACCEPT);
            rgb = 0x32C99D;
            break;
         case MENU_ENUM_LABEL_PYROWAVE_DECLINE:
         case MENU_ENUM_LABEL_PYROWAVE_STOP:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
            label = msg_hash_to_str(id == MENU_ENUM_LABEL_PYROWAVE_STOP
                  ? MSG_OZONE_PYRO_STOP : MSG_OZONE_PYRO_DECLINE);
            rgb = 0xEC759D;
            break;
         case MENU_ENUM_LABEL_PYROWAVE_DEVICES:
            help = MSG_OZONE_NET_STREAM;
            rgb = 0xF57B59;
            break;
#endif
         default:
            rgb = 0xF57B59;
            break;
      }
#endif
      if (focused)
      {
         caption = help != MSG_UNKNOWN ? msg_hash_to_str(help) : rows->list[i].path;
#ifdef HAVE_OVERLAY
         if (id == MSG_OZONE_OVERLAY_EDIT || id == MSG_OVERLAY_QR_SHARE_PAGE)
            caption = ozone->overlay_home_name;
#endif
#ifdef HAVE_NETWORKING
         if (id == MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT && *config_get_ptr()->paths.netplay_server)
            caption = config_get_ptr()->paths.netplay_server;
#endif
      }
      ozone_home_tint(tint, rgb);
      gfx_display_blend_begin(disp->dispctx, userdata);
      if (focused)
         ozone_grid_panel(ozone, disp, userdata, dims, matrix,
               x - pad, y - pad, width + 2 * pad, height + 2 * pad, accent);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, width, height, base);
      gfx_display_set_alpha(tint, focused ? 0.26f : 0.12f);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, width, height, tint);
#ifdef HAVE_OVERLAY
      if (preview && preview->count)
      {
         int label_y = height - MAX(line, height / 6);
         int area = MAX(1, label_y - line / 2);
         gfx_display_set_alpha(tint, 1.0f);
         ozone_pad_preview_draw(ozone, preview, disp, userdata, dims, matrix,
               cx, y + area / 2, width, MAX(1, area - line), tint);
      }
      else
#endif
      {
         gfx_display_set_alpha(tint, light ? 0.55f : 0.30f);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
               cx, cy, size, tint);
         gfx_display_set_alpha(tint, 1.0f);
         if (icon && size > 0)
         {
            int d = size * (focused ? 60 : 54) * (int)ozone->net_scale[0] / 10000;
            if (id == MSG_LINK_PLAY || id == MENU_ENUM_LABEL_SESSION_SETUP)
            {
               int side = size / 3;
               ozone_draw_icon(disp, userdata, dims, side, side, icon,
                     cx - side, cy - side / 2, 0, 1, light ? ink : tint, matrix);
               ozone_draw_icon(disp, userdata, dims, side, side, icon,
                     cx, cy - side / 2, 0, 1, light ? ink : tint, matrix);
            }
            else
               ozone_draw_icon(disp, userdata, dims, d, d, icon,
                     cx - d / 2, cy - d / 2, 0, 1, light ? ink : tint, matrix);
         }
      }
#ifdef HAVE_OVERLAY
      if ((id == MSG_REMOTE_PAD_CURRENT || rows->list[i].type == FILE_TYPE_OVERLAY_BUILTIN)
            && cbs && cbs->checked)
         ozone_draw_icon(disp, userdata, dims, line, line,
               icons[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK], x + pad, y + pad,
               0, 1, ink, matrix);
#endif
      gfx_display_blend_end(disp->dispctx, userdata);
      ozone_home_text(ozone, dims, label, cx, y + height - MAX(line, height / 6),
            width - 2 * g.gap, focused ? ozone->theme->text_selected_rgba
            : ozone->theme->text_rgba, true);
   }
#ifdef HAVE_OVERLAY
   if ((ozone_net_page_id(ozone) == OZ_NET_PICKER || ozone_overlay_picker())
         && st->selection_ptr < rows->size)
   {
      const struct menu_row *row = &rows->list[st->selection_ptr];
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)row->actiondata;
      const char *group = msg_hash_to_str(ozone_overlay_picker()
            ? MSG_OZONE_PICK_MINE : MSG_REMOTE_PAD_LAYOUT);
      size_t key = row->type == FILE_TYPE_OVERLAY_BUILTIN
            ? row->entry_idx : row->entry_idx >= 2 ? row->entry_idx - 2 : ARRAY_SIZE(overlay_builtin_pads);
      if (key < ARRAY_SIZE(overlay_builtin_pads))
         group = msg_hash_to_str(ozone_pad_groups[ozone_pad_group(&overlay_builtin_pads[key])]);
      else if (row->type == FILE_TYPE_OVERLAY_BUILTIN || row->entry_idx >= 2)
         group = msg_hash_to_str(MSG_OZONE_PICK_MINE);
      if (cbs && cbs->checked)
         group = msg_hash_to_str(MSG_OZONE_PICK_ACTIVE);
      if (ozone->layout_template)
         group = msg_hash_to_str(MSG_OZONE_LAYOUT_CHOOSE);
      if (ozone->layout_assign)
         group = ozone->layout_prompt;
      ozone_home_text(ozone, dims, group, w / 2, ozone->dimensions.header_height + line,
            w * 9 / 10, ozone->theme->text_rgba, false);
   }
#endif
#ifdef HAVE_NETWORKING
   if (ozone_net_page_id(ozone) == OZ_NET_RECEIVER)
      ozone_home_text(ozone, dims, msg_hash_to_str(MSG_REMOTE_PAD_TRUST),
            w / 2, ozone->dimensions.header_height + line, w * 9 / 10,
            ozone->theme->text_rgba, false);
#ifdef HAVE_PYROWAVE
   else if (ozone_net_page_id(ozone) == OZ_NET_PYRO)
   {
      enum msg_hash_enums status = !config_get_ptr()->bools.pyrowave_discovery_enable
            ? MSG_OZONE_PYRO_OFF : MSG_OZONE_PYRO_WAIT;
      if (menu_main_row(rows, MENU_ENUM_LABEL_PYROWAVE_ACCEPT) >= 0)
         status = MSG_OZONE_PYRO_REQUEST;
      else if (menu_main_row(rows, MENU_ENUM_LABEL_PYROWAVE_STOP) >= 0)
         status = MSG_OZONE_PYRO_ACTIVE;
      else if (menu_main_row(rows, MENU_ENUM_LABEL_PYROWAVE_SEND) >= 0)
         status = MSG_OZONE_PYRO_READY;
      ozone_home_text(ozone, dims, msg_hash_to_str(status), w / 2,
            ozone->dimensions.header_height + line, w * 9 / 10,
            ozone->theme->text_rgba, false);
   }
#endif
   else if (ozone_net_page_id(ozone) == OZ_NET_FILTERS)
   {
      unsigned total;
      unsigned matches = ozone_room_matches(&total);
      char summary[128];
      if (total)
         snprintf(summary, sizeof(summary), msg_hash_to_str(MSG_OZONE_FILTER_MATCH), matches, total);
      ozone_home_text(ozone, dims, total ? summary : msg_hash_to_str(MSG_OZONE_FILTER_SEARCH),
            w / 2, ozone->dimensions.header_height + line, w * 9 / 10,
            ozone->theme->text_rgba, false);
   }
   else if (ozone_net_page_id(ozone) == OZ_NET_HOST)
   {
      enum msg_hash_enums status = menu_main_row(rows, MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST) >= 0
            ? MSG_OZONE_HOST_READY : menu_main_row(rows, MENU_ENUM_LABEL_NETPLAY_DISCONNECT) >= 0
            ? MSG_OZONE_HOST_ACTIVE : MSG_OZONE_HOST_CLIENT;
      if (status == MSG_OZONE_HOST_ACTIVE && !runloop_content_loaded())
         status = MENU_ENUM_LABEL_VALUE_NETPLAY_START_WHEN_LOADED;
      ozone_home_text(ozone, dims, msg_hash_to_str(status), w / 2,
            ozone->dimensions.header_height + line, w * 9 / 10,
            ozone->theme->text_rgba, false);
   }
   else if (ozone_net_page_id(ozone) == OZ_NET_LINK)
   {
      int top = ozone->dimensions.header_height;
      const char *hint = menu_link_play_hint();
      if (g.y - top >= line * 2)
         ozone_home_text(ozone, dims, hint, w / 2, (top + g.y) / 2,
               w - 4 * g.gap, ozone->theme->text_rgba, true);
      else if ((int)st->selection_ptr != menu_main_row(rows, MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT)
            && (int)st->selection_ptr != menu_main_row(rows, MSG_OZONE_JOIN_ADDRESS))
         caption = hint;
   }
#endif
   ozone_home_text(ozone, dims, caption, w / 2, bottom - line, w * 3 / 5,
         ozone->theme->text_rgba, false);
   if (g.count > g.page)
   {
      char page[32];
      snprintf(page, sizeof(page), "%d / %d", 1 + g.first / g.page,
            (g.count + g.page - 1) / g.page);
      ozone_home_text(ozone, dims, page, w * 9 / 10, bottom - line,
            w / 6, ozone->theme->text_rgba, false);
   }
}
#endif
