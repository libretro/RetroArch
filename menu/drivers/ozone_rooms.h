/* The action strip stays in place while the game list pages below it.
 * Indices are menu indices, including when a filter removes some hosts. */
#ifdef HAVE_NETWORKING
#include "../../network/netplay/netplay.h"
#endif

typedef struct ozone_room_layout
{
   int left, top, width, gap, columns, button, body, stride;
   int actions, count, first, page;
} ozone_room_layout_t;

static bool ozone_room_browser(void)
{
#ifdef HAVE_NETWORKING
   menu_list_t *lists = menu_state_get_ptr()->entries.list;
   menu_rows_t *rows = lists ? MENU_LIST_GET_SELECTION(lists, 0) : NULL;
   const menu_file_list_cbs_t *first = rows && rows->size
         ? (const menu_file_list_cbs_t*)rows->list[0].actiondata : NULL;
   const char *label = NULL;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   return first && string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_STR);
#else
   return false;
#endif
}

#include "ozone_net_edit.h"

static ozone_room_layout_t ozone_room_layout(ozone_handle_t *ozone, unsigned dims)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   ozone_room_layout_t r;
   int line = MAX(1, (int)ozone->fonts.entries_label.line_height);
   int w = VIDEO_SCALE_W(dims);
   int space = (int)VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height
         - ozone->dimensions.header_height;
   int bands, available;
   int target = MAX(1, line * (int)ozone->net_scale[1] / 20);
   r.count = (int)rows->size;
   r.actions = 0;
   while (r.actions < r.count)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
            rows->list[r.actions].actiondata;
      if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM)
         break;
      r.actions++;
   }
   r.left = w / 20;
   r.width = w - 2 * r.left;
   r.columns = MAX(1, MIN(r.actions, MAX(2, r.width / (10 * line))));
   bands = MAX(1, (r.actions + r.columns - 1) / r.columns);
   /* Balance wrapped tools so Enter Address never sits alone on a
    * second row when two equal rows fit. */
   r.columns = MAX(1, (r.actions + bands - 1) / bands);
   r.gap = MAX(1, line * (int)ozone->net_scale[2] / 300);
   r.top = ozone->dimensions.header_height + r.gap * 2;
   r.button = MAX(1, MIN(target, space / (bands + 2)));
   r.body = r.top + bands * r.button + r.gap * 2;
   available = MAX(1, (int)VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height
         - r.body - 2 * line);
   r.page = MAX(1, available / target);
   r.stride = MIN(target * 6 / 5, available / r.page);
   r.first = r.actions + MAX(0, (int)st->selection_ptr - r.actions) / r.page * r.page;
   return r;
}

static int ozone_room_hit(ozone_handle_t *ozone, int x, int y)
{
   ozone_room_layout_t r = ozone_room_layout(ozone, ozone->last_dims);
   int index, pitch = MAX(1, r.width / r.columns);
   x -= r.left;
   if (x < 0 || x >= r.width || y < r.top)
      return -1;
   if (y < r.body)
   {
      y -= r.top;
      if (x / pitch >= r.columns || x % pitch < r.gap || x % pitch >= pitch - r.gap
            || y % r.button < r.gap || y % r.button >= r.button - r.gap)
         return -1;
      index = y / r.button * r.columns + x / pitch;
      return index < r.actions ? index : -1;
   }
   y -= r.body;
   index = r.first + y / r.stride;
   return index < r.count && index < r.first + r.page
         && y % r.stride >= r.gap && y % r.stride < r.stride - r.gap ? index : -1;
}

