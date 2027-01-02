#ifndef OZONE_NET_LAYOUT_H
#define OZONE_NET_LAYOUT_H

#include "../core_instance.h"

enum ozone_net_page { OZ_NET_HUB, OZ_NET_LINK, OZ_NET_ROOMS, OZ_NET_PAD, OZ_NET_RECEIVER, OZ_NET_PYRO, OZ_NET_HOST, OZ_NET_FILTERS, OZ_NET_PICKER, OZ_OVERLAY_PICKER, OZ_OVERLAY_HOME, OZ_OVERLAY_DETAILS };

#ifdef HAVE_OVERLAY
#include "../input/overlay_v2_builtin.h"

/* These positions are saved as letters. Keep unavailable actions in
 * their original slots so a build without QR preserves the user's order. */
static const enum msg_hash_enums ozone_detail_actions[] = {
   MSG_OZONE_LAYOUT_USE, MSG_OVERLAY_EDIT_LAYOUT, MSG_OZONE_LAYOUT_COPY,
   MSG_OZONE_LAYOUT_ASSIGN, MSG_OZONE_LAYOUT_RENAME, MSG_OVERLAY_QR_SHARE_PAGE,
   MSG_OZONE_LAYOUT_DELETE, MSG_OZONE_LAYOUT_TRY
};

static const enum msg_hash_enums ozone_overlay_actions[] = {
   MSG_OZONE_OVERLAY_LIBRARY, MSG_OZONE_LAYOUT_CREATE, MSG_OZONE_OVERLAY_EDIT,
   MSG_OZONE_LAYOUT_ASSIGN, MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_ENABLE,
   MSG_OZONE_OVERLAY_APPEARANCE, MSG_OVERLAY_QR_SHARE_PAGE, MSG_OVERLAY_QR_IMPORT
};

static bool ozone_overlay_qr_enabled(void)
{
#ifdef HAVE_RQR
   return config_get_ptr()->bools.qr_code_enable;
#else
   return false;
#endif
}

static bool ozone_overlay_available(unsigned key)
{
   if (key >= ARRAY_SIZE(ozone_overlay_actions))
      return false;
   if (ozone_overlay_actions[key] == MSG_OVERLAY_QR_SHARE_PAGE ||
         ozone_overlay_actions[key] == MSG_OVERLAY_QR_IMPORT)
      return ozone_overlay_qr_enabled();
   return true;
}

/* Stable group keys, independent of translations and preset indices. */
enum ozone_pad_group
{
   OZ_PAD_DIGITAL, OZ_PAD_ANALOG, OZ_PAD_ARCADE, OZ_PAD_RACING,
   OZ_PAD_LEFT, OZ_PAD_ONE, OZ_PAD_SPECIAL, OZ_PAD_MINE, OZ_PAD_GROUPS
};

static const enum msg_hash_enums ozone_pad_groups[OZ_PAD_GROUPS] = {
   MSG_OZONE_PICK_DIGITAL, MSG_OZONE_PICK_ANALOG, MSG_OZONE_PICK_ARCADE,
   MSG_OZONE_PICK_RACING, MSG_OZONE_PICK_LEFT, MSG_OZONE_PICK_ONE,
   MSG_OZONE_PICK_SPECIAL, MSG_OZONE_PICK_MINE
};

static unsigned ozone_pad_group(const struct overlay_builtin_pad *pad)
{
   const char *path = pad->path;
   if (string_starts_with_size(path, "builtin:one-handed-", STRLEN_CONST("builtin:one-handed-")))
      return OZ_PAD_ONE;
   if (string_is_equal(path, "builtin:gba-left") || string_is_equal(path, "builtin:snes-left"))
      return OZ_PAD_LEFT;
   if (string_starts_with_size(path, "builtin:arcade-racing", STRLEN_CONST("builtin:arcade-racing")))
      return OZ_PAD_RACING;
   if (string_starts_with_size(path, "builtin:leverless", STRLEN_CONST("builtin:leverless"))
         || string_is_equal(path, "builtin:arcade-6"))
      return OZ_PAD_ARCADE;
   if (string_is_equal(path, "builtin:computer") || string_is_equal(path, "builtin:control-panel")
         || string_is_equal(path, "builtin:flip-phone") || string_is_equal(path, "builtin:palm")
         || string_is_equal(path, "builtin:scummvm-mouse"))
      return OZ_PAD_SPECIAL;
   return pad->sticks ? OZ_PAD_ANALOG : OZ_PAD_DIGITAL;
}
#endif

enum ozone_room_filter
{
   OZ_ROOM_UNREACHABLE = 1,
   OZ_ROOM_MISSING_CORE = 2,
   OZ_ROOM_LOCKED = 4
};