static int ozone_room_move(ozone_handle_t *ozone, int i, enum menu_action action)
{
   ozone_room_layout_t r = ozone_room_layout(ozone, ozone->last_dims);
   bool tools = i < r.actions;
   switch (action)
   {
      case MENU_ACTION_LEFT:
         return tools ? MAX(0, i - 1) : MAX(r.actions, i - r.page);
      case MENU_ACTION_RIGHT:
         return tools ? MIN(r.actions - 1, i + 1) : MIN(r.count - 1, i + r.page);
      case MENU_ACTION_UP:
         if (tools) return i >= r.columns ? i - r.columns : i;
         return i == r.actions ? 0 : i - 1;
      case MENU_ACTION_DOWN:
         if (tools && i - i % r.columns + r.columns < r.actions)
            return MIN(r.actions - 1, i + r.columns);
         if (tools) return r.count > r.actions ? r.actions : i;
         return MIN(r.count - 1, i + 1);
      case MENU_ACTION_SCROLL_UP:
         return i < r.actions + r.page ? 0 : i - r.page;
      case MENU_ACTION_SCROLL_DOWN:
         return MIN(r.count - 1, tools ? r.actions : i + r.page);
      default:
         return i;
   }
}

#ifdef HAVE_NETWORKING
static unsigned ozone_room_matches(unsigned *total)
{
   const settings_t *settings = config_get_ptr();
   const unsigned *counts = menu_state_get_ptr()->ozone_room_counts;
   unsigned mask = (settings->bools.netplay_show_only_connectable ? OZ_ROOM_UNREACHABLE : 0)
         | (settings->bools.netplay_show_only_installed_cores ? OZ_ROOM_MISSING_CORE : 0)
         | (settings->bools.netplay_show_passworded ? 0 : OZ_ROOM_LOCKED);
   unsigned i, matches = 0;
   *total = 0;
   for (i = 0; i < ARRAY_SIZE(menu_state_get_ptr()->ozone_room_counts); i++)
   {
      *total += counts[i];
      if (!(i & mask))
         matches += counts[i];
   }
   return matches;
}

static void ozone_draw_rooms(ozone_handle_t *ozone, const uintptr_t *icons,
      gfx_display_t *disp, void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   net_driver_state_t *net = networking_state_get_ptr();
   ozone_room_layout_t r = ozone_room_layout(ozone, dims);
   int i, w = VIDEO_SCALE_W(dims);
   int line = ozone->fonts.entries_label.line_height;
   int pad = MAX(1, r.gap / 2);
   int pitch = r.width / r.columns;
   int bottom = VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height;
   uint32_t normal = ozone->theme->text_rgba;
   uint32_t selected = ozone->theme->text_selected_rgba;
   float ink[16], accent[16], base[16];
   const char *hint = NULL;
   char details[256], page[48], filters[96];
   const settings_t *settings = config_get_ptr();
   unsigned active = settings->bools.netplay_show_only_connectable
         + settings->bools.netplay_show_only_installed_cores
         + !settings->bools.netplay_show_passworded;
   if (pitch <= 2 * r.gap || r.button <= 2 * r.gap || r.stride <= 2 * r.gap)
      return;
   memcpy(ink, ozone->theme->text, sizeof(ink));
   memcpy(accent, ozone->theme_dynamic.cursor_border, sizeof(accent));
   memcpy(base, ozone->theme->selection, sizeof(base));
   gfx_display_set_alpha(ink, 1.0f);
   gfx_display_set_alpha(accent, 1.0f);
   gfx_display_set_alpha(base, 1.0f);
   for (i = 0; i < r.actions; i++)
   {
      const struct menu_row *row = &rows->list[i];
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)row->actiondata;
      enum msg_hash_enums id = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
      const char *label = row->path;
      int x = r.left + i % r.columns * pitch + r.gap;
      int y = r.top + i / r.columns * r.button + r.gap;
      int width = pitch - 2 * r.gap, height = r.button - 2 * r.gap;
      int d = MIN(height - line, MIN(height / 2, width / 3)
            * (int)ozone->net_scale[0] / 100);
      bool focus = (size_t)i == st->selection_ptr;
      uintptr_t icon = ozone_entries_icon_get_texture(ozone, icons, id,
            row->path, row->label, row->type, false);
      float tint[16];
      uint32_t color = 0xAD88FF;
      switch (id)
      {
         case MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS:
            label = msg_hash_to_str(MSG_OZONE_ROOM_FIND);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
            color = 0x41B6FF;
            break;
#ifdef HAVE_NETPLAYDISCOVERY
         case MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN:
            label = msg_hash_to_str(MSG_OZONE_ROOM_LAN);
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN];
            color = 0x32C99D;
            break;
#endif
         case MSG_OZONE_JOIN_ADDRESS:
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_ROOM_RELAY];
            color = 0x50CADB;
            break;
         case MENU_ENUM_LABEL_NETPLAY_LOBBY_FILTERS:
            label = msg_hash_to_str(MSG_OZONE_ROOM_FILTER);
            if (active)
            {
               snprintf(filters, sizeof(filters), msg_hash_to_str(MSG_OZONE_FILTER_ACTIVE), active);
               label = filters;
            }
            icon = icons[OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS];
            color = 0xFFAB54;
            break;