#ifdef HAVE_NETWORKING
/* Host can be reached directly or through Link Play. Its settings tile
 * opens the same native list one level deeper. */
static bool ozone_net_host_page(void)
{
   menu_list_t *lists = menu_state_get_ptr()->entries.list;
   menu_rows_t *stack = lists ? MENU_LIST_GET(lists, 0) : NULL;
   return stack && (stack->size == 2 || (stack->size == 3 &&
            string_is_equal(stack->list[1].label, msg_hash_to_str(MSG_LINK_PLAY))))
         && string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_NETWORK_HOSTING_SETTINGS_LIST_STR);
}

/* Keys are persistent across builds. Lowercase hides a shortcut. */
struct ozone_net_slot
{
   char key;
   enum msg_hash_enums id, label;
};

static const struct ozone_net_slot *ozone_net_slots(unsigned page)
{
   static const struct ozone_net_slot filters[] = {
      {'A', MENU_ENUM_LABEL_NETPLAY_SHOW_ONLY_CONNECTABLE, MSG_OZONE_FILTER_CONNECT},
      {'B', MENU_ENUM_LABEL_NETPLAY_SHOW_ONLY_INSTALLED_CORES, MSG_OZONE_FILTER_CORES},
      {'C', MENU_ENUM_LABEL_NETPLAY_SHOW_PASSWORDED, MSG_OZONE_FILTER_LOCKED},
      {0}
   };
   static const struct ozone_net_slot host[] = {
      {'A', MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE, MSG_OZONE_HOST_PUBLIC},
      {'B', MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER, MSG_OZONE_HOST_RELAY},
      {'C', MENU_ENUM_LABEL_NETPLAY_PASSWORD, MSG_OZONE_HOST_PLAY},
      {'D', MENU_ENUM_LABEL_NETPLAY_SPECTATE_PASSWORD, MSG_OZONE_HOST_WATCH},
      {'E', MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING, MENU_ENUM_LABEL_VALUE_NETPLAY_ALLOW_PAUSING},
      {'F', MENU_ENUM_LABEL_NETPLAY_LINK, MENU_ENUM_LABEL_VALUE_NETPLAY_LINK},
      {'G', MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS, MSG_OZONE_HOST_SETTINGS},
      {0}
   };
   static const struct ozone_net_slot hub[] = {
      {'A', MENU_ENUM_LABEL_NETPLAY, MSG_OZONE_BROWSE_ROOMS},
      {'B', MSG_LINK_PLAY, MSG_LINK_PLAY},
      {'C', MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS, MENU_ENUM_LABEL_VALUE_NETWORK_HOSTING_SETTINGS},
      {'D', MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT, MSG_OZONE_DIRECT_CONNECT},
#ifdef HAVE_REMOTE_RETROPAD
      {'E', MENU_ENUM_LABEL_START_NET_RETROPAD, MSG_REMOTE_PAD_MENU},
      {'F', MSG_REMOTE_PAD_RECEIVE, MSG_OZONE_PAIR_PAD},
#endif
#ifdef HAVE_PYROWAVE
      {'G', MENU_ENUM_LABEL_PYROWAVE_DEVICES, MENU_ENUM_LABEL_VALUE_PYROWAVE_DEVICES},
#endif
      {'H', MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING, MENU_ENUM_LABEL_VALUE_QUICK_MENU_START_STREAMING},
      {'I', MENU_ENUM_LABEL_NETWORK_SETTINGS, MENU_ENUM_LABEL_VALUE_NETWORK_SETTINGS},
      {'J', MSG_OZONE_JOIN_ADDRESS, MSG_OZONE_JOIN_ADDRESS},
      {0}
   };
   static const struct ozone_net_slot link[] = {
      {'A', MENU_ENUM_LABEL_NETPLAY_LINK, MENU_ENUM_LABEL_VALUE_NETPLAY_LINK},
      {'B', MENU_ENUM_LABEL_LOAD_CONTENT_LIST, MSG_OZONE_LINK_LOAD},
      {'C', MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS, MENU_ENUM_LABEL_VALUE_NETWORK_HOSTING_SETTINGS},
      {'D', MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT, MSG_OZONE_DIRECT_CONNECT},
      {'E', MENU_ENUM_LABEL_NETPLAY, MSG_OZONE_BROWSE_ROOMS},
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
      {'F', MENU_ENUM_LABEL_SESSION_SETUP, MSG_OZONE_LINK_LOCAL},
#endif
      {'G', MSG_OZONE_JOIN_ADDRESS, MSG_OZONE_JOIN_ADDRESS},
      {0}
   };
   static const struct ozone_net_slot rooms[] = {
      {'A', MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS, MSG_OZONE_ROOM_FIND},
#ifdef HAVE_NETPLAYDISCOVERY
      {'B', MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN, MSG_OZONE_ROOM_LAN},
#endif
      {'C', MENU_ENUM_LABEL_NETPLAY_LOBBY_FILTERS, MSG_OZONE_ROOM_FILTER},
#ifdef HAVE_RQR
      {'D', MSG_PROFILE_QR_JOIN_PASTE, MSG_OZONE_ROOM_PASTE},
      {'E', MSG_PROFILE_QR_JOIN_SCAN, MSG_OZONE_ROOM_SCAN},
#endif
      {'F', MSG_OZONE_JOIN_ADDRESS, MSG_OZONE_JOIN_ADDRESS},
      {0}
   };
#ifdef HAVE_PYROWAVE
   static const struct ozone_net_slot pyro[] = {
      {'A', MENU_ENUM_LABEL_PYROWAVE_DISCOVERY_ENABLE, MSG_OZONE_PYRO_DISCOVERY},
      {'B', MENU_ENUM_LABEL_PYROWAVE_FULL_OUTPUT, MENU_ENUM_LABEL_VALUE_PYROWAVE_FULL_OUTPUT},
      {'C', MENU_ENUM_LABEL_PYROWAVE_DEVICE_NAME, MSG_OZONE_PYRO_NAME},
      {'D', MENU_ENUM_LABEL_PYROWAVE_SHADER_DIRECTORY, MENU_ENUM_LABEL_VALUE_PYROWAVE_SHADER_DIRECTORY},
      {'E', MENU_ENUM_LABEL_RECORDING_SETTINGS, MENU_ENUM_LABEL_VALUE_RECORDING_SETTINGS},
      {0}
   };
#endif
#ifdef HAVE_REMOTE_RETROPAD
   static const struct ozone_net_slot pad[] = {
      {'A', MSG_REMOTE_PAD_TEST, MSG_OZONE_PAD_TEST},
      {'B', MSG_REMOTE_PAD_FIND, MSG_OZONE_PAD_FIND},
      {'C', MSG_REMOTE_PAD_ADDRESS, MSG_OZONE_PAD_ADDRESS},
#ifdef HAVE_RQR
      {'D', MSG_REMOTE_PAD_SCAN, MSG_OZONE_PAD_SCAN},
#endif
#ifdef HAVE_OVERLAY
      {'E', MSG_REMOTE_PAD_LAYOUT, MSG_REMOTE_PAD_LAYOUT},
      {'F', MENU_ENUM_LABEL_OVERLAY_EDITOR, MENU_ENUM_LABEL_VALUE_OVERLAY_EDITOR},
      {'G', MENU_ENUM_LABEL_VIBRATE_ON_KEYPRESS, MENU_ENUM_LABEL_VALUE_VIBRATE_ON_KEYPRESS},
#endif
      {'H', MSG_REMOTE_PAD_RECEIVE, MSG_OZONE_PAIR_PAD},
      {0}
   };
   if (page == OZ_NET_PAD)
      return pad;
#endif
#ifdef HAVE_PYROWAVE
   if (page == OZ_NET_PYRO)
      return pyro;
#endif
   if (page == OZ_NET_FILTERS)
      return filters;
   if (page == OZ_NET_HOST)
      return host;
   return page == OZ_NET_HUB ? hub : page == OZ_NET_LINK ? link : rooms;
}