#ifdef HAVE_RQR
         case MSG_PROFILE_QR_JOIN_PASTE:
            label = msg_hash_to_str(MSG_OZONE_ROOM_PASTE);
            break;
         case MSG_PROFILE_QR_JOIN_SCAN:
            label = msg_hash_to_str(MSG_OZONE_ROOM_SCAN);
            break;
#endif
         default:
            break;
      }
      if (focus)
      {
         hint = row->path;
         if (id == MSG_OZONE_JOIN_ADDRESS)
            hint = msg_hash_to_str(MSG_OZONE_JOIN_ADDRESS_HELP);
#ifdef HAVE_RQR
         else if (id == MSG_PROFILE_QR_JOIN_PASTE || id == MSG_PROFILE_QR_JOIN_SCAN)
            hint = msg_hash_to_str(MSG_OZONE_JOIN_INVITE_HELP);
#endif
      }
      ozone_home_tint(tint, color);
      gfx_display_blend_begin(disp->dispctx, userdata);
      if (focus)
         ozone_grid_panel(ozone, disp, userdata, dims, matrix, x - pad, y - pad,
               width + 2 * pad, height + 2 * pad, accent);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, width, height, base);
      gfx_display_set_alpha(tint, focus ? 0.26f : 0.14f);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, width, height, tint);
      gfx_display_set_alpha(tint, 1.0f);
      if (icon && height >= 3 * line)
         ozone_draw_icon(disp, userdata, dims, d, d, icon, x + (width - d) / 2,
               y + (height - line - d) / 2, 0, 1,
               ozone->theme == &ozone_theme_light ? ink : tint, matrix);
      gfx_display_blend_end(disp->dispctx, userdata);
      ozone_home_text(ozone, dims, label, x + width / 2,
            y + (height >= 3 * line ? height - line * 3 / 4 : height / 2),
            width - 2 * r.gap, focus ? selected : normal, false);
   }
   if (r.count == r.actions)
   {
      int cy = (r.body + bottom) / 2;
      unsigned total;
      ozone_room_matches(&total);
      ozone_home_text(ozone, dims, msg_hash_to_str(total ? MSG_OZONE_FILTER_HIDDEN : MSG_OZONE_ROOM_EMPTY),
            w / 2, cy - line, r.width, normal, true);
      ozone_home_text(ozone, dims, msg_hash_to_str(MSG_OZONE_ROOM_HELP),
            w / 2, cy + line, r.width, normal, false);
   }
   for (i = r.first; i < MIN(r.count, r.first + r.page); i++)
   {
      const struct menu_row *row = &rows->list[i];
      unsigned index = row->type - MENU_SETTINGS_NETPLAY_ROOMS_START;
      const struct netplay_room *room;
      bool focus = (size_t)i == st->selection_ptr;
      bool narrow = r.width < 32 * line;
      int x = r.left + r.gap, y = r.body + (i - r.first) * r.stride + r.gap;
      int width = r.width - 2 * r.gap, height = r.stride - 2 * r.gap;
      int d = MIN(height / 2, line * 2), cx = x + d + line;
      int icon_size = d * (int)ozone->net_scale[0] / 100;
      int left = x + 2 * d + 2 * line;
      int right = x + width - line;
      int split = narrow ? right : right - width / 3;
      char meta[512], players[96] = {0};
      const char *title, *status, *connection;
      float tint[16];
      if (!net->room_list || net->room_count <= 0 || index >= (unsigned)net->room_count)
         continue;
      room = &net->room_list[index];
      title = *room->gamename && !string_is_equal_case_insensitive(room->gamename, "N/A")
            ? room->gamename : room->nickname;
      connection = msg_hash_to_str(room->lan ? MSG_LOCAL :
            room->host_method == NETPLAY_HOST_METHOD_MITM ? MSG_INTERNET_RELAY : MSG_INTERNET);
      status = msg_hash_to_str(!room->connectable ? MSG_OZONE_ROOM_UNREACHABLE
            : !row->entry_idx ? MSG_OZONE_ROOM_MISSING : MSG_OZONE_ROOM_CORE);
      if (!room->lan && room->player_count >= 0)
      {
         if (room->spectator_count > 0)
            snprintf(players, sizeof(players), msg_hash_to_str(MSG_NETPLAY_SPECTATORS_INFO),
                  room->player_count, room->spectator_count);
         else
            snprintf(players, sizeof(players), msg_hash_to_str(MSG_NETPLAY_PLAYERS_INFO),
                  room->player_count);
      }
      snprintf(meta, sizeof(meta), "%s%s%s  ·  %s%s%s%s%s",
            title != room->nickname ? room->nickname : "",
            title != room->nickname ? "  ·  " : "", room->corename, connection,
            room->has_password ? "  ·  " : "",
            room->has_password ? msg_hash_to_str(MSG_OZONE_ROOM_LOCK) : "",
            room->has_spectate_password ? "  ·  " : "",
            room->has_spectate_password ? msg_hash_to_str(MSG_OZONE_ROOM_WATCH) : "");
      if (focus)
      {
         snprintf(details, sizeof(details), "%s  ·  %s %s  ·  %08X",
               row->path, room->corename, room->coreversion, (unsigned)room->gamecrc);
         hint = details;
      }
      ozone_home_tint(tint, !room->connectable ? 0xEC759D
            : row->entry_idx ? 0x32C99D : 0xFFAB54);
      gfx_display_blend_begin(disp->dispctx, userdata);
      if (focus)
         ozone_grid_panel(ozone, disp, userdata, dims, matrix, x - pad, y - pad,
               width + 2 * pad, height + 2 * pad, accent);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, width, height, base);
      gfx_display_set_alpha(tint, focus ? 0.18f : 0.08f);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, width, height, tint);
      gfx_display_set_alpha(tint, 0.25f);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
            cx, y + height / 2, d * 2, tint);
      gfx_display_set_alpha(tint, 1.0f);
      ozone_draw_icon(disp, userdata, dims, icon_size, icon_size,
            icons[room->lan ? OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN : OZONE_ENTRIES_ICONS_TEXTURE_ROOM],
            cx - icon_size / 2, y + (height - icon_size) / 2, 0, 1,
            ozone->theme == &ozone_theme_light ? ink : tint, matrix);
      gfx_display_blend_end(disp->dispctx, userdata);
      ozone_home_text_aligned(ozone, dims, title, left, y + height / (narrow ? 4 : 3),
            split - left, focus ? selected : normal, true, true);
      ozone_home_text_aligned(ozone, dims, meta, left, y + (narrow ? height / 2 : height * 2 / 3),
            split - left, normal, false, true);
      if (!narrow)
      {
         int mid = (right + split) / 2;
         ozone_home_text(ozone, dims, status, mid, y + (*players ? height / 3 : height / 2),
               right - split, normal, false);
         ozone_home_text(ozone, dims, players, mid, y + height * 2 / 3,
               right - split, normal, false);
      }
      else
      {
         ozone_home_text_aligned(ozone, dims, status, left, y + height * 3 / 4,
               right - left, normal, false, true);
         if (focus && *players)
            hint = players;
      }
   }
   ozone_home_text(ozone, dims, hint, w / 2, bottom - line, w * 3 / 5, normal, false);
   if (r.count - r.actions > r.page)
   {
      snprintf(page, sizeof(page), "%d–%d / %d", r.first - r.actions + 1,
            MIN(r.count, r.first + r.page) - r.actions, r.count - r.actions);
      ozone_home_text(ozone, dims, page, w * 9 / 10, bottom - line, w / 6, normal, false);
   }
}
#endif