#endif

#define OZ_NET_KEYS 16

static void ozone_net_order(unsigned page, unsigned char *order, unsigned *hidden)
{
   const char *p = config_get_ptr()->arrays.ozone_net_layout[page];
   unsigned seen = 0, n = 0, i;
   *hidden = 0;
#ifdef HAVE_OVERLAY
   /* Keep saved action keys stable. New menus put Try next to Use. */
   if (page == OZ_OVERLAY_DETAILS && (!*p || *p == ','))
   {
      order[n++] = 0;
      order[n++] = 7;
      seen |= 1u | (1u << 7);
   }
   if ((page == OZ_NET_PICKER || page == OZ_OVERLAY_PICKER) && (!*p || *p == ','))
   {
      order[n++] = OZ_PAD_MINE;
      seen |= 1u << OZ_PAD_MINE;
   }
#endif
   for (; *p && *p != ','; p++)
   {
      unsigned key = (*p & ~32) - 'A';
      if (key >= OZ_NET_KEYS || (seen & (1u << key)))
         continue;
      seen |= 1u << key;
      if (*p >= 'a')
         *hidden |= 1u << key;
      order[n++] = key;
   }
   for (i = 0; i < OZ_NET_KEYS; i++)
      if (!(seen & (1u << i)))
         order[n++] = i;
}
#endif
