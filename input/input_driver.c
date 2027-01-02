/**
 *  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Andr s Su rez (input mapper code)
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under
 *  the terms of the GNU General Public License as published by the Free
 *  Software Foundation, either version 3 of the License, or (at your option)
 *  any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT
 *  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 *  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 *  more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with RetroArch. If not, see <http://www.gnu.org/licenses/>.
 **/

#include <memory/mem_stats.h>
#include "libretro.h"
#include <queues/message_queue.h>
#include <streams/interface_stream.h>
#define _USE_MATH_DEFINES
#include <math.h>
#include <stddef.h>

#if defined(__linux__) && !defined(ANDROID)
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#endif
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <clamping.h>
#include <retro_endianness.h>
#include <compat/intrinsics.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif /* HAVE_CONFIG_H */

#if defined(_WIN32) && !defined(SOCKET)
#include <winsock2.h>
#endif

#include "input_driver.h"
#include "overlay_button_style.h"
#ifdef HAVE_THREADS
#include "input_key_lane.h"
#endif
#include "input_text_slots.h"
#include "common/input_device_pins.h"
#include "common/input_ignore_devices.h"
#include "common/overlay_contact.h"
#ifdef HAVE_OVERLAY
#include "overlay_v2_builtin.h"
#include "../led/led_defines.h"
#endif
#include "../gfx/gfx_instrument.h"
#include "../gfx/gfx_surface.h"
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#include "input_keymaps.h"
#include "input_remapping.h"
#include "input_osk.h"
#include "input_output_store.h"
#include "input_registry.h"
#include "input_device_pool.h"
#include "input_types.h"

#ifdef HAVE_MIST
#include "../steam/steam.h"
#endif

#ifdef HAVE_COCOATOUCH
#include "../ui/drivers/cocoa/apple_platform.h"
#endif

#ifdef HAVE_BSV_MOVIE
#include "bsv/bsvmovie.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos.h"
#endif

#ifdef HAVE_NETWORKING
#include <net/net_compat.h>
#include <net/net_socket.h>
#endif

#ifdef HAVE_NETWORKING
#include "../network/netplay/netplay.h"
#endif

#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#ifdef HAVE_RQR
#include "../menu/menu_qr.h"
#endif
#ifdef HAVE_CORE_SIGNATURES
#include "../core_trust_runtime.h"
#endif
#endif

#include "../accessibility.h"
#include "../command.h"
#include "../config.def.keybinds.h"
#include "../configuration.h"
#include "../config.def.h"
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../gfx/common/win32_common.h"
#endif
#include "../core_info.h"
#include "../core_instance.h"
#include "../driver.h"
#include "../frontend/frontend_driver.h"
#include "../frontend/clipboard.h"
#include "../list_special.h"
#include "../paths.h"
#include "../performance_counters.h"
#include "../retroarch.h"
#include "../tasks/tasks_internal.h"
#include "../verbosity.h"
#include "../gfx/video_driver.h"
#ifdef HAVE_OPENXR
#include "common/input_openxr.h"
#endif

#ifdef ANDROID
#include "../frontend/drivers/platform_unix.h"
#endif

#include "../ai/game_ai.h"
#include <compat/strl.h>
#ifdef HAVE_MCP
#include "../network/mcp_server.h"
#endif
#ifdef HAVE_CRYPTO
#include <crypto/crypto.h>
#include <crypto/kdf.h>
#endif
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

/* Force a helper out of line even though it has a single call site.
 * Follows the RXML_NOINLINE precedent in
 * libretro-common/formats/xml/rxml.c.  Under -Os the compiler already
 * optimises for size and the outlining only adds call overhead, so it
 * is disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define INPUT_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define INPUT_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define INPUT_NOINLINE __declspec(noinline)
#else
#define INPUT_NOINLINE
#endif

/* The other way: a once-a-port-a-frame helper with a single call site
 * that the compiler's size limits would leave out of line. Not at -O0
 * or -Os. */
#if defined(__GNUC__) && defined(__OPTIMIZE__) && !defined(__OPTIMIZE_SIZE__)
#define INPUT_FORCEINLINE INLINE __attribute__((always_inline))
#elif defined(_MSC_VER) && _MSC_VER >= 1200
#define INPUT_FORCEINLINE __forceinline
#else
#define INPUT_FORCEINLINE
#endif

#define HOLD_BTN_DELAY_SEC 2

static INLINE void input_core_read_gate_set(input_driver_state_t *st)
{
   st->core_read_gate = st->core_hold_armed | st->enabler_tap_active
      | st->enabler_tap_idle;
}

/* Precomputed reciprocals used in analog input scaling.
 * 0x8000 = 32768 is the full int16 range (unsigned half),
 * 0x7fff = 32767 is the max positive int16 value. */
#define INV_0x8000 (1.0f / 0x8000)
#define INV_0x7fff (1.0f / 0x7fff)

/* Depends on ASCII character values */
#define ISPRINT(c) (((int)(c) >= ' ' && (int)(c) <= '~') ? 1 : 0)
#define IS_UTF8_CONTINUATION(c) ((((uint8_t)(c)) & 0xc0) == 0x80)

#define INPUT_REMOTE_KEY_PRESSED(input_st, key, port) (input_st->remote_st_ptr.buttons[(port)] & (UINT64_C(1) << (key)))

#define IS_COMPOSITION(c)       ( (c & 0x0F000000) ? 1 : 0)
#define IS_COMPOSITION_KR(c)    ( (c & 0x01000000) ? 1 : 0)
#define IS_END_COMPOSITION(c)   ( (c & 0xF0000000) ? 1 : 0)

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
#include "remote_retropad_lan.h"
struct input_remote
{
   retro_time_t discovery_next;
   int discovery_fd;
   int net_fd[MAX_USERS];
   /* "First Sender Only": the address each user listens to, once a
    * first message has come */
   uint32_t sender[MAX_USERS];
   /* the device last heard, and the port listened on, for the menu */
   uint32_t last[MAX_USERS];
   uint16_t port[MAX_USERS];
   bool     sender_known[MAX_USERS];
   bool     heard[MAX_USERS];
};
#endif


/**
 * check_input_driver_block_hotkey:
 *
 * Checks if 'hotkey enable' key is pressed.
 *
 * If we haven't bound anything to this,
 * always allow hotkeys.

 * If we hold ENABLE_HOTKEY button, block all libretro input to allow
 * hotkeys to be bound to same keys as RetroPad.
 **/
#define CHECK_INPUT_DRIVER_BLOCK_HOTKEY(normal_bind, autoconf_bind) \
( \
         (((RETRO_KEYBIND_KEY(normal_bind))      != RETROK_UNKNOWN) \
      || RETRO_KEYBIND_HAS_MBUTTON(normal_bind) \
      || ((normal_bind)->joykey    != NO_BTN) \
      || ((normal_bind)->joyaxis   != AXIS_NONE) \
      || ((RETRO_KEYBIND_KEY(autoconf_bind))     != RETROK_UNKNOWN) \
      || ((autoconf_bind)->joykey  != NO_BTN) \
      || ((autoconf_bind)->joyaxis != AXIS_NONE)) \
)

/* Human readable order of input binds */
const unsigned input_config_bind_order[24] = {
   RETRO_DEVICE_ID_JOYPAD_UP,
   RETRO_DEVICE_ID_JOYPAD_DOWN,
   RETRO_DEVICE_ID_JOYPAD_LEFT,
   RETRO_DEVICE_ID_JOYPAD_RIGHT,
   RETRO_DEVICE_ID_JOYPAD_B,
   RETRO_DEVICE_ID_JOYPAD_A,
   RETRO_DEVICE_ID_JOYPAD_Y,
   RETRO_DEVICE_ID_JOYPAD_X,
   RETRO_DEVICE_ID_JOYPAD_SELECT,
   RETRO_DEVICE_ID_JOYPAD_START,
   RETRO_DEVICE_ID_JOYPAD_L,
   RETRO_DEVICE_ID_JOYPAD_R,
   RETRO_DEVICE_ID_JOYPAD_L2,
   RETRO_DEVICE_ID_JOYPAD_R2,
   RETRO_DEVICE_ID_JOYPAD_L3,
   RETRO_DEVICE_ID_JOYPAD_R3,
   19, /* Left Analog Up */
   18, /* Left Analog Down */
   17, /* Left Analog Left */
   16, /* Left Analog Right */
   23, /* Right Analog Up */
   22, /* Right Analog Down */
   21, /* Right Analog Left */
   20, /* Right Analog Right */
};

/**************************************/
/* TODO/FIXME - turn these into static global variable */
/* The binds: what each user has configured, and what the profile of
 * the controller on each port gives.
 *
 * A user's binds are a row, one place for every bind there is, and so
 * are a controller's. They were two tables of sixteen rows each, 25,088
 * bytes, though most rows hold nothing of their own: a user who has
 * configured nothing has the defaults, the same ones as the next such
 * user, and a port with no controller, or one with no profile, has
 * nothing behind any bind.
 *
 * So a row is shared until it is written. The tables are sixteen
 * pointers each; they start at the three rows below - the first user's
 * defaults, every other user's, and a controller's nothing - and a row
 * becomes its user's or its port's own, a copy, at the first write to
 * it (the _edit calls). Readers index the tables as they did. A row
 * that has become someone's own stays so and is never freed: putting
 * the binds back to their defaults, or forgetting a controller, writes
 * into it. So an address a reader took is good for as long as it was
 * before, and the only change it can meet is the one from a shared
 * row to an own one that says the same. */
#define INPUT_BINDS_ROW_BYTES \
   (RARCH_BIND_LIST_END * sizeof(struct retro_keybind))

static struct retro_keybind input_binds_first_user[RARCH_BIND_LIST_END];
static struct retro_keybind input_binds_other_users[RARCH_BIND_LIST_END];
static struct retro_keybind input_binds_no_profile[RARCH_BIND_LIST_END];

struct retro_keybind *input_config_binds[MAX_USERS] = {
   input_binds_first_user,
   input_binds_other_users, input_binds_other_users, input_binds_other_users,
   input_binds_other_users, input_binds_other_users, input_binds_other_users,
   input_binds_other_users, input_binds_other_users, input_binds_other_users,
   input_binds_other_users, input_binds_other_users, input_binds_other_users,
   input_binds_other_users, input_binds_other_users, input_binds_other_users
};
typedef char input_binds_rows_for_sixteen[(MAX_USERS == 16) ? 1 : -1];

/* What a bind's button and its axis are called, for the binds that are
 * called anything: a controller's profile names some of its buttons
 * and axes, and a user's bind takes the name over when the menu fills
 * it in from the profile. The rest have no name.
 *
 * They were two tables with room for two names for every bind of
 * every user - 50,176 bytes of pointers, nearly all null. Each user
 * has a list of the binds that have a name, which is as long as there
 * are such binds: none for a keyboard, a couple of dozen for a
 * controller whose profile names everything. */
struct input_bind_label_entry
{
   struct input_bind_label label;
   uint8_t id;
};

typedef struct
{
   struct input_bind_label_entry *list;
   retro_atomic_int_t edits;
   uint8_t count;
   uint8_t room;
} input_bind_label_list_t;

static input_bind_label_list_t input_config_label_lists[MAX_USERS];
static input_bind_label_list_t input_autoconf_label_lists[MAX_USERS];

/* A menu poll invalidates the input caches even when no bind was
 * edited. Only count the rows that supply this guide. Both counters
 * advance, so their unsigned sum advances on a change to either row.
 * This is a redraw hint, not synchronization for accessing the rows. */
unsigned input_config_bind_edits(unsigned user, unsigned pad)
{
   unsigned edits = 0;
   if (user < MAX_USERS)
      edits = (unsigned)retro_atomic_load_relaxed_int(
            &input_config_label_lists[user].edits);
   if (pad < MAX_USERS)
      edits += (unsigned)retro_atomic_load_relaxed_int(
            &input_autoconf_label_lists[pad].edits);
   return edits;
}

/* A row that is its user's own, to be written: the one it has, or a
 * copy of the shared one it had. NULL if there is no memory for one. */
static struct retro_keybind *input_binds_row_own(
      struct retro_keybind **rows, unsigned who)
{
   struct retro_keybind *row = rows[who];
   input_bind_label_list_t *labels = rows == input_config_binds
         ? input_config_label_lists : input_autoconf_label_lists;
   if (     row == input_binds_first_user
         || row == input_binds_other_users
         || row == input_binds_no_profile)
   {
      struct retro_keybind *own =
         (struct retro_keybind*)malloc(INPUT_BINDS_ROW_BYTES);
      if (!own)
         return NULL;
      memcpy(own, row, INPUT_BINDS_ROW_BYTES);
      rows[who] = own;
      row       = own;
   }
   retro_atomic_fetch_add_int(&labels[who].edits, 1);
   return row;
}

/* Where a write that cannot be kept goes: there was no memory for the
 * row, or the user or the bind asked for is not one there is. A whole
 * row, since a caller may ask for a row's first bind and step from it. */
static struct retro_keybind input_binds_write_lost[RARCH_BIND_LIST_END];

/* A copy of the configured binds: see input_driver.h. It is the table
 * over again, for now. */
struct input_config_binds_copy
{
   retro_keybind_set binds[MAX_USERS];
};

struct retro_keybind *input_config_bind_edit(unsigned user, unsigned id)
{
   struct retro_keybind *row;
   input_config_binds_changed();
   if (     user < MAX_USERS && id < RARCH_BIND_LIST_END
         && (row = input_binds_row_own(input_config_binds, user)))
      return &row[id];
   return &input_binds_write_lost[id < RARCH_BIND_LIST_END ? id : 0];
}

struct retro_keybind *input_autoconf_bind_edit(unsigned pad, unsigned id)
{
   struct retro_keybind *row;
   input_config_binds_changed();
   if (     pad < MAX_USERS && id < RARCH_BIND_LIST_END
         && (row = input_binds_row_own(input_autoconf_binds, pad)))
      return &row[id];
   return &input_binds_write_lost[id < RARCH_BIND_LIST_END ? id : 0];
}

input_config_binds_copy_t *input_config_binds_copy_new(void)
{
   input_config_binds_copy_t *copy =
      (input_config_binds_copy_t*)malloc(sizeof(*copy));
   if (copy)
      input_config_binds_copy_take(copy);
   return copy;
}

void input_config_binds_copy_take(input_config_binds_copy_t *copy)
{
   unsigned user;
   for (user = 0; user < MAX_USERS; user++)
      memcpy(copy->binds[user], input_config_binds[user],
            INPUT_BINDS_ROW_BYTES);
}

const struct retro_keybind *input_config_binds_copy_bind(
      const input_config_binds_copy_t *copy, unsigned user, unsigned id)
{
   return &copy->binds[user][id];
}

void input_config_binds_copy_restore(const input_config_binds_copy_t *copy)
{
   unsigned user, i;
   /* The keys that are mapped go by the binds */
   for (user = 0; user < MAX_USERS; user++)
      for (i = 0; i < RARCH_BIND_LIST_END; i++)
         input_keyboard_mapping_bits(0,
               RETRO_KEYBIND_KEY(&input_config_binds[user][i]));
   for (user = 0; user < MAX_USERS; user++)
      for (i = 0; i < RARCH_BIND_LIST_END; i++)
         if (     RETRO_KEYBIND_VALID(&copy->binds[user][i])
               && !(user && i >= RARCH_FIRST_META_KEY))
            input_keyboard_mapping_bits(1,
                  RETRO_KEYBIND_KEY(&copy->binds[user][i]));
   for (user = 0; user < MAX_USERS; user++)
   {
      struct retro_keybind *row;
      /* a user whose binds are what the copy has keeps the row they
       * have, shared or not */
      if (!memcmp(copy->binds[user], input_config_binds[user],
               INPUT_BINDS_ROW_BYTES))
         continue;
      if ((row = input_binds_row_own(input_config_binds, user)))
         memcpy(row, copy->binds[user], INPUT_BINDS_ROW_BYTES);
   }
   input_config_binds_changed();
}

void input_config_binds_copy_free(input_config_binds_copy_t *copy)
{
   free(copy);
}

/* A port's bind as configured. The RetroPad's, the sticks', the
 * lightgun's and the rest that are a port's are the port's own.
 *
 * A hotkey's is another matter: there is one set of hotkeys, the first
 * user's. The configuration has only ever loaded and saved that set,
 * the menu only ever shown it, and the keyboard's events and the
 * menu's keys have gone by it all along. So on the port the hotkeys
 * are read on - whichever that is - a hotkey's bind is the first
 * user's; what read that port's own row instead, when the hotkeys
 * follow player 1 to another port, found a row nothing fills. On any
 * other port a hotkey has no bind of the port's - which is what those
 * rows held - and only its controller's profile can be behind one. */
static unsigned input_hotkey_port_seen;

static const struct retro_keybind input_hotkey_bind_none = {
   AXIS_NONE, NO_BTN,
   RETRO_KEYBIND_ATTR(RETROK_UNKNOWN, NO_BTN, true) };

/* That port's controller may have hotkey buttons of its own (Plays
 * As): the Plays As entry they are in, or -1; set with the port. */
static int input_hotkey_port_own = -1;
static const struct retro_keybind *input_hotkey_bind_own(unsigned i);

#define INPUT_CONFIG_BIND(port, i) \
   (  ((i) < RARCH_FIRST_META_KEY)           ? &input_config_binds[(port)][(i)] \
    : ((port) != input_hotkey_port_seen)     ? &input_hotkey_bind_none \
    : (input_hotkey_port_own < 0)            ? &input_config_binds[0][(i)] \
    :                                          input_hotkey_bind_own(i))
struct retro_keybind *input_autoconf_binds[MAX_USERS] = {
   input_binds_no_profile, input_binds_no_profile, input_binds_no_profile,
   input_binds_no_profile, input_binds_no_profile, input_binds_no_profile,
   input_binds_no_profile, input_binds_no_profile, input_binds_no_profile,
   input_binds_no_profile, input_binds_no_profile, input_binds_no_profile,
   input_binds_no_profile, input_binds_no_profile, input_binds_no_profile,
   input_binds_no_profile
};
retro_atomic_int_t input_binds_generation;
/* The ports whose keys the last poll made current: see
 * input_port_keys_get(). Taken back to none by a change to a bind. */
static unsigned input_keys_ports_at_poll;

/* a bind with no name: both null, as an empty place in the tables was */
static const struct input_bind_label input_bind_label_none = { NULL, NULL };

static const struct input_bind_label *input_bind_label_find(
      const input_bind_label_list_t *l, unsigned id)
{
   unsigned i;
   for (i = 0; i < l->count; i++)
      if (l->list[i].id == id)
         return &l->list[i].label;
   return &input_bind_label_none;
}

/* Each name @got has replaces the bind's, and is the list's from here;
 * a name it has not leaves the bind's as it was. @got is left empty. */
static void input_bind_label_take(input_bind_label_list_t *l,
      unsigned id, struct input_bind_label *got)
{
   unsigned i;
   struct input_bind_label *label = NULL;

   if (!got->joykey && !got->joyaxis)
      return;

   for (i = 0; i < l->count; i++)
      if (l->list[i].id == id)
      {
         label = &l->list[i].label;
         break;
      }

   if (!label)
   {
      if (l->count == l->room)
      {
         unsigned room = l->room ? (unsigned)l->room * 2 : 8;
         struct input_bind_label_entry *list;
         if (room > RARCH_BIND_LIST_END)
            room = RARCH_BIND_LIST_END;
         list = (room > l->room)
            ? (struct input_bind_label_entry*)realloc(l->list,
                  room * sizeof(*list))
            : NULL;
         if (!list)
         {
            /* no room: the names are not kept, and not leaked */
            free(got->joykey);
            free(got->joyaxis);
            got->joykey  = NULL;
            got->joyaxis = NULL;
            return;
         }
         l->list = list;
         l->room = (uint8_t)room;
      }
      l->list[l->count].id            = (uint8_t)id;
      l->list[l->count].label.joykey  = NULL;
      l->list[l->count].label.joyaxis = NULL;
      label = &l->list[l->count++].label;
   }

   if (got->joykey)
   {
      free(label->joykey);
      label->joykey = got->joykey;
   }
   if (got->joyaxis)
   {
      free(label->joyaxis);
      label->joyaxis = got->joyaxis;
   }
   got->joykey  = NULL;
   got->joyaxis = NULL;
   retro_atomic_fetch_add_int(&l->edits, 1);
}

/* One bind's names forgotten: its place in the list goes to the last. */
static void input_bind_label_drop(input_bind_label_list_t *l, unsigned id)
{
   unsigned i;
   for (i = 0; i < l->count; i++)
   {
      if (l->list[i].id != id)
         continue;
      free(l->list[i].label.joykey);
      free(l->list[i].label.joyaxis);
      l->list[i] = l->list[--l->count];
      retro_atomic_fetch_add_int(&l->edits, 1);
      return;
   }
}

static void input_bind_label_list_free(input_bind_label_list_t *l)
{
   unsigned i;
   for (i = 0; i < l->count; i++)
   {
      free(l->list[i].label.joykey);
      free(l->list[i].label.joyaxis);
   }
   free(l->list);
   if (l->count)
      retro_atomic_fetch_add_int(&l->edits, 1);
   l->list  = NULL;
   l->count = 0;
   l->room  = 0;
}

const struct input_bind_label *input_config_bind_names(
      unsigned user, unsigned id)
{
   if (user >= MAX_USERS)
      return &input_bind_label_none;
   return input_bind_label_find(&input_config_label_lists[user], id);
}

const struct input_bind_label *input_autoconf_bind_names(
      unsigned port, unsigned id)
{
   if (port >= MAX_USERS)
      return &input_bind_label_none;
   return input_bind_label_find(&input_autoconf_label_lists[port], id);
}

const char *input_autoconf_physical_label(unsigned port,
      const struct retro_keybind *bind)
{
   const input_bind_label_list_t *labels;
   unsigned i;
   if (port >= MAX_USERS || (bind->joykey == NO_BTN && bind->joyaxis == AXIS_NONE))
      return NULL;

   /* Only named binds can answer. A profile may use the same physical
    * control for several actions and give it a name on just one. */
   labels = &input_autoconf_label_lists[port];
   for (i = 0; i < labels->count; i++)
   {
      const struct input_bind_label_entry *entry = &labels->list[i];
      const struct retro_keybind *profile = input_autoconf_bind(port, entry->id);
      if (bind->joykey != NO_BTN)
      {
         if (bind->joykey == profile->joykey && !string_is_empty(entry->label.joykey))
            return entry->label.joykey;
      }
      else if (bind->joyaxis == profile->joyaxis && !string_is_empty(entry->label.joyaxis))
         return entry->label.joyaxis;
   }
   return NULL;
}

void input_config_bind_names_take(unsigned user, unsigned id,
      struct input_bind_label *got)
{
   if (user < MAX_USERS && id < RARCH_BIND_LIST_END)
      input_bind_label_take(&input_config_label_lists[user], id, got);
   else
   {
      free(got->joykey);
      free(got->joyaxis);
      got->joykey  = NULL;
      got->joyaxis = NULL;
   }
}

void input_autoconf_bind_names_take(unsigned port, unsigned id,
      struct input_bind_label *got)
{
   if (port < MAX_USERS && id < RARCH_BIND_LIST_END)
      input_bind_label_take(&input_autoconf_label_lists[port], id, got);
   else
   {
      free(got->joykey);
      free(got->joyaxis);
      got->joykey  = NULL;
      got->joyaxis = NULL;
   }
}

void input_config_bind_names_drop(unsigned user, unsigned id)
{
   if (user < MAX_USERS)
      input_bind_label_drop(&input_config_label_lists[user], id);
}

void input_autoconf_bind_names_free(unsigned port)
{
   if (port < MAX_USERS)
      input_bind_label_list_free(&input_autoconf_label_lists[port]);
}

static void *input_null_init(const char *joypad_driver) { return (void*)-1; }
static void input_null_poll(void *data) { }
static int16_t input_null_input_state(
      void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *retro_keybinds,
      unsigned port, unsigned device, unsigned index, unsigned id) { return 0; }
static void input_null_free(void *data) { }
static bool input_null_set_sensor_state(void *data, unsigned port,
         enum retro_sensor_action action, unsigned rate) { return false; }
static float input_null_get_sensor_input(void *data, unsigned port, unsigned id) { return 0.0; }
static uint64_t input_null_get_capabilities(void *data) { return 0; }
static void input_null_grab_mouse(void *data, bool state) { }
static bool input_null_grab_stdin(void *data) { return false; }
/* No keyboard: no key is down. With this the frontend knows that every
 * frame instead of asking for each bind. */
static void input_null_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down) { }

static input_driver_t input_null = {
   input_null_init,
   input_null_poll,
   input_null_input_state,
   input_null_free,
   input_null_set_sensor_state,
   input_null_get_sensor_input,
   input_null_get_capabilities,
   "null",
   input_null_grab_mouse,
   input_null_grab_stdin,
   NULL, /* keypress_vibrate */
   NULL, /* survives_video */
   input_null_keys_down
};

static input_device_driver_t null_joypad = {
   NULL, /* init */
   NULL, /* query_pad */
   NULL, /* destroy */
   NULL, /* button */
   NULL, /* state */
   NULL, /* get_buttons */
   NULL, /* axis */
   NULL, /* poll */
   NULL, /* rumble */
   NULL, /* rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   NULL, /* name */
   "null",
};


/* Stands in for the joypad drivers on the read paths while background
 * controller input is off and the window is unfocused (see
 * input_driver_joypad_for_read()). Every read is idle and nothing
 * reaches the real driver. Every read entry is filled, because readers
 * call button/axis/state without checking for NULL. */
static bool idle_joypad_query(unsigned pad) { return false; }
static int32_t idle_joypad_button(unsigned port, uint16_t joykey) { return 0; }
static int16_t idle_joypad_state(rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys, const uint32_t *joyaxes,
      unsigned port) { return 0; }
static void idle_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   BIT256_CLEAR_ALL_PTR(state);
}
static int16_t idle_joypad_axis(unsigned port, uint32_t joyaxis) { return 0; }
static void idle_joypad_poll(void) { }
static bool idle_joypad_rumble(unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength) { return false; }
static bool idle_joypad_rumble_gain(unsigned pad, unsigned gain) { return false; }
static bool idle_joypad_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate) { return false; }
static bool idle_joypad_get_sensor_input(unsigned port,
      unsigned id, float *value) { return false; }
static const char *idle_joypad_name(unsigned pad) { return NULL; }

static const input_device_driver_t idle_joypad = {
   NULL, /* init */
   idle_joypad_query,
   NULL, /* destroy */
   idle_joypad_button,
   idle_joypad_state,
   idle_joypad_get_buttons,
   idle_joypad_axis,
   idle_joypad_poll,
   idle_joypad_rumble,
   idle_joypad_rumble_gain,
   idle_joypad_set_sensor_state,
   idle_joypad_get_sensor_input,
   idle_joypad_name,
   "idle",
};

/* input_driver_state_t::frame_valid keeps a bit per port in 16-bit
 * words. */
typedef char input_frame_valid_fits_ports[(MAX_USERS <= 16) ? 1 : -1];

static const input_device_driver_t *input_joypad_for_read_(
      input_driver_state_t *st, const input_device_driver_t *drv);

#define INPUT_JOYPAD_FOR_READ(st, drv) input_joypad_for_read_((st), (drv))

#ifdef HAVE_HID
static void input_beside_stop(void);
#endif

#ifdef HAVE_HID
static bool null_hid_joypad_query(void *data, unsigned pad) {
   return pad < MAX_USERS; }
static const char *null_hid_joypad_name(
      void *data, unsigned pad) { return NULL; }
static void null_hid_joypad_get_buttons(void *data,
      unsigned port, input_bits_t *state) { BIT256_CLEAR_ALL_PTR(state); }
static int16_t null_hid_joypad_button(
      void *data, unsigned port, uint16_t joykey) { return 0; }
static bool null_hid_joypad_rumble(void *data, unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength) { return false; }
static int16_t null_hid_joypad_axis(
      void *data, unsigned port, uint32_t joyaxis) { return 0; }
static void *null_hid_init(void) { return (void*)-1; }
static void null_hid_free(const void *data) { }
static void null_hid_poll(void *data) { }
static int16_t null_hid_joypad_state(
      void *data,
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys, const uint32_t *joyaxes,
      unsigned port) { return 0; }

static hid_driver_t null_hid = {
   null_hid_init,               /* init */
   null_hid_joypad_query,       /* joypad_query */
   null_hid_free,               /* free */
   null_hid_joypad_button,      /* button */
   null_hid_joypad_state,       /* state */
   null_hid_joypad_get_buttons, /* get_buttons */
   null_hid_joypad_axis,        /* axis */
   null_hid_poll,               /* poll */
   null_hid_joypad_rumble,      /* rumble */
   null_hid_joypad_name,        /* joypad_name */
   "null",
};
#endif

input_device_driver_t *joypad_drivers[] = {
#ifdef HAVE_XINPUT
   &xinput_joypad,
#endif
#ifdef GEKKO
   &gx_joypad,
#endif
#ifdef WIIU
   &wiiu_joypad,
#endif
#ifdef _XBOX1
   &xdk_joypad,
#endif
#if defined(ORBIS)
   &ps4_joypad,
#endif
#if defined(__PSL1GHT__) || defined(__PS3__)
   &ps3_joypad,
#endif
#if defined(PSP) || defined(VITA)
   &psp_joypad,
#endif
#if defined(PS2)
   &ps2_joypad,
#endif
#ifdef _3DS
   &ctr_joypad,
#endif
#ifdef SWITCH
   &switch_joypad,
#endif
#ifdef HAVE_DINPUT
   &dinput_joypad,
#endif
#ifdef HAVE_WINMM_JOYPAD
   &winmm_joypad,
#endif
#ifdef HAVE_UDEV
   &udev_joypad,
#endif
#if defined(__linux) && !defined(ANDROID)
   &linuxraw_joypad,
#endif
#ifdef HAVE_PARPORT
   &parport_joypad,
#endif
#ifdef ANDROID
   &android_joypad,
#endif
#if defined(HAVE_SDL3)
   &sdl3_joypad,
#elif defined(HAVE_SDL2)
   &sdl2_joypad,
#elif defined(HAVE_SDL)
   &sdl1_joypad,
#endif
#if defined(DINGUX) && defined(HAVE_SDL_DINGUX)
   &sdl_dingux_joypad,
#endif
#ifdef __QNX__
   &qnx_joypad,
#endif
#ifdef HAVE_MFI
   &mfi_joypad,
#endif
#ifdef DJGPP
   &dos_joypad,
#endif
/* Selecting the HID gamepad driver disables the Wii U gamepad. So while
 * we want the HID code to be compiled & linked, we don't want the driver
 * to be selectable in the UI. */
#if defined(HAVE_HID) && !defined(WIIU)
   &hid_joypad,
#endif
#ifdef __EMSCRIPTEN__
   &rwebpad_joypad,
#endif
#if defined(_WIN32) && !defined(_XBOX) && _WIN32_WINNT >= 0x0501 && !defined(__WINRT__)
#ifdef HAVE_WINRAWINPUT
   &winraw_joypad,
#endif
#endif
#ifdef HAVE_TEST_DRIVERS
   &test_joypad,
#endif
   &null_joypad,
   NULL,
};

input_driver_t *input_drivers[] = {
#ifdef ORBIS
   &input_ps4,
#endif
#if defined(__PSL1GHT__) || defined(__PS3__)
   &input_ps3,
#endif
#if defined(SN_TARGET_PSP2) || defined(PSP) || defined(VITA)
   &input_psp,
#endif
#if defined(PS2)
   &input_ps2,
#endif
#if defined(_3DS)
   &input_ctr,
#endif
#if defined(SWITCH)
   &input_switch,
#endif
#ifdef HAVE_X11
   &input_x,
#endif
#ifdef HAVE_WAYLAND
   &input_wayland,
#endif
#ifdef __WINRT__
   &input_uwp,
#endif
#ifdef XENON
   &input_xenon360,
#endif
#if defined(_WIN32) && !defined(_XBOX) && _WIN32_WINNT >= 0x0501 && !defined(__WINRT__)
#ifdef HAVE_WINRAWINPUT
   /* winraw only available since XP */
   &input_winraw,
#endif
#endif
#if defined(HAVE_XINPUT2) || defined(HAVE_XINPUT_XBOX1) || defined(__WINRT__)
   &input_xinput,
#endif
#ifdef HAVE_DINPUT
   &input_dinput,
#endif
#ifdef HAVE_WIN32INPUT
   &input_win32,
#endif
#if defined(HAVE_SDL2) && !defined(HAVE_COCOA)
   &input_sdl2,
#elif defined(HAVE_SDL) && !defined(HAVE_COCOA)
   &input_sdl1,
#endif
#if defined(HAVE_SDL3) && !defined(HAVE_COCOA)
   &input_sdl3,
#endif
#if defined(DINGUX) && defined(HAVE_SDL_DINGUX)
   &input_sdl_dingux,
#endif
#ifdef GEKKO
   &input_gx,
#endif
#ifdef WIIU
   &input_wiiu,
#endif
#ifdef ANDROID
   &input_android,
#endif
#ifdef HAVE_UDEV
   &input_udev,
#endif
#if defined(__linux__) && !defined(ANDROID)
   &input_linuxraw,
#endif
#if defined(HAVE_COCOA) || defined(HAVE_COCOATOUCH)
   &input_cocoa,
#endif
#ifdef __QNX__
   &input_qnx,
#endif
#ifdef __EMSCRIPTEN__
   &input_rwebinput,
#endif
#ifdef DJGPP
   &input_dos,
#endif
#ifdef HAVE_TEST_DRIVERS
   &input_test,
#endif
   &input_null,
   NULL,
};

#ifdef HAVE_HID
hid_driver_t *hid_drivers[] = {
#if defined(HAVE_BTSTACK)
   &btstack_hid,
#endif
#if defined(__APPLE__) && defined(HAVE_IOHIDMANAGER)
   &iohidmanager_hid,
#endif
#ifdef HAVE_HIDRAW
   &hidraw_hid,
#endif
#if defined(HAVE_WINUSB) && defined(HAVE_THREADS)
   &winusb_hid,
#endif
#if defined(HAVE_LIBUSB) && defined(HAVE_THREADS)
   &libusb_hid,
#endif
#ifdef HAVE_WIIUSB_HID
   &wiiusb_hid,
#endif
#ifdef HAVE_GEKKO_HID
   &gekko_hid,
#endif
#if defined(WIIU)
   &wiiu_hid,
#endif
   &null_hid,
   NULL,
};
#endif

#ifdef HAVE_REMOTE_RETROPAD
#include "remote_retropad_sender.h"

static struct remote_pad_sender remote_pad;
static struct remote_pad_link remote_pad_status;
#ifdef HAVE_OVERLAY
#include "remote_retropad_hold.h"
#ifdef HAVE_GFX_WIDGETS
#include "remote_retropad_bar.h"
#include "../gfx/gfx_widgets.h"
#include "../menu/menu_cbs.h"
static struct remote_bar remote_toolbar;

uint8_t input_remote_pad_bar(void)
{
   unsigned focus = remote_toolbar.navigating ? remote_toolbar.focus : remote_toolbar.pressed;
   unsigned status = remote_pad_status.connected ? REMOTE_BAR_CONNECTED :
         remote_pad_status.last ? REMOTE_BAR_LOST : REMOTE_BAR_WAITING;
   return status | (remote_toolbar.until ?
         REMOTE_BAR_OPEN | (focus << REMOTE_BAR_FOCUS_SHIFT) : 0);
}
#endif
static struct remote_pad_hold remote_pad_exit;
static const char *remote_pad_auto_path = OVERLAY_V2_BUILTIN_PATH;
/* Only a validated built-in ID may be advertised, never a user's path. */
static const struct overlay_builtin_pad *remote_pad_assignment;
#endif
static struct remote_pad_link remote_pad_search = { -1 };
static struct sockaddr_in remote_pad_resume;
static unsigned remote_pad_found_count;
static struct
{
   char address[32];
   unsigned player;
   char name[REMOTE_PAD_NAME_SIZE];
} remote_pad_results[32];
static bool remote_pad_active;
static bool remote_pad_entering;

bool input_remote_pad_active(void)
{
   return remote_pad_active;
}
#endif

static input_driver_state_t input_driver_st; /* double alignment */

/* --- The snapshot bridge ------------------------------------------------
 *
 * Everything that reads a controller - a core's state query, the
 * hotkeys, the menu - calls into the joypad driver for it: a button
 * here, an axis there, at whatever moment in the frame the reader
 * gets to it. A driver whose state is filled in by a thread of its
 * own can change between two of those calls, so a reader can see half
 * of one report and half of the next, and no reader can be moved off
 * the frame's thread while it has to call the driver.
 *
 * The bridge puts a snapshot between the two. The first read of a pad
 * after a poll copies the pad out of the driver in one go: its buttons,
 * and the axes and hats readers have asked for before. Every read
 * after that, until the next poll, is served from the copy. A control
 * nobody has asked for yet is fetched from the driver the first time
 * and is part of the next copy; one that was not read out of a copy is
 * left out of the next. So what is copied follows what the binds use,
 * without anyone having to say when binds change.
 *
 * It is a joypad driver as far as readers can tell: the real driver's
 * table with button, axis, state and get_buttons replaced. state() is
 * the loop every driver has, run against the copy. Rumble, sensors,
 * names and the poll itself still go to the real driver.
 *
 * A driver whose state changes only in its own poll lends it instead:
 * its view() hands the bridge the pad's state where the driver keeps
 * it, and the readers read that, with nothing copied. The rest are
 * copied.
 *
 * This is the legacy bridge of the input plan (WP-03, WP-05). A driver
 * is switched over when it has been checked - that its get_buttons
 * says what its button() says, and its state() is the common loop -
 * and the rest read their drivers as before. */
#define INPUT_SNAPSHOT_AXES INPUT_PAD_VIEW_AXES
#define INPUT_SNAPSHOT_HATS INPUT_PAD_VIEW_HATS

typedef struct
{
   input_pad_view_t copy;
   uint16_t     axes_known; /* axes in the copy */
   uint16_t     axes_used;  /* axes read since the copy was taken */
   uint8_t      hats_known;
   uint8_t      hats_used;
} input_pad_snapshot_t;

typedef struct
{
   const input_device_driver_t *real;
   input_device_driver_t        adapter;
   input_pad_snapshot_t         pads[MAX_USERS];
   /* this poll's state of each pad read: the driver's own, lent, or
    * the copy */
   const input_pad_view_t      *view[MAX_USERS];
} input_snapshot_bridge_t;

static input_snapshot_bridge_t input_snapshot_bridge;
static bool                    input_snapshot_forced;

void input_driver_set_snapshot_bridge(bool on)
{
   /* which drivers are read through the bridge is decided again:
    * input_snapshot_for() takes a driver it already stands in for as
    * decided */
   if (input_snapshot_forced != on)
   {
      input_snapshot_bridge.real = NULL;
   }
   input_snapshot_forced = on;
}

/* Drivers checked for the bridge: that get_buttons() says what
 * button() says for every plain button, that hats and axes answer
 * through button() and axis() alone, and that state() is the common
 * loop over the binds.
 *
 * - xinput (xinput_hybrid_joypad.c, the Windows driver with XInput and
 *   DirectInput pads, and xinput_joypad.c, the XInput-only one: UWP,
 *   Xbox, builds without DirectInput), dinput (dinput_joypad.c,
 *   DirectInput only) and winmm (winmm_joypad.c). Each makes every pad
 *   a view of what its poll read, an XInput pad's d-pad its hat 0, and
 *   lends it.
 *
 * - winraw_joypad (winraw_joypad.c, Windows RawInput). Its state()
 *   compares an axis against the threshold as 32-bit integers, which
 *   agrees with the common loop at every threshold.
 *
 * - udev (udev_joypad.c) and linuxraw (linuxraw_joypad.c), Linux. Both
 *   keep each pad as a view their events fill in the poll, and lend
 *   it. Their pads can have more axes than a view holds; those past the
 *   sixteenth are read from the driver.
 *
 * - sdl2, sdl3 and sdl (SDL 1.2). get_buttons() walks the pad's buttons
 *   through the call button() makes, so SDL is asked once a poll. SDL
 *   1.2 keeps the state, so its pads are copied: a view would ask it
 *   for every pad open, read or not.
 *
 * - android, parport and sdl_dingux keep each pad as a view filled in
 *   their polls (android's in its input driver's events, a pad's row of
 *   keys the bytes of its buttons) and lend it, through
 *   input_pad_view.h as the consoles below do; android's one hat is
 *   the view's.
 *
 * - rwebpad (the web) makes each live pad a view of the gamepad event
 *   its poll read, on the browser's thread, and lends it; axes past the
 *   sixteenth are read from the event.
 *
 * - The consoles: gx (gekko_joypad.c and gx_joypad_libogc.c), ps2, ps3,
 *   ps4, psp and vita (psp_joypad.c), switch, ctr, qnx, xdk, wiiu, mfi
 *   (Apple's GameController pads) and dos, which reads no pad yet. Each
 *   keeps its pads as views filled in its poll (qnx's in its input
 *   driver's events) and answers its reads from them through
 *   input_pad_view.h, so the bridge reads the driver's own state and
 *   copies nothing. Of wiiu's, the GamePad's and the Wiimotes' are
 *   lent; USB HID's pads are copied.
 *
 * - hid, whichever HID driver is behind it: button(), axis() and
 *   get_buttons() answer the pad's handler's state, or for a pad no
 *   handler reads the driver's own. hidraw, WinUSB and IOHIDManager
 *   take packets in the poll or between frames and lend that state;
 *   libusb, BTstack and the Wii's and Wii U's take them on threads of
 *   their own, so their pads are copied once a poll.
 *
 * samples/input/joypad_bridge_checked holds every driver named here to
 * that, the consoles' built on the host against their platforms'
 * headers: for random pads, binds and thresholds, what the bridge would
 * make of the driver's answers is what the driver's own state() says.
 *
 * Asked several times a frame, so the answer is kept with the driver
 * it was for. */
static bool input_snapshot_driver_checked(const input_device_driver_t *drv)
{
   static const input_device_driver_t *asked;
   static bool                         answer;

   if (drv != asked)
   {
      asked  = drv;
      answer = drv->ident
         && (   string_is_equal(drv->ident, "xinput")
             || string_is_equal(drv->ident, "winraw_joypad")
             || string_is_equal(drv->ident, "udev")
             || string_is_equal(drv->ident, "dinput")
             || string_is_equal(drv->ident, "linuxraw")
             || string_is_equal(drv->ident, "sdl2")
             || string_is_equal(drv->ident, "sdl3")
             || string_is_equal(drv->ident, "android")
             || string_is_equal(drv->ident, "winmm")
             || string_is_equal(drv->ident, "parport")
             || string_is_equal(drv->ident, "sdl")
             || string_is_equal(drv->ident, "sdl_dingux")
             || string_is_equal(drv->ident, "rwebpad")
             || string_is_equal(drv->ident, "gx")
             || string_is_equal(drv->ident, "ps2")
             || string_is_equal(drv->ident, "ps3")
             || string_is_equal(drv->ident, "ps4")
             || string_is_equal(drv->ident, "psp")
             || string_is_equal(drv->ident, "vita")
             || string_is_equal(drv->ident, "switch")
             || string_is_equal(drv->ident, "ctr")
             || string_is_equal(drv->ident, "qnx")
             || string_is_equal(drv->ident, "xdk")
             || string_is_equal(drv->ident, "wiiu")
             || string_is_equal(drv->ident, "mfi")
             || string_is_equal(drv->ident, "dos")
             || string_is_equal(drv->ident, "hid"));
      if (answer && drv->get_buttons && drv->button && drv->axis)
         RARCH_LOG("[Input] Controllers of the \"%s\" driver are read"
               " through a snapshot taken once a poll.\n", drv->ident);
   }
   return answer;
}

static void input_snapshot_fetch_axis(const input_device_driver_t *real,
      input_pad_view_t *snap, unsigned pad, unsigned i)
{
   /* a driver gives each direction on its own; one of the two is 0 */
   snap->axes[i] = (int16_t)(real->axis(pad, AXIS_POS(i))
                           + real->axis(pad, AXIS_NEG(i)));
}

static void input_snapshot_fetch_hat(const input_device_driver_t *real,
      input_pad_view_t *snap, unsigned pad, unsigned h)
{
   uint16_t bits = 0;
   if (real->button(pad, (uint16_t)HAT_MAP(h, HAT_UP_MASK)))
      bits |= 1;
   if (real->button(pad, (uint16_t)HAT_MAP(h, HAT_DOWN_MASK)))
      bits |= 2;
   if (real->button(pad, (uint16_t)HAT_MAP(h, HAT_LEFT_MASK)))
      bits |= 4;
   if (real->button(pad, (uint16_t)HAT_MAP(h, HAT_RIGHT_MASK)))
      bits |= 8;
   snap->hats = (uint16_t)((snap->hats & ~(0xf << (h * 4))) | (bits << (h * 4)));
}

/* The pad's copy for this frame, taken now if this is the first read
 * since the poll. */
INPUT_NOINLINE static void input_snapshot_pad_take(unsigned pad)
{
   unsigned m;
   input_snapshot_bridge_t *bridge = &input_snapshot_bridge;
   input_pad_snapshot_t *snap      = &bridge->pads[pad];
   const input_pad_view_t *lent    = bridge->real->view
      ? bridge->real->view(pad) : NULL;

   input_driver_st.frame_valid.snapshot |= (1 << pad);
   if (lent)
   {
      bridge->view[pad] = lent;
      return;
   }
   bridge->view[pad] = &snap->copy;

   /* Copy what was read out of the last copy, and no more: a
    * control that has stopped being read - the bind screen scans
    * every axis, a remap drops a stick - leaves the copy a frame
    * later, and one that is read again comes back the same way. */
   snap->axes_known = snap->axes_used;
   snap->hats_known = snap->hats_used;
   snap->axes_used  = 0;
   snap->hats_used  = 0;

   bridge->real->get_buttons(pad, &snap->copy.buttons);
   /* the controls in the copy, and no walk over the rest */
   for (m = snap->axes_known; m; m &= m - 1)
      input_snapshot_fetch_axis(bridge->real, &snap->copy, pad,
            (unsigned)compat_ctz(m));
   for (m = snap->hats_known; m; m &= m - 1)
      input_snapshot_fetch_hat(bridge->real, &snap->copy, pad,
            (unsigned)compat_ctz(m));
}

/* A pad's state for this poll, taken if this is the poll's first look
 * at it. Whether it is, is one test, here where it is asked - it is
 * asked for every axis and hat read. */
static INLINE const input_pad_view_t *input_snapshot_view(unsigned pad)
{
   if (!(input_driver_st.frame_valid.snapshot & (1 << pad)))
      input_snapshot_pad_take(pad);
   return input_snapshot_bridge.view[pad];
}

static int32_t input_snapshot_button(unsigned pad, uint16_t joykey)
{
   const input_device_driver_t *real = input_snapshot_bridge.real;
   const input_pad_view_t *view;
   input_pad_snapshot_t *snap;
   uint16_t dir                      = GET_HAT_DIR(joykey);

   if (pad >= MAX_USERS)
      return real->button(pad, joykey);

   if (dir)
   {
      unsigned h   = GET_HAT(joykey);
      unsigned bit;

      switch (dir)
      {
         case HAT_UP_MASK:    bit = 0; break;
         case HAT_DOWN_MASK:  bit = 1; break;
         case HAT_LEFT_MASK:  bit = 2; break;
         case HAT_RIGHT_MASK: bit = 3; break;
         default:
            return real->button(pad, joykey);
      }
      if (h >= INPUT_SNAPSHOT_HATS)
         return real->button(pad, joykey);

      view = input_snapshot_view(pad);
      snap = &input_snapshot_bridge.pads[pad];
      /* a copy holds the hats read before; a lent view, all of them */
      if (view == &snap->copy)
      {
         if (!(snap->hats_known & (1 << h)))
         {
            input_snapshot_fetch_hat(real, &snap->copy, pad, h);
            snap->hats_known |= (1 << h);
         }
         snap->hats_used |= (1 << h);
      }
      return (view->hats >> (h * 4 + bit)) & 1;
   }

   if (joykey >= 256)
      return real->button(pad, joykey);

   return BIT256_GET(input_snapshot_view(pad)->buttons, joykey) ? 1 : 0;
}

static int16_t input_snapshot_axis(unsigned pad, uint32_t joyaxis)
{
   const input_device_driver_t *real = input_snapshot_bridge.real;
   const input_pad_view_t *view;
   input_pad_snapshot_t *snap;
   bool     negative                 = AXIS_NEG_GET(joyaxis) < INPUT_SNAPSHOT_AXES;
   unsigned i                        = negative
      ? AXIS_NEG_GET(joyaxis) : AXIS_POS_GET(joyaxis);
   int16_t  value;

   if (pad >= MAX_USERS || i >= INPUT_SNAPSHOT_AXES)
      return real->axis(pad, joyaxis);

   view = input_snapshot_view(pad);
   snap = &input_snapshot_bridge.pads[pad];
   if (view == &snap->copy)
   {
      if (!(snap->axes_known & (1 << i)))
      {
         input_snapshot_fetch_axis(real, &snap->copy, pad, i);
         snap->axes_known |= (1 << i);
      }
      snap->axes_used |= (1 << i);
   }
   value = view->axes[i];
   if (negative)
      return (value < 0) ? value : 0;
   return (value > 0) ? value : 0;
}

/* Whether @joyaxis, bound to a trigger of controller @pad, is known to
 * rest at the far end from its bind. */
static bool input_trigger_rests_far(unsigned pad, uint32_t joyaxis)
{
   unsigned a = (AXIS_NEG_GET(joyaxis) < 16)
      ? AXIS_NEG_GET(joyaxis) : AXIS_POS_GET(joyaxis);
   return pad < MAX_USERS && a < 16
      && (input_driver_st.trigger_rest[pad] & (1 << a)) != 0;
}

/* The pull of such a trigger, 0 to 0x7fff, counted from its rest. */
static int16_t input_trigger_pull(const input_device_driver_t *drv,
      unsigned pad, uint32_t joyaxis)
{
   bool negative = AXIS_NEG_GET(joyaxis) < 16;
   unsigned a    = negative ? AXIS_NEG_GET(joyaxis) : AXIS_POS_GET(joyaxis);
   int raw       = drv->axis(pad, AXIS_POS(a)) + drv->axis(pad, AXIS_NEG(a));
   if (negative)
      raw        = -raw;
   raw           = (raw + 0x7fff) / 2;
   return (int16_t)((raw < 0) ? 0 : (raw > 0x7fff) ? 0x7fff : raw);
}

/* Whether anything of the port's is bound to a pad's axis: see below,
 * with the port's resolved set. */
struct input_port_pads;
static bool input_trigger_other_bound(const struct input_port_pads *pads,
      const uint32_t *joyaxes, uint32_t other);

/* Learns it: the axis is at the far end, and its other direction is
 * bound to nothing (a combined axis has a trigger on each). */
static void input_trigger_learn(const input_device_driver_t *drv,
      const struct input_port_pads *pads,
      const uint32_t *joyaxes, unsigned pad, uint32_t joyaxis)
{
   input_driver_state_t *input_st = &input_driver_st;
   bool negative = AXIS_NEG_GET(joyaxis) < 16;
   unsigned a    = negative ? AXIS_NEG_GET(joyaxis) : AXIS_POS_GET(joyaxis);
   uint32_t other  = negative ? AXIS_POS(a) : AXIS_NEG(a);
   int there;

   if (a >= 16 || ((input_st->trigger_rest[pad]
               | input_st->trigger_two_way[pad]) & (1 << a)))
      return;
   there = drv->axis(pad, other);
   if (there > -0x7000 && there < 0x7000)
      return;
   /* anything of the port's bound to the other direction: all of its
    * binds where this is the port's own set, the sixteen it was handed
    * where it is not */
   if (input_trigger_other_bound(pads, joyaxes, other))
   {
      input_st->trigger_two_way[pad] |= (1 << a);
      return;
   }
   input_st->trigger_rest[pad] |= (1 << a);
}

/* Whether a pad is behind a bind
 * -----------------------------
 * A bind has a pad behind it if it names a button or an axis itself,
 * or if a controller's autoconfig profile gives it one. Most binds
 * have neither, and a read of one that has not has nothing to ask a
 * pad driver: it is answered from the keys and the mouse, which are in
 * hand. It is asked in two steps.
 *
 * Any controller's profile (input_autoconf_any_pad, and has_pad and
 * pad_any16 in a port's keys): one test, and right whichever
 * controller a read goes by. With no controller plugged in it says no
 * for every bind and that is the end of it.
 *
 * The port's own controller's - the one its Device Index names
 * (input_port_pads_t below): asked only of a bind the first step has.
 * With a controller plugged in the first step alone put a pad behind
 * the binds of every port, and each of them was walked for it again,
 * every frame; this keeps that to the port the controller is on. Which
 * controller a read goes by is the caller's to say, so it is only for
 * a read by the port's own (INPUT_PORT_PADS_ARE_FOR()); any other is
 * answered by the first step.
 *
 * Both are made again when the binds change. */

/* By bind: some controller's autoconfig profile gives it a button or an
 * axis. */
static uint32_t input_autoconf_any_pad[(RARCH_BIND_LIST_END + 31) / 32];
static unsigned input_autoconf_any_pad_gen;

INPUT_NOINLINE static void input_autoconf_any_pad_refresh(unsigned gen)
{
   unsigned pad, i;
   memset(input_autoconf_any_pad, 0, sizeof(input_autoconf_any_pad));
   for (pad = 0; pad < MAX_USERS; pad++)
   {
      const struct retro_keybind *binds = input_autoconf_binds[pad];
      for (i = 0; i < RARCH_BIND_LIST_END; i++)
         if (binds[i].joykey != NO_BTN || binds[i].joyaxis != AXIS_NONE)
            input_autoconf_any_pad[i >> 5] |= (1u << (i & 31));
   }
   input_autoconf_any_pad_gen = gen;
}

/* By port: the binds its own bind, or its own controller's profile,
 * puts a pad behind. */
typedef struct input_port_pads
{
   uint32_t has_pad[(RARCH_BIND_LIST_END + 31) / 32];
   unsigned gen;      /* the change count + 1 it was made at */
   /* the profile of the controller it was made for: a read says which
    * controller it goes by with the same pointer, so "is this read by
    * the port's own controller" is one compare */
   const struct retro_keybind *autob;
   /* ... and of those, the ones that are usable: a hotkey, a turbo or
    * a lightgun bind is read only where its bit is set here */
   uint32_t pad_ok[(RARCH_BIND_LIST_END + 31) / 32];
   /* Every bind, resolved: the button and the axis behind it - the
    * port's own bind where it names one, the controller's profile's
    * where it does not. That choice was made at every read, from the
    * two tables; it is made here, when a bind changes, and a read
    * looks at neither table. Written only where has_pad has the bit,
    * and to be read only there. */
   uint32_t axis[RARCH_BIND_LIST_END];
   uint16_t key[RARCH_BIND_LIST_END];
} input_port_pads_t;

/* For learning a trigger's rest: is a pad's axis @other behind any
 * bind? Every bind of the port's where @pads is its own set; the
 * RetroPad's sixteen in @joyaxes where the read is another
 * controller's and there is no set. */
static bool input_trigger_other_bound(const struct input_port_pads *pads,
      const uint32_t *joyaxes, uint32_t other)
{
   unsigned i;
   if (pads)
   {
      unsigned w;
      for (w = 0; w < (RARCH_BIND_LIST_END + 31) / 32; w++)
      {
         uint32_t m = pads->has_pad[w];
         for (; m; m &= m - 1)
            if (pads->axis[(w << 5) + (unsigned)compat_ctz(m)] == other)
               return true;
      }
      return false;
   }
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
      if (joyaxes[i] == other)
         return true;
   return false;
}

static input_port_pads_t input_port_pads[MAX_USERS];

#define INPUT_PORT_PADS_ARE_FOR(pads, info) \
   ((info) && (info)->auto_binds == (pads)->autob)

/* Made again: off the path of a read, which only looks at the count. */
INPUT_NOINLINE static void input_port_pads_make(unsigned port, unsigned gen)
{
   unsigned i;
   input_port_pads_t *pads           = &input_port_pads[port];
   const struct retro_keybind *autob;
   unsigned joy_idx = config_get_ptr()->uints.input_joypad_index[port];

   if (joy_idx >= MAX_USERS)
      joy_idx = 0;
   autob = input_autoconf_binds[joy_idx];

   memset(pads->has_pad, 0, sizeof(pads->has_pad));
   memset(pads->pad_ok,  0, sizeof(pads->pad_ok));
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      uint16_t key  = (INPUT_CONFIG_BIND(port, i)->joykey  != NO_BTN)
         ? INPUT_CONFIG_BIND(port, i)->joykey  : autob[i].joykey;
      uint32_t axis = (INPUT_CONFIG_BIND(port, i)->joyaxis != AXIS_NONE)
         ? INPUT_CONFIG_BIND(port, i)->joyaxis : autob[i].joyaxis;
      /* nothing behind it - most binds: its place is not written, and
       * not read either, its bit being clear. The RetroPad's sixteen
       * are written whatever is behind them: they are handed to the
       * joypad driver's state call as they stand. */
      if (key == NO_BTN && axis == AXIS_NONE && i >= RARCH_FIRST_CUSTOM_BIND)
         continue;
      pads->key[i]  = key;
      pads->axis[i] = axis;
      if (key == NO_BTN && axis == AXIS_NONE)
         continue;
      pads->has_pad[i >> 5] |= (1u << (i & 31));
      if (RETRO_KEYBIND_VALID(INPUT_CONFIG_BIND(port, i)))
         pads->pad_ok[i >> 5] |= (1u << (i & 31));
   }
   pads->autob = autob;
   pads->gen   = gen;
   /* the masks worked out from what it held before */
   input_driver_st.frame_valid.pad_state &= ~(1 << port);
}

/* A port's resolved pads, current.
 *
 * Each read loaded the binds' change count and compared it with the
 * one the pads were made at. A change to a bind now says so itself, to
 * every port's (input_binds_kept_invalidate() noughts the count they
 * were made at), so a read looks at the one field, in the structure it
 * is about to hand out, and makes the pads again where it is nought. */
INPUT_NOINLINE static void input_port_pads_remake(unsigned port)
{
   unsigned gen = input_config_binds_generation() + 1;
   input_port_pads_make(port, gen);
   /* a bind changed while that was done, from another thread: not
    * current after all, and the next read makes it again */
   if (input_config_binds_generation() + 1 != gen)
      input_port_pads[port].gen = 0;
}

static INLINE const input_port_pads_t *input_port_pads_get(unsigned port)
{
   if (!input_port_pads[port].gen)
      input_port_pads_remake(port);
   return &input_port_pads[port];
}

/* A port's pads for a read by @joypad_info; NULL where the read is by
 * another controller than the port's own.
 *
 * The port's own is the one its Device Index names. Where that has
 * changed since the pads were made - it is a setting, and a change to
 * it is not always counted with the binds - they are made again for it
 * here, on the way to saying no, so that nothing has to remember to
 * say the index changed and a read by the port's own controller costs
 * one compare. */
INPUT_NOINLINE static const input_port_pads_t *input_port_pads_for_other(
      unsigned port, const rarch_joypad_info_t *joypad_info)
{
   unsigned joy_idx;

   if (!joypad_info)
      return NULL;

   joy_idx = config_get_ptr()->uints.input_joypad_index[port];
   if (joy_idx >= MAX_USERS)
      joy_idx = 0;
   if (     input_port_pads[port].autob != input_autoconf_binds[joy_idx]
         && joypad_info->auto_binds     == input_autoconf_binds[joy_idx])
   {
      input_port_pads[port].gen = 0;
      return input_port_pads_get(port);
   }
   return NULL;
}

static INLINE const input_port_pads_t *input_port_pads_for(unsigned port,
      const rarch_joypad_info_t *joypad_info)
{
   const input_port_pads_t *pads = input_port_pads_get(port);
   if (INPUT_PORT_PADS_ARE_FOR(pads, joypad_info))
      return pads;
   return input_port_pads_for_other(port, joypad_info);
}

/* For a bind some controller has a pad behind: whether the port's own
 * has not, for a read by it. Off the path of a read where no
 * controller is plugged in, which never gets here. */
INPUT_NOINLINE static bool input_port_pad_not_behind(unsigned port,
      const rarch_joypad_info_t *joypad_info, unsigned id)
{
   const input_port_pads_t *pads = input_port_pads_for(port, joypad_info);
   return pads && !(pads->has_pad[id >> 5] & (1u << (id & 31)));
}

/* The port's set that @joykeys is the buttons of; NULL where the two
 * lists are not a port's own - a read by another controller, resolved
 * for the call. */
static const input_port_pads_t *input_port_pads_of(const uint16_t *joykeys)
{
   const char *first = (const char*)input_port_pads;
   const char *at    = (const char*)joykeys - offsetof(input_port_pads_t, key);

   if (at < first || at >= first + sizeof(input_port_pads))
      return NULL;
   if ((size_t)(at - first) % sizeof(input_port_pads[0]))
      return NULL;
   return (const input_port_pads_t*)at;
}

/* The RetroPad mask from the binds: the loop every joypad driver's
 * state() is, against the copy. */
static int16_t input_snapshot_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys, const uint32_t *joyaxes, unsigned user)
{
   int16_t  ret = 0;
   uint16_t pad = joypad_info->joy_idx;
   unsigned bound;
   bool full_range;
   const input_port_pads_t *pads;
   const input_pad_view_t *snap;

   if (pad >= MAX_USERS)
      return 0;

   /* The port's pads, where this is a read of a port's binds by its
    * own controller: only the binds a pad is behind are looked at, and
    * with what is behind each already resolved. Nothing a pad is
    * behind: nothing to look at. Any other read goes through all
    * sixteen of the two lists it was handed. */
   pads  = input_port_pads_of(joykeys);
   bound = pads ? (pads->has_pad[0] & 0xffff) : 0xffff;
   if (!bound)
      return 0;
   if (pads)
      user = (unsigned)(pads - input_port_pads);
   full_range = config_get_ptr()->bools.input_player_trigger_full_range[user < MAX_USERS ? user : 0];

   /* Worked out already this poll, with the same threshold and the
    * same say on full-range triggers: the copy of the pad it is worked
    * out from is the same until the next poll, so it comes out the
    * same. (Where a trigger's rest is learned, it is learned before
    * the first working-out uses it.) */
   if (pads)
   {
      input_driver_state_t *input_st = &input_driver_st;
      unsigned port                  = (unsigned)(pads - input_port_pads);
      if (     (input_st->frame_valid.pad_state & (1 << port))
            && (((input_st->frame_valid.pad_state_full >> port) & 1)
               == (full_range ? 1 : 0))
            && input_st->pad_state_thr[port] == joypad_info->axis_threshold)
         return input_st->pad_state_cache[port];
   }

   /* the pad's state, taken now if this is the poll's first look */
   snap = input_snapshot_view(pad);

   for (; bound; bound &= bound - 1)
   {
      unsigned i = (unsigned)compat_ctz(bound);
      uint16_t joykey;
      uint32_t joyaxis;

      joykey  = joykeys[i];
      joyaxis = joyaxes[i];

      /* A plain button is a bit of the copy, which is in hand; a hat's
       * direction, or a button past the copy's, is asked for the long
       * way. Each button was asked for that way, which looks the copy
       * up again for every one. */
      if (     joykey != NO_BTN
            && ((!GET_HAT_DIR(joykey) && joykey < 256)
               ? (BIT256_GET(snap->buttons, joykey) != 0)
               : (input_snapshot_button(pad, joykey) != 0)))
         ret |= (1 << i);
      else if (joyaxis != AXIS_NONE)
      {
         int value;
         /* "Full-Range Analog Triggers" */
         if (     full_range
               && (   i == RETRO_DEVICE_ID_JOYPAD_L2
                   || i == RETRO_DEVICE_ID_JOYPAD_R2))
         {
            const input_device_driver_t *drv = &input_snapshot_bridge.adapter;
            input_trigger_learn(drv, pads, joyaxes, pad, joyaxis);
            value = input_trigger_rests_far(pad, joyaxis)
               ? input_trigger_pull(drv, pad, joyaxis)
               : abs(input_snapshot_axis(pad, joyaxis));
         }
         else
            value = abs(input_snapshot_axis(pad, joyaxis));
         if (((float)value / 0x8000) > joypad_info->axis_threshold)
            ret |= (1 << i);
      }
   }

   if (pads)
   {
      input_driver_state_t *input_st = &input_driver_st;
      unsigned port                  = (unsigned)(pads - input_port_pads);
      input_st->pad_state_cache[port]   = ret;
      input_st->pad_state_thr[port]     = joypad_info->axis_threshold;
      input_st->frame_valid.pad_state  |= (1 << port);
      if (full_range)
         input_st->frame_valid.pad_state_full |=  (1 << port);
      else
         input_st->frame_valid.pad_state_full &= ~(1 << port);
   }
   return ret;
}

/* The RetroPad's sixteen from @port's pad, as a mask: the joypad
 * driver's state call, handed what is behind each of the sixteen. A
 * driver was handed the port's binds for it and chose, for every one
 * of them at every call, between the port's own bind and its
 * controller's profile's. That is the port's resolved set, kept since
 * the binds last changed; the driver gets its two lists. */
INPUT_NOINLINE static int16_t input_joypad_port_state_other(
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info, unsigned port)
{
   /* a read by another controller than the port's own: resolved for
    * this call, from the port's binds and that controller's profile */
   unsigned i;
   uint16_t keys[RARCH_FIRST_CUSTOM_BIND];
   uint32_t axes[RARCH_FIRST_CUSTOM_BIND];
   const struct retro_keybind *binds;

   if (port >= MAX_USERS)
      return 0;
   binds = input_config_binds[port];
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      keys[i] = (binds[i].joykey != NO_BTN)
         ? binds[i].joykey  : joypad_info->auto_binds[i].joykey;
      axes[i] = (binds[i].joyaxis != AXIS_NONE)
         ? binds[i].joyaxis : joypad_info->auto_binds[i].joyaxis;
   }
   return joypad->state(joypad_info, keys, axes, port);
}

static INLINE int16_t input_joypad_port_state(
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info, unsigned port)
{
   const input_port_pads_t *pads = (port < MAX_USERS)
      ? input_port_pads_for(port, joypad_info) : NULL;
   if (!pads)
      return input_joypad_port_state_other(joypad, joypad_info, port);
   /* no pad behind any of the sixteen: every driver's answer is none */
   if (!(pads->has_pad[0] & 0xffff))
      return 0;
   return joypad->state(joypad_info, pads->key, pads->axis, port);
}


static void input_snapshot_get_buttons(unsigned pad,
      input_bits_t *state)
{
   if (pad >= MAX_USERS)
   {
      input_snapshot_bridge.real->get_buttons(pad, state);
      return;
   }
   *state = input_snapshot_view(pad)->buttons;
}

/* The bridge for @drv, set up if it is not the driver it last stood in
 * for; NULL if @drv is to be read directly. */
static const input_device_driver_t *input_snapshot_for(
      input_driver_state_t *st, const input_device_driver_t *drv)
{
   input_snapshot_bridge_t *bridge = &input_snapshot_bridge;
   unsigned i;

   /* The driver it stands in for already: that was decided below when
    * it was set up, and nothing that decides it has changed since (the
    * test switch above clears it). Asked several times a frame. */
   if (bridge->real == drv)
      return &bridge->adapter;

   if (!input_snapshot_forced && !input_snapshot_driver_checked(drv))
      return NULL;
   /* the bridge reads through all three */
   if (!drv->get_buttons || !drv->button || !drv->axis)
      return NULL;

   if (bridge->real != drv)
   {
      memset(bridge->pads, 0, sizeof(bridge->pads));
      for (i = 0; i < MAX_USERS; i++)
         bridge->view[i] = NULL;
      st->frame_valid.snapshot  = 0;
      st->frame_valid.pad_state = 0;
      bridge->real                = drv;
      bridge->adapter             = *drv;
      bridge->adapter.init        = NULL;
      bridge->adapter.destroy     = NULL;
      /* there is the one bridge, so its functions are the driver's
       * own shape and stand in the table themselves */
      bridge->adapter.button      = input_snapshot_button;
      bridge->adapter.axis        = input_snapshot_axis;
      bridge->adapter.state       = input_snapshot_state;
      bridge->adapter.get_buttons = input_snapshot_get_buttons;
   }
   return &bridge->adapter;
}

/* A new controller sits in @slot: what readers asked of the last one
 * says nothing about this one. */
static void input_snapshot_forget_pad(unsigned slot)
{
   if (slot >= MAX_USERS)
      return;
   memset(&input_snapshot_bridge.pads[slot], 0,
         sizeof(input_snapshot_bridge.pads[slot]));
   input_snapshot_bridge.view[slot] = NULL;
   input_driver_st.frame_valid.snapshot &= ~(1 << slot);
   /* and any port's mask worked out from it */
   input_driver_st.frame_valid.pad_state = 0;
}

static const input_device_driver_t *input_joypad_for_read_(
      input_driver_state_t *st, const input_device_driver_t *drv)
{
   const input_device_driver_t *bridge;

   if (!drv)
      return NULL;
   if (st->flags & INP_FLAG_JOYPAD_UNFOCUSED)
      return &idle_joypad;
#ifdef HAVE_OPENXR
   /* the headset's controllers, in slots of their own: under the
    * bridge, which then snapshots them with the driver's */
   drv = input_openxr_joypad(drv);
#endif
   if ((bridge = input_snapshot_for(st, drv)))
      return bridge;
   return drv;
}

const input_device_driver_t *input_driver_joypad_for_read(
      const input_device_driver_t *drv)
{
   return INPUT_JOYPAD_FOR_READ(&input_driver_st, drv);
}

/* Publishes INP_FLAG_JOYPAD_UNFOCUSED for this poll. Only controllers
 * are gated here; the keyboard and mouse input drivers apply their own
 * focus checks. The focus query only runs with the setting off. */
static void input_driver_update_joypad_focus(
      input_driver_state_t *input_st, const settings_t *settings)
{
   if (     !settings->bools.input_joypad_background
         && !video_driver_has_focus()
         && !video_driver_headset_focused())
      input_st->flags |=  INP_FLAG_JOYPAD_UNFOCUSED;
   else
      input_st->flags &= ~INP_FLAG_JOYPAD_UNFOCUSED;
}

/**************************************/

input_driver_state_t *input_state_get_ptr(void)
{
   return &input_driver_st;
}

/**
 * config_get_input_driver_options:
 *
 * Get an enumerated list of all input driver names, separated by '|'.
 *
 * Returns: string listing of all input driver names, separated by '|'.
 **/
const char* config_get_input_driver_options(void)
{
   return char_list_new_special(STRING_LIST_INPUT_DRIVERS, NULL);
}

/**
 * config_get_joypad_driver_options:
 *
 * Get an enumerated list of all joypad driver names, separated by '|'.
 *
 * Returns: string listing of all joypad driver names, separated by '|'.
 **/
const char* config_get_joypad_driver_options(void)
{
   return char_list_new_special(STRING_LIST_INPUT_JOYPAD_DRIVERS, NULL);
}

/**
 * Finds first suitable joypad driver and initializes. Used as a fallback by
 * input_joypad_init_driver when no matching driver is found.
 *
 * @param data        joypad state data pointer, which can be NULL and will be
 *                    initialized by the new joypad driver, if one is found.
 * @param skip_ident  optional ident of a driver that was already tried (and
 *                    failed) as the explicitly configured driver; skipped
 *                    here since re-running its init would just fail again
 *                    (and, for the hybrid XInput driver, repeat the
 *                    controller slot probe).
 *
 * @return joypad driver if found and initialized, otherwise NULL.
 **/
static const input_device_driver_t *input_joypad_init_first(void *data,
      const char *skip_ident)
{
   int i;
   for (i = 0; joypad_drivers[i]; i++)
   {
      if (     joypad_drivers[i]
            && joypad_drivers[i]->init)
      {
         void *ptr;
         if (     skip_ident
               && string_is_equal(skip_ident, joypad_drivers[i]->ident))
            continue;
         ptr = joypad_drivers[i]->init(data);
         if (ptr)
         {
            RARCH_LOG("[Input] Found joypad driver: \"%s\".\n",
                  joypad_drivers[i]->ident);
            return joypad_drivers[i];
         }
      }
   }

   return NULL;
}

bool input_driver_set_rumble(
         unsigned port, unsigned joy_idx,
         enum retro_rumble_effect effect, uint16_t strength)
{
   const input_device_driver_t  *primary_joypad;
   bool rumble_state   = false;

   if (joy_idx >= MAX_USERS)
      return false;

   primary_joypad = input_driver_st.primary_joypad;

#ifdef HAVE_OPENXR
   /* input_set_rumble_state() leaves the gain to a driver that applies
    * it in the device; the headset's slots have none. */
   if (     input_openxr_has_slot(joy_idx)
         && primary_joypad && primary_joypad->set_rumble_gain)
      strength = (uint16_t)((config_get_ptr()->uints.input_rumble_gain
            * strength) / 100);
   primary_joypad = input_openxr_joypad(primary_joypad);
#endif

   if (primary_joypad && primary_joypad->set_rumble)
      rumble_state = primary_joypad->set_rumble(joy_idx, effect, strength);

   return rumble_state;
}

bool input_driver_set_rumble_gain(
         unsigned gain,
         unsigned input_max_users)
{
   int i;

   if (  input_driver_st.primary_joypad
      && input_driver_st.primary_joypad->set_rumble_gain)
   {
      for (i = 0; i < (int)input_max_users; i++)
         input_driver_st.primary_joypad->set_rumble_gain(i, gain);
      return true;
   }
   return false;
}

bool input_driver_set_sensor(
         unsigned port, bool sensors_enable,
         enum retro_sensor_action action, unsigned rate)
{
   const input_driver_t *current_driver;
   bool enabled    = false;
   unsigned base   = RETRO_SENSOR_BASE(action);
   bool is_disable =
         (base == RETRO_SENSOR_ACCELEROMETER_DISABLE)
      || (base == RETRO_SENSOR_GYROSCOPE_DISABLE)
      || (base == RETRO_SENSOR_ILLUMINANCE_DISABLE);

   if (!input_driver_st.current_data)
      return false;
   /* If sensors are disabled, inhibit any enable
    * actions (but always allow disable actions) */
   if (!sensors_enable && !is_disable)
      return false;

   if (input_driver_st.primary_joypad && input_driver_st.primary_joypad->set_sensor_state)
      enabled = input_driver_st.primary_joypad->set_sensor_state(port, action, rate);

   /* An enable stops at the first driver that takes it, so a sensor
    * is only ever held by one of them. A disable has to reach both:
    * a joypad driver that reports the disable of a sensor it never
    * had as a success (as they are documented to) would otherwise
    * hide the disable from the input driver that is actually
    * holding the host sensor open, leaving it enabled and still
    * feeding the core after it asked for it to stop. */
   if (   (!enabled || is_disable)
       && (current_driver = input_driver_st.current_driver)
       &&  current_driver->set_sensor_state)
   {
      void *current_data = input_driver_st.current_data;
      enabled |= current_driver->set_sensor_state(current_data,
            port, action, rate);
   }
   return enabled;
}

/**************************************/

float input_driver_get_sensor(
         unsigned port, bool sensors_enable, unsigned id)
{
   if (!sensors_enable)
      return 0.0f;

   if (input_driver_st.primary_joypad && input_driver_st.primary_joypad->get_sensor_input)
   {
      float value;
      /* if joypad driver's get_sensor_input returns false, let input driver try */
      if (input_driver_st.primary_joypad->get_sensor_input(port, id, &value))
         return value;
   }
   if (input_driver_st.current_data)
   {
      const input_driver_t *input = input_driver_st.current_driver;
      if (input->get_sensor_input)
      {
         void *current_data = input_driver_st.current_data;
         return input->get_sensor_input(current_data, port, id);
      }
   }

   return 0.0f;
}

const input_device_driver_t *input_joypad_init_driver(
      const char *ident, void *data)
{
   if (ident && *ident)
   {
      int i;
      for (i = 0; joypad_drivers[i]; i++)
      {
         if (string_is_equal(ident, joypad_drivers[i]->ident)
               && joypad_drivers[i]->init)
         {
            void *ptr = joypad_drivers[i]->init(data);
            if (ptr)
            {
               RARCH_LOG("[Input] Found joypad driver: \"%s\".\n",
                     joypad_drivers[i]->ident);
               return joypad_drivers[i];
            }
         }
      }
   }
   /* Fall back to first available driver, skipping the configured
    * one that just failed above.
    *
    * Warn when this happens: from here on the active joypad driver is
    * not the configured one, which changes which pads are visible and
    * how they are named, and the only prior evidence was a "Found
    * joypad driver" line naming a driver the user never asked for.
    * On Windows in particular the first entry that initialises is
    * xinput, so a transient winraw/dinput init failure would silently
    * present as xinput with no indication why. */
   {
      const input_device_driver_t *fallback = input_joypad_init_first(data,
            (ident && *ident) ? ident : NULL);

      if (     ident
            && *ident
            && fallback
            && fallback->ident
            && !string_is_equal(ident, fallback->ident))
         RARCH_WARN("[Input] Configured joypad driver \"%s\" failed to "
               "initialise; falling back to \"%s\".\n",
               ident, fallback->ident);

      return fallback;
   }
}

static bool input_driver_button_combo_hold(
      unsigned mode,
      unsigned button,
      retro_time_t current_time,
      unsigned combo_pad,
      bool combo_enabler)
{
   rarch_timer_t *timer           = &input_driver_st.combo_timers[mode];
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   static bool enable_hotkey_dupe = false;

   /* Flag current press when button and 'enable_hotkey' are the same,
    * because 'input_hotkey_block_delay' clears the combo button bit. */
   if (     combo_enabler
         && (combo_pad & (1u << button)))
      enable_hotkey_dupe = true;

   /* Ignore press if 'enable_hotkey' is not the combo button. */
   if (      combo_enabler
         && !(combo_pad & (1u << button))
         && !enable_hotkey_dupe)
      return false;

   /* Allow using the same button for 'enable_hotkey' if set,
    * and stop timer if holding fast-forward or slow-motion */
   if (     !(combo_pad & (1u << button))
         && !( combo_enabler
            && !(input_driver_st.flags & INP_FLAG_BLOCK_HOTKEY)
            && !(runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
            && !(runloop_st->flags & RUNLOOP_FLAG_FASTMOTION))
      )
   {
      /* Timer only runs while start is held down */
      enable_hotkey_dupe = false;
      timer->timer_begin = false;
      timer->timer_end   = true;
      timer->timeout_end = 0;
      input_driver_st.combo_hold_reported &= ~(1 << mode);
      return false;
   }

   /* One hold reports once. The timer started again the frame after
    * it ran out, so a button kept down reported every two seconds:
    * with "Confirm Quit" on, holding the quit combination for four
    * seconds was its own second press and quit, and a held menu
    * combination asked for the menu again. The button is let go
    * before a hold counts again. */
   if (input_driver_st.combo_hold_reported & (1 << mode))
      return false;

   /* User started holding down the start button, start the timer */
   if (!timer->timer_begin)
   {
      timer->timeout_us     = HOLD_BTN_DELAY_SEC * 1000000;
      timer->timeout_end    = current_time + timer->timeout_us;
      timer->timer_begin    = true;
      timer->timer_end      = false;
   }

   timer->current           = current_time;
   timer->timeout_us        = (timer->timeout_end - timer->current);

   if (!timer->timer_end && (timer->timeout_us <= 0))
   {
      /* Start has been held down long enough,
       * stop timer and enter menu */
      enable_hotkey_dupe = false;
      timer->timer_begin = false;
      timer->timer_end   = true;
      timer->timeout_end = 0;
      input_driver_st.combo_hold_reported |= (1 << mode);
      return true;
   }

   return false;
}

bool input_driver_pointer_is_offscreen(int16_t x, int16_t y)
{
   /* Use unsigned cast: values outside [-32700, 32700] will wrap
    * beyond 32700*2 = 65400 when biased by 32700 */
   return ((uint16_t)(x + 32700) > 65400u) || ((uint16_t)(y + 32700) > 65400u);
}

unsigned input_driver_lightgun_id_convert(unsigned id)
{
   switch (id)
   {
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT:
         return RARCH_LIGHTGUN_DPAD_RIGHT;
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT:
         return RARCH_LIGHTGUN_DPAD_LEFT;
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP:
         return RARCH_LIGHTGUN_DPAD_UP;
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN:
         return RARCH_LIGHTGUN_DPAD_DOWN;
      case RETRO_DEVICE_ID_LIGHTGUN_SELECT:
         return RARCH_LIGHTGUN_SELECT;
      case RETRO_DEVICE_ID_LIGHTGUN_PAUSE:
         return RARCH_LIGHTGUN_START;
      case RETRO_DEVICE_ID_LIGHTGUN_RELOAD:
         return RARCH_LIGHTGUN_RELOAD;
      case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER:
         return RARCH_LIGHTGUN_TRIGGER;
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_A:
         return RARCH_LIGHTGUN_AUX_A;
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_B:
         return RARCH_LIGHTGUN_AUX_B;
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_C:
         return RARCH_LIGHTGUN_AUX_C;
      case RETRO_DEVICE_ID_LIGHTGUN_START:
         return RARCH_LIGHTGUN_START;
      default:
         break;
   }

   return 0;
}

/* The ten fixed combinations the "Menu Toggle" and "Quit" controller
 * combination settings choose from: for each, the RetroPad's buttons
 * that are held. Two of them are one button held for two seconds, and
 * are timed (input_driver_button_combo_hold()); the rest are their
 * buttons all down. They were a branch each, a test a button. */
static const uint16_t input_combo_pad[INPUT_COMBO_LAST] = {
   /* INPUT_COMBO_NONE */               0,
   /* INPUT_COMBO_DOWN_Y_L_R */         (1 << RETRO_DEVICE_ID_JOYPAD_DOWN) | (1 << RETRO_DEVICE_ID_JOYPAD_Y)
                                      | (1 << RETRO_DEVICE_ID_JOYPAD_L)    | (1 << RETRO_DEVICE_ID_JOYPAD_R),
   /* INPUT_COMBO_L3_R3 */              (1 << RETRO_DEVICE_ID_JOYPAD_L3)   | (1 << RETRO_DEVICE_ID_JOYPAD_R3),
   /* INPUT_COMBO_L1_R1_START_SELECT */ (1 << RETRO_DEVICE_ID_JOYPAD_L)    | (1 << RETRO_DEVICE_ID_JOYPAD_R)
                                      | (1 << RETRO_DEVICE_ID_JOYPAD_START)| (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_START_SELECT */       (1 << RETRO_DEVICE_ID_JOYPAD_START)| (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_L3_R */               (1 << RETRO_DEVICE_ID_JOYPAD_L3)   | (1 << RETRO_DEVICE_ID_JOYPAD_R),
   /* INPUT_COMBO_L_R */                (1 << RETRO_DEVICE_ID_JOYPAD_L)    | (1 << RETRO_DEVICE_ID_JOYPAD_R),
   /* INPUT_COMBO_HOLD_START */         (1 << RETRO_DEVICE_ID_JOYPAD_START),
   /* INPUT_COMBO_HOLD_SELECT */        (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_DOWN_SELECT */        (1 << RETRO_DEVICE_ID_JOYPAD_DOWN) | (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_L2_R2 */              (1 << RETRO_DEVICE_ID_JOYPAD_L2)   | (1 << RETRO_DEVICE_ID_JOYPAD_R2)
};

/* A combination, from what it reads of the frame: the RetroPad's
 * buttons and whether Hotkey Enable is down. Nothing else of the
 * frame's bits is looked at, so nothing else is handed over. */
static bool input_driver_button_combo_pad(
      unsigned mode,
      retro_time_t current_time,
      unsigned combo_pad,
      bool combo_enabler)
{
   uint16_t pad;

   if (mode >= INPUT_COMBO_LAST)
      return false;
   if (mode == INPUT_COMBO_HOLD_START)
      return input_driver_button_combo_hold(
            INPUT_COMBO_HOLD_START, RETRO_DEVICE_ID_JOYPAD_START,
            current_time, combo_pad, combo_enabler);
   if (mode == INPUT_COMBO_HOLD_SELECT)
      return input_driver_button_combo_hold(
            INPUT_COMBO_HOLD_SELECT, RETRO_DEVICE_ID_JOYPAD_SELECT,
            current_time, combo_pad, combo_enabler);
   pad = input_combo_pad[mode];
   return pad && (combo_pad & pad) == pad;
}

bool input_driver_button_combo(
      unsigned mode,
      retro_time_t current_time,
      input_bits_t *p_input)
{
   return input_driver_button_combo_pad(mode, current_time,
         p_input->data[0] & 0xFFFF,
         BIT256_GET_PTR(p_input, RARCH_ENABLE_HOTKEY) != 0);
}

/* The two settings, looked at once a frame with the ports gone
 * through: the menu's combination presses the menu toggle, the quit
 * combination the quit hotkey. The run loop did both itself, the first
 * on a copy of the frame's bits it made every frame whether or not a
 * combination was set.
 *
 * As they were to the letter. The menu's does not count buttons an
 * overlay alone holds when that overlay has a menu button of its own.
 * The quit one was looked at after what is held back had been taken
 * out of the frame's bits (input_driver_hold_bits()), so a button held
 * back does not count towards it. And one that is a button held for a
 * time is told every frame, down or not, since it is what stops its
 * clock. */
INPUT_NOINLINE static void input_combos_frame(
      input_driver_state_t *input_st,
      unsigned menu_combo, unsigned quit_combo,
      input_bits_t *bits, retro_time_t now_us)
{
   if (menu_combo != INPUT_COMBO_NONE && menu_combo < INPUT_COMBO_LAST)
   {
      uint16_t pad = input_combo_pad[menu_combo];
      bool timed   =    menu_combo == INPUT_COMBO_HOLD_START
                     || menu_combo == INPUT_COMBO_HOLD_SELECT;
      if (timed || (bits->data[0] & pad) == pad)
      {
         unsigned held = bits->data[0] & 0xFFFF;
#ifdef HAVE_OVERLAY
         held &= ~(unsigned)input_overlay_menu_combo_only(bits);
#endif
         if (input_driver_button_combo_pad(menu_combo,
                  timed ? now_us : 0, held,
                  BIT256_GET_PTR(bits, RARCH_ENABLE_HOTKEY) != 0))
            BIT256_SET_PTR(bits, RARCH_MENU_TOGGLE);
      }
   }
   if (quit_combo != INPUT_COMBO_NONE && quit_combo < INPUT_COMBO_LAST)
   {
      uint16_t pad = input_combo_pad[quit_combo];
      bool timed   =    quit_combo == INPUT_COMBO_HOLD_START
                     || quit_combo == INPUT_COMBO_HOLD_SELECT;
      if (timed || (bits->data[0] & pad) == pad)
      {
         /* What is held back does not count; the hold never takes
          * Hotkey Enable (input_driver_hold_take()). */
         unsigned held = bits->data[0] & 0xFFFF;
         if (input_st->held_bits_phase & INPUT_HELD_PHASE)
            held &= ~input_st->held_bits.data[0];
         if (input_driver_button_combo_pad(quit_combo,
                  timed ? now_us : 0, held,
                  BIT256_GET_PTR(bits, RARCH_ENABLE_HOTKEY) != 0))
            BIT256_SET_PTR(bits, RARCH_QUIT_KEY);
      }
   }
}

#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_MENU) && !defined(VIDEO_WINDOWS_PLACED)
static int input_pointer_menu_window(void)
{
   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      return -1;
   return (int)video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU);
}
#endif

#include "input_pointer_frame.h"

void input_driver_publish_pointers(const input_pointer_frame_t *frames,
      unsigned count, unsigned flags)
{
   input_pointer_frames_set(frames, NULL, count, flags);
}

input_pointer_frame_t *input_driver_pointers_lend(void)
{
   return input_pointers.frame;
}

#ifdef HAVE_VIDEO_WINDOWS
void input_driver_publish_window_pointers(
      const input_pointer_frame_t *frames,
      const input_video_window_t *windows,
      unsigned count, unsigned flags)
{
   input_pointer_frames_set(frames, windows, count, flags);
}

input_video_window_t *input_driver_pointer_windows_lend(void)
{
   return input_pointers.window;
}
#endif

unsigned input_driver_pointer_read_as(unsigned i)
{
   return i < MAX_USERS ? input_pointers.read_as[i] : 0;
}

bool input_driver_poll_viewport(struct video_viewport *vp)
{
   if (!input_pointer_viewport())
      return false;
   *vp = input_pointers.vp;
   return true;
}

/* lent by the driver until its next poll, or its free */
static const uint32_t *input_touch_contacts;
static const int16_t  *input_touch_angles;
static unsigned        input_touch_contact_count;

void input_driver_publish_touch_contacts(const uint32_t *contacts,
      const int16_t *angles, unsigned count)
{
   input_touch_contacts      = contacts;
   input_touch_angles        = angles;
   input_touch_contact_count = count;
}

uint32_t *input_driver_touches_lend(void)
{
   return input_pointers.touch_pos;
}

void input_driver_publish_touches(const uint32_t *pos, unsigned count,
      unsigned present, unsigned down)
{
   input_pointer_touches_set(pos, NULL, count, present, down);
}

#ifdef HAVE_VIDEO_WINDOWS
void input_driver_publish_window_touches(const uint32_t *pos,
      const input_video_window_t *windows, unsigned count,
      unsigned present, unsigned down)
{
   input_pointer_touches_set(pos, windows, count, present, down);
}

input_video_window_t *input_driver_touch_windows_lend(void)
{
   return input_pointers.touch_window;
}

bool input_driver_window_touch(unsigned window, unsigned idx,
      uint32_t *screen_pos, bool *down)
{
   return input_pointer_window_touch(window, idx, screen_pos, down);
}

void input_driver_release_window(unsigned window)
{
   input_pointer_frames_forget(window);
}
#endif

/* The keys a port's binds name, compiled when the binds change, and
 * which of them are down, asked of the input driver once a poll for
 * all of them. Every RetroPad button and hotkey bound to a key is
 * answered from this: one call into the driver a port a poll, where
 * each hotkey was a call of its own, and a bind with no key or mouse
 * button costs a test of one bit. */
#define INPUT_BIND_WORDS ((RARCH_BIND_LIST_END + 31) / 32)

typedef struct
{
   uint32_t key_down[INPUT_BIND_WORDS];  /* by bind: its key is down, this poll */
   uint32_t has_mbutton[INPUT_BIND_WORDS]; /* by bind: it names a mouse button */
   uint32_t has_pad[INPUT_BIND_WORDS];   /* by bind: some controller's pad may be behind it */
   uint32_t live[INPUT_BIND_WORDS];      /* by bind: usable, and a key, a mouse button or a pad may press it */
   uint16_t pad_any16;      /* ... the RetroPad's sixteen, valid or not */
   bool     any_key_down;   /* key_down may hold a bit: it wants clearing when the keys go */
   uint8_t  stick_ok;       /* bit 0 the left stick, 1 the right: its four binds are usable */
   uint16_t key[RARCH_BIND_LIST_END];    /* the n-th bind that names a key */
   uint8_t  bind[RARCH_BIND_LIST_END];   /* ... and which bind that is */
   uint8_t  mbutton[RARCH_BIND_LIST_END]; /* by bind: its mouse button, where has_mbutton says it has one */
   unsigned binds_gen;                   /* the change count + 1 it was made at */
   unsigned poll_gen;                    /* the poll key_down[] is from */
   uint16_t pad_keys;                    /* key_down for the RetroPad's sixteen */
   uint16_t pad_mbuttons;                /* has_mbutton for them */
   uint16_t mouse_buttons;               /* the driver's answer for binds, this poll */
   uint8_t  count;
   bool     any_mbutton;                 /* some bind names a mouse button */
   bool     mouse_from_driver;           /* ... and the driver answers for it */
   /* The RetroPad's sixteen: the bind is usable. Last, in what was
    * padding: the structure is the size it was and nothing in it has
    * moved - put among the other masks it cost every reader of the
    * rest an instruction or two an access. */
   uint16_t usable16;
} input_port_keys_t;

static input_port_keys_t input_port_keys[MAX_USERS];
static unsigned input_poll_generation = 1;

/* Made again: the list when the binds have changed, what is down when
 * the driver has been polled. */
static void input_port_keys_refresh(input_port_keys_t *k,
      input_driver_t *input, void *data, unsigned port, unsigned gen)
{
   unsigned i;
   uint32_t down[INPUT_BIND_WORDS];

   if (k->binds_gen != gen)
   {
      if (input_autoconf_any_pad_gen != gen)
         input_autoconf_any_pad_refresh(gen);
      k->count     = 0;
      k->pad_any16 = 0;
      k->usable16  = 0;
      memset(k->has_mbutton, 0, sizeof(k->has_mbutton));
      memset(k->has_pad, 0, sizeof(k->has_pad));
      memset(k->live, 0, sizeof(k->live));
      for (i = 0; i < RARCH_BIND_LIST_END; i++)
      {
         unsigned key;
         /* its own pad button or axis, or one some profile gives it */
         bool pad =    INPUT_CONFIG_BIND(port, i)->joykey  != NO_BTN
                    || INPUT_CONFIG_BIND(port, i)->joyaxis != AXIS_NONE
                    || (input_autoconf_any_pad[i >> 5] & (1u << (i & 31)));
         if (pad && i < RARCH_FIRST_CUSTOM_BIND)
            k->pad_any16 |= (uint16_t)(1u << i);
         if (!RETRO_KEYBIND_VALID(INPUT_CONFIG_BIND(port, i)))
            continue;
         if (i < RARCH_FIRST_CUSTOM_BIND)
            k->usable16 |= (uint16_t)(1u << i);
         if (pad)
         {
            k->has_pad[i >> 5] |= (1u << (i & 31));
            k->live[i >> 5]    |= (1u << (i & 31));
         }
         key = RETRO_KEYBIND_KEY(INPUT_CONFIG_BIND(port, i));
         if (key && key < RETROK_LAST)
         {
            k->key[k->count]    = (uint16_t)key;
            k->bind[k->count++] = (uint8_t)i;
            k->live[i >> 5]    |= (1u << (i & 31));
         }
         if (RETRO_KEYBIND_MBUTTON(INPUT_CONFIG_BIND(port, i)) <= RETRO_DEVICE_ID_MOUSE_BUTTON_5)
         {
            k->has_mbutton[i >> 5] |= (1u << (i & 31));
            k->mbutton[i]           = (uint8_t)RETRO_KEYBIND_MBUTTON(INPUT_CONFIG_BIND(port, i));
            k->live[i >> 5]        |= (1u << (i & 31));
         }
      }
      k->pad_mbuttons = (uint16_t)k->has_mbutton[0];
      /* a stick is read only with all four of its binds usable */
      k->stick_ok     = 0;
      for (i = 0; i < 2; i++)
      {
         const struct retro_keybind *stick =
            &input_config_binds[port][RARCH_ANALOG_LEFT_X_PLUS + i * 4];
         if (     RETRO_KEYBIND_VALID(&stick[0]) && RETRO_KEYBIND_VALID(&stick[1])
               && RETRO_KEYBIND_VALID(&stick[2]) && RETRO_KEYBIND_VALID(&stick[3]))
            k->stick_ok |= (uint8_t)(1u << i);
      }
      k->any_mbutton  = false;
      for (i = 0; i < INPUT_BIND_WORDS; i++)
         if (k->has_mbutton[i])
            k->any_mbutton = true;
      k->binds_gen    = gen;
   }

   /* a driver that keeps its mice to itself says what the port's is
    * holding, where a bind wants to know */
   k->mouse_from_driver = (input->bind_mouse_buttons != NULL);
   k->mouse_buttons     = (k->mouse_from_driver && k->any_mbutton)
      ? (uint16_t)input->bind_mouse_buttons(data, port) : 0;

   /* A port none of whose binds names a key - most ports, with one
    * keyboard - has none down: what is down was cleared when it last
    * had keys, and there is nothing to ask or to go through. */
   if (!k->count)
   {
      if (k->any_key_down)
      {
         memset(k->key_down, 0, sizeof(k->key_down));
         k->pad_keys     = 0;
         k->any_key_down = false;
      }
      k->poll_gen = input_poll_generation;
      return;
   }

   memset(down, 0, sizeof(down));
   input->keys_down(data, port, k->key, k->bind, k->count, down);
   if (k->any_key_down)
      memset(k->key_down, 0, sizeof(k->key_down));
   k->any_key_down = false;
   /* the keys that are down, a set bit at a time: few are, of the
    * sixty-odd a port's binds name, and each was looked at */
   for (i = 0; i < (k->count + 31u) / 32; i++)
   {
      uint32_t held = down[i];
      for (; held; held &= held - 1)
      {
         unsigned n = (i << 5) + (unsigned)compat_ctz(held);
         if (n < k->count)
         {
            k->key_down[k->bind[n] >> 5] |= (1u << (k->bind[n] & 31));
            k->any_key_down = true;
         }
      }
   }
   k->pad_keys     = (uint16_t)k->key_down[0];
   k->poll_gen     = input_poll_generation;
}

/* A port's keys, current.
 *
 * Every read of them asked whether they still were: the binds' change
 * count against the one they were made at, and the poll's against the
 * one their keys are from - two loads and two compares, some fifty
 * times a frame. The poll makes the keys of every port in use current
 * itself, once (input_port_keys_at_poll()), and says how many ports
 * that was; a read of one of those asks nothing more. A bind changing
 * takes the count back to none (input_config_binds_changed()), so
 * that reads go back to asking until the next poll. */
static INLINE const input_port_keys_t *input_port_keys_get(
      input_driver_t *input, void *data, unsigned port)
{
   input_port_keys_t *k = &input_port_keys[port];
   if (port >= input_keys_ports_at_poll)
   {
      unsigned gen      = input_config_binds_generation() + 1;
      if (k->binds_gen != gen || k->poll_gen != input_poll_generation)
         input_port_keys_refresh(k, input, data, port, gen);
   }
   return k;
}

/* At the poll, after the driver's own: the keys of the ports in use,
 * made current for the frame's reads. */
static void input_port_keys_at_poll(input_driver_t *input, void *data,
      unsigned ports)
{
   unsigned port;
   unsigned gen = input_config_binds_generation() + 1;

   input_keys_ports_at_poll = 0;
   /* a driver that gives no list of keys keeps none */
   if (!input || !input->keys_down)
      return;
   for (port = 0; port < ports; port++)
      input_port_keys_refresh(&input_port_keys[port], input, data, port, gen);
   /* a bind changed while that was done, from another thread: the
    * reads ask, as before, and the next poll has it */
   if (input_config_binds_generation() + 1 == gen)
      input_keys_ports_at_poll = ports;
}

/* The bit a mouse button bound to a control has in a published frame;
 * 0 for what is not a button. */
static unsigned input_mbutton_bit(unsigned mbutton)
{
   static const uint16_t bit[] = {
      /* RETRO_DEVICE_ID_MOUSE_X .. _BUTTON_5, in the order they are numbered */
      0, 0, INPUT_POINTER_LEFT, INPUT_POINTER_RIGHT,
      INPUT_POINTER_WHEEL_UP, INPUT_POINTER_WHEEL_DOWN, INPUT_POINTER_MIDDLE,
      INPUT_POINTER_HWHEEL_UP, INPUT_POINTER_HWHEEL_DOWN,
      INPUT_POINTER_BUTTON_4, INPUT_POINTER_BUTTON_5 };
   return (mbutton < ARRAY_SIZE(bit)) ? bit[mbutton] : 0;
}

/* A bind's mouse button, from the mouse the driver published - or, of
 * a driver that keeps its mice to itself, from what it said the
 * port's is holding. */
static bool input_bind_mouse_button_down(const input_port_keys_t *k,
      unsigned port, unsigned mbutton)
{
   unsigned i;
   unsigned bit = input_mbutton_bit(mbutton);
   if (!bit)
      return false;
   if (k->mouse_from_driver)
      return (k->mouse_buttons & bit) != 0;
   /* Which mouse a port has: where the driver lists its mice, the one
    * at the port's Mouse Index; where it has the one, the port whose
    * index is 0. */
   if (     !(input_pointers.flags & INPUT_POINTERS_BY_MOUSE_INDEX)
         && input_config_get_mouse_index(port) != 0)
      return false;
   i = input_pointer_of_port(port, RETRO_DEVICE_MOUSE);
   return i < input_pointers.count
      && (input_pointers.frame[i].buttons & bit) != 0;
}

/* A lightgun button's mouse button. The gun's mouse is the port's as
 * the driver lists them - the one at its Mouse Index, or the one there
 * is - and with some drivers the one mouse whatever the port. */
static bool input_gun_mouse_button_down(unsigned port, unsigned mbutton)
{
   unsigned i;
   unsigned bit = input_mbutton_bit(mbutton);
   if (!bit)
      return false;
   i = (input_pointers.flags & INPUT_POINTERS_GUN_BUTTONS_EVERY_PORT)
      ? 0 : input_pointer_of_port(port, RETRO_DEVICE_MOUSE);
   return i < input_pointers.count
      && (input_pointers.frame[i].buttons & bit) != 0;
}

static INLINE int16_t input_pad_mouse_mask(const input_port_keys_t *k,
      unsigned port)
{
   unsigned ret = 0;
   unsigned mouse = k->pad_mbuttons;
   for (; mouse; mouse &= mouse - 1)
   {
      unsigned i = (unsigned)compat_ctz(mouse);
      if (input_bind_mouse_button_down(k, port, k->mbutton[i]))
         ret |= (1u << i);
   }
   return (int16_t)ret;
}

/* The RetroPad buttons, or one bind, of @port from the keys and mouse
 * buttons bound to them: what an input driver's own code for
 * RETRO_DEVICE_JOYPAD worked out. Keys do not count while the keyboard
 * is the core's (@keyboard_mapping_blocked), but for the bind that
 * gives it back. */
static int16_t input_joypad_from_keys(input_driver_t *input, void *data,
      bool keyboard_mapping_blocked,
      unsigned port, unsigned id)
{
   const input_port_keys_t *k = input_port_keys_get(input, data, port);

   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
      return (int16_t)((keyboard_mapping_blocked ? 0 : k->pad_keys)
            | input_pad_mouse_mask(k, port));

   if (id < RARCH_BIND_LIST_END)
   {
      uint32_t bit = (1u << (id & 31));
      if (     (k->key_down[id >> 5] & bit)
            && (id == RARCH_GAME_FOCUS_TOGGLE || !keyboard_mapping_blocked))
         return 1;
      if (     (k->has_mbutton[id >> 5] & bit)
            && input_bind_mouse_button_down(k, port, k->mbutton[id]))
         return 1;
   }
   return 0;
}

/* The binds behind a stick's axes are numbered in a row: the left
 * stick's x then its y, the right stick's x then its y, and for each
 * axis the bind for one way (+) then the bind for the other (-). So one
 * number names an axis's two binds - the - bind is the one after it -
 * and a stick's four are in a row from its x: x+, x-, y+, y-. Nothing
 * has to be looked up, or kept as a pair. */
#define INPUT_ANALOG_AXIS_BIND(idx, ident) \
   (RARCH_ANALOG_LEFT_X_PLUS + ((((idx) << 1) | (ident)) << 1))

/* ... for the two sticks and their two axes: an index or an axis that
 * is not one of those has no binds. */
#define INPUT_ANALOG_AXIS_IS_STICK(idx, ident) \
   ((idx) <= RETRO_DEVICE_INDEX_ANALOG_RIGHT && (ident) <= RETRO_DEVICE_ID_ANALOG_Y)

/* The numbering that rests on, held at compile time. */
typedef char input_analog_binds_in_a_row[(
         RARCH_ANALOG_LEFT_X_MINUS  == RARCH_ANALOG_LEFT_X_PLUS  + 1
      && RARCH_ANALOG_LEFT_Y_PLUS   == RARCH_ANALOG_LEFT_X_PLUS  + 2
      && RARCH_ANALOG_LEFT_Y_MINUS  == RARCH_ANALOG_LEFT_X_PLUS  + 3
      && RARCH_ANALOG_RIGHT_X_PLUS  == RARCH_ANALOG_LEFT_X_PLUS  + 4
      && RARCH_ANALOG_RIGHT_X_MINUS == RARCH_ANALOG_LEFT_X_PLUS  + 5
      && RARCH_ANALOG_RIGHT_Y_PLUS  == RARCH_ANALOG_LEFT_X_PLUS  + 6
      && RARCH_ANALOG_RIGHT_Y_MINUS == RARCH_ANALOG_LEFT_X_PLUS  + 7
      && RETRO_DEVICE_INDEX_ANALOG_LEFT == 0 && RETRO_DEVICE_INDEX_ANALOG_RIGHT == 1
      && RETRO_DEVICE_ID_ANALOG_X == 0 && RETRO_DEVICE_ID_ANALOG_Y == 1
      /* and the eight share a word of the frontend's key bits */
      && RARCH_ANALOG_RIGHT_Y_MINUS < 32) ? 1 : -1];

/* A stick's axis from the keys bound to its two directions: all the way
 * one way, the other, or neither when both are held. What each input
 * driver's own code for RETRO_DEVICE_ANALOG worked out. */
static int16_t input_analog_from_keys(input_driver_t *input, void *data,
      unsigned port, unsigned idx, unsigned id)
{
   unsigned held;

   /* not a stick: no binds, and nothing held (the same key was read
    * for both ways before, which came to nothing as well) */
   if (!INPUT_ANALOG_AXIS_IS_STICK(idx, id))
      return 0;

   /* the axis's two keys are two bits side by side: bit 0 its + key,
    * bit 1 its - key */
   held = (input_port_keys_get(input, data, port)->key_down[0]
         >> INPUT_ANALOG_AXIS_BIND(idx, id)) & 3;
   return (int16_t)(((held & 1) ? 0x7fff : 0) - ((held & 2) ? 0x7fff : 0));
}

/* A lightgun's button, from what it is bound to: a pad's button or
 * axis, a key, a mouse button, in that order - what each input driver's
 * own code for the lightgun's buttons worked out. @held is left alone
 * for an id that is not one of them (the aim is answered elsewhere).
 *
 * For a driver that publishes its mice and says so
 * (INPUT_POINTERS_GUN_BUTTONS_BOUND), and for one that keeps its mice
 * and says what a port's is holding (bind_mouse_buttons): udev, Cocoa.
 * No driver reads a bind for these any more. */
static bool input_gun_button_from_binds(input_driver_t *input, void *data,
      const input_device_driver_t *joypad, rarch_joypad_info_t *joypad_info,
      const struct retro_keybind *binds, bool keyboard_mapping_blocked,
      unsigned port, unsigned id, int16_t *held)
{
   unsigned new_id;

   switch (id)
   {
      case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER:
      case RETRO_DEVICE_ID_LIGHTGUN_RELOAD:
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_A:
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_B:
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_C:
      case RETRO_DEVICE_ID_LIGHTGUN_START:
      case RETRO_DEVICE_ID_LIGHTGUN_SELECT:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT:
      case RETRO_DEVICE_ID_LIGHTGUN_PAUSE: /* deprecated */
         break;
      default:
         return false;
   }

   *held  = 0;
   new_id = input_driver_lightgun_id_convert(id);

   if (new_id < RARCH_BIND_LIST_END)
   {
      /* What is behind the button is kept, and read from there: the
       * pad's button and axis with the RetroPad's (the port's own bind,
       * or its controller's profile's), the key and the mouse button
       * with the port's keys. A bind that is not usable is in none of
       * them. Only a read by another controller than the port's own
       * goes to the bind tables for the pad, as it always did. */
      const input_port_keys_t *k    = input_port_keys_get(input, data, port);
      const input_port_pads_t *pads = NULL;
      uint32_t bit                  = (1u << (new_id & 31));
      uint16_t joykey               = NO_BTN;
      uint32_t joyaxis              = AXIS_NONE;

      /* no controller's pad could be behind it - no controller at all,
       * most of the time: nothing to choose, and nothing made for the
       * port to choose from */
      if (!(k->has_pad[new_id >> 5] & bit))
         ;
      else if ((pads = (port < MAX_USERS)
               ? input_port_pads_for(port, joypad_info) : NULL))
      {
         if (pads->pad_ok[new_id >> 5] & bit)
         {
            joykey  = pads->key[new_id];
            joyaxis = pads->axis[new_id];
         }
      }
      else if (RETRO_KEYBIND_VALID(&binds[new_id]))
      {
         joykey  = (binds[new_id].joykey != NO_BTN)
            ? binds[new_id].joykey
            : input_autoconf_binds[port][new_id].joykey;
         joyaxis = (binds[new_id].joyaxis != AXIS_NONE)
            ? binds[new_id].joyaxis
            : input_autoconf_binds[port][new_id].joyaxis;
      }

      if (joypad && joykey != NO_BTN && joypad->button
            && joypad->button(joypad_info->joy_idx, joykey))
         *held = 1;
      else if (joypad && joyaxis != AXIS_NONE && joypad->axis
            && ((float)abs(joypad->axis(joypad_info->joy_idx, joyaxis))
               / 0x8000) > joypad_info->axis_threshold)
         *held = 1;
      else if (  !keyboard_mapping_blocked
              && (k->key_down[new_id >> 5] & bit))
         *held = 1;
      else if (     (k->has_mbutton[new_id >> 5] & bit)
            && (k->mouse_from_driver
               ? input_bind_mouse_button_down(k, port, k->mbutton[new_id])
               : input_gun_mouse_button_down(port, k->mbutton[new_id])))
         *held = 1;
   }
   return true;
}

#ifdef HAVE_OVERLAY
/* A value from what the driver published, or from the driver. */
static int16_t input_frame_or_driver(input_driver_t *input, void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds, bool keyboard_mapping_blocked,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   int16_t held;
   if (input_pointer_frame_read(port, device, idx, id, &held))
      return held;
   return input->input_state(data, joypad, joypad_info, binds,
         port, device, idx, id);
}
#endif

INPUT_NOINLINE static int32_t input_state_wrap_slow(
      input_driver_t *input,
      void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      bool keyboard_mapping_blocked,
      unsigned _port,
      unsigned device,
      unsigned idx,
      unsigned id)
{
   int32_t ret = 0;

   if (!binds)
      return 0;

   /* Do a bitwise OR to combine input states together */

   if (device == RETRO_DEVICE_JOYPAD)
   {
      if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
      {
         if (joypad)
            ret |= input_joypad_port_state(joypad, joypad_info, _port);
      }
      else if (id < RARCH_FIRST_CUSTOM_BIND)
      {
         /* Standard joypad buttons (0-15): serve from a per-port
          * bitmask cache when available.  The cache is populated
          * either by an earlier JOYPAD_MASK query for this port
          * (common in modern cores) or lazily on the first
          * individual button query (old-style cores).
          * This avoids up to 32 indirect joypad->button()/axis()
          * calls per port per frame. */
         input_driver_state_t *input_st = &input_driver_st;

         if (_port < MAX_USERS
               && !(input_st->frame_valid.joypad_cache & (1 << _port)))
         {
            int32_t cached = 0;
            if (joypad)
               cached |= input_joypad_port_state(joypad, joypad_info, _port);
            /* the keys and mouse buttons bound to them: the frontend's
             * own answer where the driver hands it the keys */
            if (input && input->keys_down)
               cached |= input_joypad_from_keys(input, data,
                  keyboard_mapping_blocked, _port,
                     RETRO_DEVICE_ID_JOYPAD_MASK);
            else if (input && input->input_state)
               cached |= input->input_state(
                     data, joypad, joypad_info, binds,
                     _port, RETRO_DEVICE_JOYPAD, 0,
                     RETRO_DEVICE_ID_JOYPAD_MASK);
            input_st->joypad_state_cache[_port]       = cached;
            input_st->frame_valid.joypad_cache        |= (1 << _port);
         }

         if (    _port < MAX_USERS
              && (input_st->joypad_state_cache[_port] & (1 << id)))
            return 1;

         /* Cache says not pressed; skip input->input_state() below
          * since the cache already incorporates it. */
         return 0;
      }
      else
      {
         /* Extended bind IDs (turbo, hold, meta keys) are not
          * covered by joypad->state(), so use the original
          * per-button dispatch path. */
         /* What is behind the bind was chosen when the binds last
          * changed - the port's own bind or its controller's profile's
          * - and is read from there: neither table is looked at. Only
          * a read by another controller than the port's own, which the
          * choice was not made for, makes it here as it always was. */
         const input_port_pads_t *pads =
               (   id < RARCH_BIND_LIST_END && _port < MAX_USERS
                && (const void*)binds == (const void*)input_config_binds)
            ? input_port_pads_for(_port, joypad_info) : NULL;
         uint32_t joykey               = NO_BTN;
         uint32_t joyaxis              = AXIS_NONE;
         bool usable                   = false;

         if (pads)
         {
            if (pads->pad_ok[id >> 5] & (1u << (id & 31)))
            {
               joykey  = pads->key[id];
               joyaxis = pads->axis[id];
               usable  = true;
            }
         }
         else if (RETRO_KEYBIND_VALID(INPUT_CONFIG_BIND(_port, id)))
         {
            joykey  = (INPUT_CONFIG_BIND(_port, id)->joykey != NO_BTN)
               ? INPUT_CONFIG_BIND(_port, id)->joykey
               : joypad_info->auto_binds[id].joykey;
            joyaxis = (INPUT_CONFIG_BIND(_port, id)->joyaxis != AXIS_NONE)
               ? INPUT_CONFIG_BIND(_port, id)->joyaxis
               : joypad_info->auto_binds[id].joyaxis;
            usable  = true;
         }

         if (usable)
         {
            uint16_t port                  = joypad_info->joy_idx;
            float axis_threshold           = joypad_info->axis_threshold;
            float inv_0x8000               = INV_0x8000;

            if (joypad)
            {
               if ((uint16_t)joykey != NO_BTN && joypad->button(
                        port, (uint16_t)joykey))
                  return 1;
               if (joyaxis != AXIS_NONE &&
                     ((float)abs(joypad->axis(port, (uint32_t)joyaxis))
                      * inv_0x8000) > axis_threshold)
                  return 1;
            }
         }
      }
   }
   else if (device == RETRO_DEVICE_KEYBOARD)
   {
      /* Always ignore null key. */
      if (id == RETROK_UNKNOWN)
         return ret;
   }

   {
      int16_t held;
      /* the pointer frame answers for none of these */
      if (     device != RETRO_DEVICE_JOYPAD
            && device != RETRO_DEVICE_ANALOG
            && device != RETRO_DEVICE_KEYBOARD
            && input_pointer_frame_read(_port, device, idx, id, &held))
         ret |= held;
      else if (  device == RETRO_DEVICE_JOYPAD && binds
              && input && input->keys_down && _port < MAX_USERS)
         ret |= input_joypad_from_keys(input, data,
                  keyboard_mapping_blocked, _port, id);
      else if (  device == RETRO_DEVICE_ANALOG && binds
              && input && input->keys_down && _port < MAX_USERS)
         ret |= input_analog_from_keys(input, data, _port, idx, id);
      else if (  device == RETRO_DEVICE_LIGHTGUN && binds
              && input && input->keys_down && _port < MAX_USERS
              && (  (input_pointers.flags & INPUT_POINTERS_GUN_BUTTONS_BOUND)
                 || input->bind_mouse_buttons)
              && input_gun_button_from_binds(input, data, joypad,
                 joypad_info, binds[_port], keyboard_mapping_blocked,
                 _port, id, &held))
         ret |= held;
      else if (input && input->input_state)
         ret |= input->input_state(
               data,
               joypad,
               joypad_info,
               binds,
               _port,
               device,
               idx,
               id);
   }

   /* Populate the per-port joypad cache from the MASK result so that
    * subsequent individual button queries (from hybrid or old-style
    * cores) can be served from cache without a second joypad->state()
    * call.  This is a no-op when the cache is already valid (i.e.
    * individual queries ran before the first MASK query). */
   if (    device == RETRO_DEVICE_JOYPAD
        && id     == RETRO_DEVICE_ID_JOYPAD_MASK
        && _port  <  MAX_USERS)
   {
      input_driver_state_t *input_st = &input_driver_st;
      if (!(input_st->frame_valid.joypad_cache & (1 << _port)))
      {
         input_st->joypad_state_cache[_port]       = ret;
         input_st->frame_valid.joypad_cache        |= (1 << _port);
      }
   }

   return ret;
}

/* The same RetroPad bit can be held by two devices. Keep their edges
 * distinct for the menu, but deliver and cache the usual combined mask.
 * The port's resolved pad already skips a driver with no binds. */
static INLINE int32_t input_port_button_mask(input_driver_t *input,
      void *data, const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info, bool blocked, unsigned port,
      uint32_t *sources)
{
   const input_port_keys_t *k = input_port_keys_get(input, data, port);
   input_driver_state_t *st = &input_driver_st;
   uint16_t keys = blocked ? 0 : k->pad_keys;
   int16_t pad = (joypad && k->pad_any16)
         ? input_joypad_port_state(joypad, joypad_info, port) : 0;
   int32_t ret = pad | keys;
   if (sources)
      *sources = (uint16_t)pad | ((uint32_t)keys << 16);
   if (k->pad_mbuttons)
      ret |= input_pad_mouse_mask(k, port);
   if (!(st->frame_valid.joypad_cache & (1u << port)))
   {
      st->joypad_state_cache[port] = ret;
      st->frame_valid.joypad_cache |= 1u << port;
   }
   return ret;
}

/* A read of a device through the binds. Ahead of the work above, and
 * inline where it is asked:
 *
 * a hotkey, or any bind past the RetroPad's sixteen, that no pad is
 * bound to. A key and a mouse button are all that can hold it, and
 * what the port's keys and mouse hold is already in hand, so it is a
 * test of a bit or two. Most hotkeys are this, and each was a call
 * into the work above - a dozen arguments, both pad drivers' binds
 * walked to find nothing - sixty-odd times a frame. Where the driver
 * gives the frontend its keys; another driver is asked as before. */
static INLINE int32_t input_state_wrap(

      input_driver_t *input,
      void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      bool keyboard_mapping_blocked,
      unsigned _port,
      unsigned device,
      unsigned idx,
      unsigned id)
{
   if (     binds && device == RETRO_DEVICE_JOYPAD
         && id >= RARCH_FIRST_CUSTOM_BIND && id < RARCH_BIND_LIST_END
         && input && input->keys_down && _port < MAX_USERS)
   {
      const input_port_keys_t *k = input_port_keys_get(input, data, _port);
      uint32_t bit               = (1u << (id & 31));
      /* no controller has a pad behind it; or one has, and the port's
       * own - which this read goes by - has not */
      if (     !(k->has_pad[id >> 5] & bit)
            || input_port_pad_not_behind(_port, joypad_info, id))
      {
         if (     (k->key_down[id >> 5] & bit)
               && (id == RARCH_GAME_FOCUS_TOGGLE || !keyboard_mapping_blocked))
            return 1;
         if (     (k->has_mbutton[id >> 5] & bit)
               && input_bind_mouse_button_down(k, _port, k->mbutton[id]))
            return 1;
         return 0;
      }
   }
   else if (binds && device == RETRO_DEVICE_JOYPAD
         && id == RETRO_DEVICE_ID_JOYPAD_MASK
         && input && input->keys_down && _port < MAX_USERS)
      return input_port_button_mask(input, data, joypad, joypad_info,
            keyboard_mapping_blocked, _port, NULL);
   return input_state_wrap_slow(input, data, joypad,          joypad_info, binds, keyboard_mapping_blocked,
         _port, device, idx, id);
}

/* A pad axis's value, as read, through the deadzone and the
 * sensitivity. Apart from the read, so that an axis already read - for
 * the stick's magnitude - is not read again for this. */
static int16_t input_joypad_axis_scaled(
      float input_analog_deadzone,
      float input_analog_sensitivity,
      int16_t val, float normal_mag)
{
   if (input_analog_deadzone)
   {
      /* If below deadzone, short-circuit immediately */
      if (normal_mag <= input_analog_deadzone)
         return 0;

      /* Radial scaled deadzone: the axis as a share of the stick's
       * whole tilt (val / normal_mag), times how far past the deadzone
       * that tilt is, rescaled to the rest of the way - so that the
       * stick's tilt past the deadzone goes from nothing to full in a
       * straight line, its direction kept. A magnitude over 1 - a
       * square gate's corner - is not divided by: the axis is full
       * already. (Taken as 1 under 1 and 1 / normal_mag over it, the
       * other way round, this gave tilt times the rescaled tilt: half
       * a tilt with a deadzone of 0.2 came to 0.19, not 0.375.) */
      {
         float inv_mag   = (normal_mag > 1.0f) ? 1.0f : (1.0f / normal_mag);
         float dz_scale  = (normal_mag - input_analog_deadzone)
                         / (1.0f - input_analog_deadzone);
         if (dz_scale > 1.0f) dz_scale = 1.0f;
         val = (int16_t)((float)val * inv_mag * dz_scale);
      }
   }

   if (input_analog_sensitivity != 1.0f)
   {
      /* Fused: scale = sensitivity / 0x7fff; new_val = val * scale * 0x7fff
       * reduces to val * sensitivity, with clamp */
      int new_val = (int)((float)val * input_analog_sensitivity);
      if (new_val > 0x7fff)
         return 0x7fff;
      if (new_val < -0x7fff)
         return -0x7fff;
      return (int16_t)new_val;
   }

   return val;
}

/* A stick's axis through the deadzone, the outer deadzone, the
 * anti-deadzone and the sensitivity. The tilt past the deadzone is
 * rescaled to the way up to the outer deadzone's edge - a tilt beyond
 * it is full - and then, with an anti-deadzone, to start at that share
 * of full: so that a core with a deadzone of its own sees movement as
 * soon as the stick leaves this one. With none of the three set the
 * port's deadzone is 0 (input_driver_deadzones_refresh()) and none of
 * this is reached; with only the outer or the anti one set it is a
 * deadzone of a millionth, to reach it. */
/* (the shaped half, out of line: reached only with a deadzone or the
 * shaping the port's deadzone stands in for) */
INPUT_NOINLINE static int16_t input_stick_axis_shaped(unsigned port,
      float input_analog_deadzone,
      float input_analog_sensitivity,
      int16_t val, float normal_mag)
{
   float outer, anti, k, inv_mag;
   if (normal_mag <= input_analog_deadzone)
      return 0;
   outer   = input_driver_st.stick_outer[port];
   anti    = input_driver_st.stick_anti[port];
   inv_mag = (normal_mag > 1.0f) ? 1.0f : (1.0f / normal_mag);
   /* (a deadzone reaching the outer one's edge leaves no way between
    * them: past it is full) */
   k       = ((1.0f - outer) - input_analog_deadzone > 0.001f)
           ? (normal_mag - input_analog_deadzone)
             / ((1.0f - outer) - input_analog_deadzone)
           : 1.0f;
   if (k > 1.0f)
      k = 1.0f;
   /* the response curve: the tilt to a power - over 1 finer near the
    * centre, under 1 quicker off it - before the anti-deadzone lifts
    * where it starts */
   if (input_driver_st.stick_curve[port] != 1.0f)
      k = powf(k, input_driver_st.stick_curve[port]);
   if (anti)
      k = anti + k * (1.0f - anti);
   val = (int16_t)((float)val * inv_mag * k);

   if (input_analog_sensitivity != 1.0f)
   {
      int new_val = (int)((float)val * input_analog_sensitivity);
      if (new_val > 0x7fff)
         return 0x7fff;
      if (new_val < -0x7fff)
         return -0x7fff;
      return (int16_t)new_val;
   }
   return val;
}

static INLINE int16_t input_stick_axis_scaled(unsigned port,
      float input_analog_deadzone,
      float input_analog_sensitivity,
      int16_t val, float normal_mag)
{
   if (input_analog_deadzone)
      return input_stick_axis_shaped(port, input_analog_deadzone,
            input_analog_sensitivity, val, normal_mag);

   if (input_analog_sensitivity != 1.0f)
   {
      int new_val = (int)((float)val * input_analog_sensitivity);
      if (new_val > 0x7fff)
         return 0x7fff;
      if (new_val < -0x7fff)
         return -0x7fff;
      return (int16_t)new_val;
   }

   return val;
}

static int16_t input_joypad_axis(unsigned user,
      float input_analog_deadzone,
      float input_analog_sensitivity,
      const input_device_driver_t *drv,
      unsigned port, uint32_t joyaxis, float normal_mag)
{
   return input_stick_axis_scaled(user, input_analog_deadzone,
         input_analog_sensitivity,
         ((joyaxis != AXIS_NONE) && drv && drv->axis)
            ? drv->axis(port, joyaxis) : 0,
         normal_mag);
}

/* What each "stick drives the D-pad" mode comes to. The modes keep the
 * numbers the settings files have for them, so nothing can be read off
 * the number itself; this says it once, where five switches said it:
 *   bits 0-1  the sticks the mode takes for the D-pad (bit 0 the left
 *             stick, bit 1 the right) - a taken stick reads as nothing
 *             as a stick;
 *   bit 2     forced: it stays on when the core has asked for analog
 *             input, where a plain mode gives way;
 *   bits 4-7  the mode it acts as: a forced mode acts as its plain one. */
#define INPUT_DPAD_MODE(acts_as, sticks, forced) \
   (uint8_t)(((acts_as) << 4) | ((forced) << 2) | (sticks))
static const uint8_t input_analog_dpad_modes[ANALOG_DPAD_LAST] = {
   INPUT_DPAD_MODE(ANALOG_DPAD_NONE,      0, 0),   /* NONE */
   INPUT_DPAD_MODE(ANALOG_DPAD_LSTICK,    1, 0),   /* LSTICK */
   INPUT_DPAD_MODE(ANALOG_DPAD_RSTICK,    2, 0),   /* RSTICK */
   INPUT_DPAD_MODE(ANALOG_DPAD_LSTICK,    1, 1),   /* LSTICK_FORCED */
   INPUT_DPAD_MODE(ANALOG_DPAD_RSTICK,    2, 1),   /* RSTICK_FORCED */
   INPUT_DPAD_MODE(ANALOG_DPAD_LRSTICK,   3, 0),   /* LRSTICK */
   INPUT_DPAD_MODE(ANALOG_DPAD_TWINSTICK, 3, 0),   /* TWINSTICK */
   INPUT_DPAD_MODE(ANALOG_DPAD_LRSTICK,   3, 1),   /* LRSTICK_FORCED */
   INPUT_DPAD_MODE(ANALOG_DPAD_TWINSTICK, 3, 1)    /* TWINSTICK_FORCED */
};

/* The rows above are in the modes' own order: held at compile time. */
typedef char input_analog_dpad_modes_in_order[(
         ANALOG_DPAD_NONE == 0             && ANALOG_DPAD_LSTICK == 1
      && ANALOG_DPAD_RSTICK == 2           && ANALOG_DPAD_LSTICK_FORCED == 3
      && ANALOG_DPAD_RSTICK_FORCED == 4    && ANALOG_DPAD_LRSTICK == 5
      && ANALOG_DPAD_TWINSTICK == 6        && ANALOG_DPAD_LRSTICK_FORCED == 7
      && ANALOG_DPAD_TWINSTICK_FORCED == 8 && ANALOG_DPAD_LAST == 9) ? 1 : -1];

/* The mode in effect for a port: a plain mode gives way to NONE when
 * the core has asked for analog input, a forced one acts as its plain
 * one whatever the core asked. */
static INLINE unsigned input_analog_dpad_mode_in_effect(unsigned mode,
      bool analog_requested)
{
   unsigned m;
   if (mode >= ANALOG_DPAD_LAST)
      return mode;
   m = input_analog_dpad_modes[mode];
   if (m & 4)
      return m >> 4;
   return (analog_requested && (m & 3)) ? (unsigned)ANALOG_DPAD_NONE : mode;
}

/* Whether a mode in effect has taken stick @idx for the D-pad. */
#define INPUT_ANALOG_DPAD_TAKES_STICK(mode, idx) \
   (   (mode) < ANALOG_DPAD_LAST && (idx) <= RETRO_DEVICE_INDEX_ANALOG_RIGHT \
    && !(input_analog_dpad_modes[mode] & 4) \
    && ((input_analog_dpad_modes[mode] >> (idx)) & 1))

/* A pad button for an analog button's read: a bit of the frame's copy
 * where the read goes through it, without the call. */
static INLINE bool input_analog_button_key(
      const input_device_driver_t *drv, uint16_t pad, uint16_t key)
{
   if (key == NO_BTN)
      return false;
   if (     drv == &input_snapshot_bridge.adapter
         && pad < MAX_USERS && key < 256 && !GET_HAT_DIR(key))
      return BIT256_GET(input_snapshot_view(pad)->buttons, key) != 0;
   return drv->button(pad, key) != 0;
}

/**
 * input_joypad_analog_button:
 * @drv                     : Input device driver handle.
 * @port                    : User number.
 * @idx                     : Analog key index.
 *                            E.g.:
 *                            - RETRO_DEVICE_INDEX_ANALOG_LEFT
 *                            - RETRO_DEVICE_INDEX_ANALOG_RIGHT
 * @ident                   : Analog key identifier.
 *                            E.g.:
 *                            - RETRO_DEVICE_ID_ANALOG_X
 *                            - RETRO_DEVICE_ID_ANALOG_Y
 * @binds                   : Binds of user.
 *
 * Gets analog value of analog key identifiers @idx and @ident
 * from user with number @port with provided keybinds (@binds).
 *
 * Returns: analog value on success, otherwise 0.
 **/
/* An analog button - a trigger, a pressure-sensitive face button - as
 * the core is given it: through the trigger deadzone, on its own
 * travel, and the sensitivity. A trigger learned to rest at the far
 * end goes from there. */
static int16_t input_joypad_analog_button(unsigned port,
      float trigger_deadzone,
      float input_analog_sensitivity,
      const input_device_driver_t *drv,
      rarch_joypad_info_t *joypad_info,
      unsigned ident,
      const struct retro_keybind *bind)
{
   int16_t res      = 0;
   float normal_mag = 0.0f;
   uint16_t joy_idx = joypad_info->joy_idx;
   uint32_t axis    = (bind->joyaxis == AXIS_NONE)
      ? joypad_info->auto_binds[ident].joyaxis
      : bind->joyaxis;

   /* The joypad driver pointer can be NULL for the duration of a
    * driver teardown/reinit cycle - video_driver_free_internal()
    * clears primary_joypad before the joypad is recreated by
    * input_driver_init_joypads(). input_joypad_axis() already
    * guards against this, but the digital button fallback paths
    * below dereference drv directly. */
   if (!drv)
      return 0;

   /* Early exit for digital-only buttons: if neither the user bind
    * nor the autoconfig bind has an analog axis, this button has no
    * analog capability. Skip the input_joypad_axis() call and
    * deadzone magnitude computation entirely — go straight to the
    * digital button fallback. Saves one drv->axis() indirect call
    * plus float math per pressed digital button in the remap loop. */
   if (axis == AXIS_NONE)
   {
      uint16_t key = (bind->joykey == NO_BTN)
         ? joypad_info->auto_binds[ident].joykey
         : bind->joykey;

      if (input_analog_button_key(drv, joy_idx, key))
         return 0x7fff;
      return 0;
   }

   /* One read of the axis: its pull - from the far end for a trigger
    * learned to rest there - as a magnitude, through the deadzone on
    * its own travel. (With a deadzone the axis was read twice, once
    * for the magnitude; and a trigger at rest at the far end skipped
    * the deadzone and the sensitivity.) */
   {
      int pull;
      if (     (ident == RETRO_DEVICE_ID_JOYPAD_L2 || ident == RETRO_DEVICE_ID_JOYPAD_R2)
            && input_trigger_rests_far(joy_idx, axis)
            && config_get_ptr()->bools.input_player_trigger_full_range[port])
         pull = input_trigger_pull(drv, joy_idx, axis);
      else
      {
         int16_t raw = drv->axis ? drv->axis(joy_idx, axis) : 0;
         /* Manual abs avoids fabs() float-to-int rounding ambiguity */
         pull        = (raw < 0) ? -raw : raw;
      }
      if (pull > 0x7fff)
         pull = 0x7fff;
      normal_mag = (float)pull * INV_0x7fff;
      res        = input_joypad_axis_scaled(trigger_deadzone,
            input_analog_sensitivity, (int16_t)pull, normal_mag);
      if (res < 0)
         res = -res;
   }

   /* Only a zero raw pull may use the digital fallback. */
   if (normal_mag == 0.0f)
   {
      uint16_t key = (bind->joykey == NO_BTN)
         ? joypad_info->auto_binds[ident].joykey
         : bind->joykey;

      if (input_analog_button_key(drv, joy_idx, key))
         return 0x7fff;
      return 0;
   }

   return res;
}

/* What is behind a stick's four binds - x+, x-, y+, y- - as its two
 * readers want it. They asked the binds' records each read: six times
 * whether a bind is usable, each one's key and whether the keyboard
 * has it down, and for each pad axis and button the choice between the
 * port's own bind and its controller's profile's. It is all kept
 * already: whether the stick is usable and which of its keys are down
 * with the port's keys, what the pad has behind each bind with the
 * port's resolved set. */
typedef struct
{
   uint32_t axis[4];    /* the pad's axis behind each, or AXIS_NONE */
   uint16_t button[4];  /* the pad's button behind each, or NO_BTN */
   uint8_t  keys;       /* bit n: the n-th's key is down */
} input_stick_src_t;

/* ... for an input driver that does not say which of a list of keys
 * are down (keys_down): nothing is kept of its keys, so the binds'
 * records are read as they always were, and the keyboard asked a key
 * at a time. Off the path of the drivers that do. */
INPUT_NOINLINE static bool input_stick_src_from_binds(
      rarch_joypad_info_t *joypad_info,
      const struct retro_keybind *binds, unsigned id_stick,
      input_stick_src_t *src)
{
   unsigned i;
   input_driver_state_t *input_st    = &input_driver_st;
   const struct retro_keybind *stick = &binds[id_stick];

   if (     !RETRO_KEYBIND_VALID(&stick[0]) || !RETRO_KEYBIND_VALID(&stick[1])
         || !RETRO_KEYBIND_VALID(&stick[2]) || !RETRO_KEYBIND_VALID(&stick[3]))
      return false;

   src->keys = 0;
   for (i = 0; i < 4; i++)
   {
      unsigned key   = RETRO_KEYBIND_KEY(&stick[i]);
      if (key && input_state_wrap(
               input_st->current_driver,
               input_st->current_data,
               input_st->primary_joypad,
               joypad_info,
               (const retro_keybind_set *)input_config_binds,
               !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED),
               0, RETRO_DEVICE_KEYBOARD, 0, key))
         src->keys  |= (uint8_t)(1u << i);
      src->axis[i]   = (stick[i].joyaxis == AXIS_NONE)
         ? joypad_info->auto_binds[id_stick + i].joyaxis
         : stick[i].joyaxis;
      src->button[i] = (stick[i].joykey == NO_BTN)
         ? joypad_info->auto_binds[id_stick + i].joykey
         : stick[i].joykey;
   }
   return true;
}

/* False if the stick is not to be read: one of its binds is not
 * usable. */
static INLINE bool input_stick_src(unsigned port, unsigned idx,
      rarch_joypad_info_t *joypad_info,
      const struct retro_keybind *binds, input_stick_src_t *src)
{
   unsigned i;
   input_driver_state_t *input_st = &input_driver_st;
   unsigned id_stick              = INPUT_ANALOG_AXIS_BIND(idx,
         RETRO_DEVICE_ID_ANALOG_X);
   const input_port_keys_t *k;
   const input_port_pads_t *pads;

   /* between input drivers: nothing has been polled to read */
   if (!input_st->current_driver)
      return false;
   if (!input_st->current_driver->keys_down)
      return input_stick_src_from_binds(joypad_info, binds, id_stick, src);

   k = input_port_keys_get(
         input_st->current_driver, input_st->current_data, port);
   if (!((k->stick_ok >> idx) & 1))
      return false;

   /* the keys: down or not as of this poll, whatever the keyboard is
    * being kept for - a stick's keys were read past that before too */
   src->keys = (uint8_t)((k->key_down[0] >> id_stick) & 0xf);

   if (!((k->has_pad[0] >> id_stick) & 0xf))
   {
      /* no controller's pad could be behind any of the four - no
       * controller at all, most of the time: nothing is made for the
       * port to find that out */
      for (i = 0; i < 4; i++)
      {
         src->axis[i]   = AXIS_NONE;
         src->button[i] = NO_BTN;
      }
   }
   else if ((pads = input_port_pads_for(port, joypad_info)))
   {
      for (i = 0; i < 4; i++)
      {
         if ((pads->has_pad[0] >> (id_stick + i)) & 1)
         {
            src->axis[i]   = pads->axis[id_stick + i];
            src->button[i] = pads->key[id_stick + i];
         }
         else
         {
            src->axis[i]   = AXIS_NONE;
            src->button[i] = NO_BTN;
         }
      }
   }
   else
   {
      /* read by another controller than the port's own: from the
       * binds, and that controller's profile */
      const struct retro_keybind *stick = &binds[id_stick];
      for (i = 0; i < 4; i++)
      {
         src->axis[i]   = (stick[i].joyaxis == AXIS_NONE)
            ? joypad_info->auto_binds[id_stick + i].joyaxis
            : stick[i].joyaxis;
         src->button[i] = (stick[i].joykey == NO_BTN)
            ? joypad_info->auto_binds[id_stick + i].joykey
            : stick[i].joykey;
      }
   }
   return true;
}

static int16_t input_joypad_analog_axis(
      unsigned input_analog_dpad_mode,
      float input_analog_deadzone,
      float input_analog_sensitivity,
      const input_device_driver_t *drv,
      rarch_joypad_info_t *joypad_info,
      unsigned port,
      unsigned idx,
      unsigned ident,
      const struct retro_keybind *binds)
{
   int16_t res                              = 0;
   /* Analog sticks. Either RETRO_DEVICE_INDEX_ANALOG_LEFT
    * or RETRO_DEVICE_INDEX_ANALOG_RIGHT */
   unsigned a;                         /* the axis's + in the stick's four; its - is the next */
   input_stick_src_t src;              /* [0] x+, [1] x-, [2] y+, [3] y- */

   /* See input_joypad_analog_button() - drv is NULL while the
    * joypad driver is being torn down and reinitialised. */
   if (!drv)
      return 0;

   /* a stick the mode has taken for the D-pad reads as nothing */
   if (INPUT_ANALOG_DPAD_TAKES_STICK(input_analog_dpad_mode, idx))
      return 0;

   /* Not a stick's axis: it has no binds. (The first bind stood in
    * for both ways and both axes before, which came to nothing.) */
   if (!INPUT_ANALOG_AXIS_IS_STICK(idx, ident))
      return 0;

   a = (ident == RETRO_DEVICE_ID_ANALOG_Y) ? 2 : 0;

   if (!input_stick_src(port, idx, joypad_info, binds, &src))
      return 0;

   /* Keyboard bind priority */
   if (src.keys & (1u << a))
      res  = 0x7fff;
   if (src.keys & (2u << a))
      res += -0x7fff;
   if (res)
      return res;

   {
      uint32_t axis_minus         = src.axis[a + 1];
      uint32_t axis_plus          = src.axis[a];
      float normal_mag            = 0.0f;

      /* normalized magnitude of stick actuation, needed for scaled
       * radial deadzone */
      if (input_analog_deadzone)
      {
         float x                  = 0.0f;
         float y                  = 0.0f;
         float mag_sq;
         uint32_t x_axis_minus    = src.axis[1];
         uint32_t x_axis_plus     = src.axis[0];
         uint32_t y_axis_minus    = src.axis[3];
         uint32_t y_axis_plus     = src.axis[2];
         /* normalized magnitude for radial scaled analog deadzone */
         if (x_axis_plus != AXIS_NONE && drv->axis)
            x                     = drv->axis(
                  joypad_info->joy_idx, x_axis_plus);
         if (x_axis_minus != AXIS_NONE && drv->axis)
            x                    += drv->axis(joypad_info->joy_idx,
                  x_axis_minus);
         if (y_axis_plus != AXIS_NONE && drv->axis)
            y                     = drv->axis(
                  joypad_info->joy_idx, y_axis_plus);
         if (y_axis_minus != AXIS_NONE && drv->axis)
            y                    += drv->axis(
                  joypad_info->joy_idx, y_axis_minus);

         /* Use squared magnitude to avoid sqrtf when possible.
          * dz_sq is the squared deadzone threshold in raw axis units.
          * If mag_sq <= dz_sq, the stick is inside the deadzone
          * and input_joypad_axis() will return 0 without needing
          * the actual magnitude. Only compute sqrtf when we're in
          * the rescaling region (between deadzone and full tilt). */
         mag_sq = x * x + y * y;
         {
            float dz_raw = input_analog_deadzone * 0x7fff;
            float dz_sq  = dz_raw * dz_raw;
            if (mag_sq <= dz_sq)
               normal_mag = 0.0f; /* Will trigger early-exit in input_joypad_axis */
            else
               normal_mag = INV_0x7fff * sqrtf(mag_sq);
         }
      }

      res           = abs(
            input_joypad_axis(port,
               input_analog_deadzone,
               input_analog_sensitivity,
               drv, joypad_info->joy_idx,
               axis_plus, normal_mag));
      res          -= abs(
            input_joypad_axis(port,
               input_analog_deadzone,
               input_analog_sensitivity,
               drv, joypad_info->joy_idx,
               axis_minus, normal_mag));
   }

   if (res == 0)
   {
      uint16_t key_minus    = src.button[a + 1];
      uint16_t key_plus     = src.button[a];
      /* A stick at rest comes here every read, and with no button
       * bound to its directions - the usual case - the pad was asked
       * whether "no button" is down, each way, each axis. It is not a
       * button, and is not asked about. */
      if (key_plus != NO_BTN && drv->button && drv->button(joypad_info->joy_idx, key_plus))
         res  = 0x7fff;
      if (key_minus != NO_BTN && drv->button && drv->button(joypad_info->joy_idx, key_minus))
         res += -0x7fff;
   }

   return res;
}

/**
 * input_joypad_analog_stick:
 *
 * Processes both X and Y axes of a single analog stick together,
 * computing the radial deadzone magnitude only once. This avoids
 * the redundant drv->axis() calls and sqrtf() that occur when
 * input_joypad_analog_axis() is called separately for X and Y.
 *
 * @param input_analog_dpad_mode Analog-to-dpad mode for this port
 * @param input_analog_deadzone  Deadzone threshold (0.0 = disabled)
 * @param input_analog_sensitivity Sensitivity multiplier
 * @param drv                    Joypad driver
 * @param joypad_info            Joypad info (joy_idx, auto_binds, threshold)
 * @param idx                    Stick index (ANALOG_LEFT or ANALOG_RIGHT)
 * @param binds                  Keybinds for this port
 * @param out_x                  Output: X axis value
 * @param out_y                  Output: Y axis value
 *
 * @return true if the stick was processed, false if skipped (dpad mode)
 */
INPUT_NOINLINE static bool input_joypad_analog_stick(
      unsigned input_analog_dpad_mode,
      float input_analog_deadzone,
      float input_analog_sensitivity,
      const input_device_driver_t *drv,
      rarch_joypad_info_t *joypad_info,
      unsigned port,
      unsigned idx,
      const struct retro_keybind *binds,
      int16_t *out_x, int16_t *out_y, int16_t *raw)
{
   input_stick_src_t src;              /* [0] x+, [1] x-, [2] y+, [3] y- */
   float normal_mag                = 0.0f;

   *out_x = 0;
   *out_y = 0;

   /* See input_joypad_analog_button() - drv is NULL while the
    * joypad driver is being torn down and reinitialised. */
   if (!drv)
      return false;

   /* a stick the mode has taken for the D-pad reads as nothing */
   if (INPUT_ANALOG_DPAD_TAKES_STICK(input_analog_dpad_mode, idx))
      return false;

   /* a stick's four binds are in a row from its x */
   if (idx > RETRO_DEVICE_INDEX_ANALOG_RIGHT)
      return false;

   if (!input_stick_src(port, idx, joypad_info, binds, &src))
      return false;

   /* Keyboard bind priority */
   if (src.keys & 1)
      *out_x  = 0x7fff;
   if (src.keys & 2)
      *out_x += -0x7fff;
   if (src.keys & 4)
      *out_y  = 0x7fff;
   if (src.keys & 8)
      *out_y += -0x7fff;

   /* If keyboard produced results for both axes, we're done */
   if (*out_x && *out_y)
      return true;

   {
      uint32_t x_axis_minus = src.axis[1];
      uint32_t x_axis_plus  = src.axis[0];
      uint32_t y_axis_minus = src.axis[3];
      uint32_t y_axis_plus  = src.axis[2];

      /* The stick's four pad axes, each read once: for the magnitude
       * where there is a deadzone, and for the axis itself. An axis the
       * keys have answered is not read unless the magnitude wants it. */
      bool    need_x = input_analog_deadzone || !*out_x;
      bool    need_y = input_analog_deadzone || !*out_y;

      int16_t raw_x_plus  = (need_x && x_axis_plus  != AXIS_NONE && drv->axis)
         ? drv->axis(joypad_info->joy_idx, x_axis_plus)  : 0;
      int16_t raw_x_minus = (need_x && x_axis_minus != AXIS_NONE && drv->axis)
         ? drv->axis(joypad_info->joy_idx, x_axis_minus) : 0;
      int16_t raw_y_plus  = (need_y && y_axis_plus  != AXIS_NONE && drv->axis)
         ? drv->axis(joypad_info->joy_idx, y_axis_plus)  : 0;
      int16_t raw_y_minus = (need_y && y_axis_minus != AXIS_NONE && drv->axis)
         ? drv->axis(joypad_info->joy_idx, y_axis_minus) : 0;

      if (raw)
      {
         raw[0] = abs(raw_x_plus) - abs(raw_x_minus);
         raw[1] = abs(raw_y_plus) - abs(raw_y_minus);
      }

      /* Compute radial magnitude ONCE for this stick */
      if (input_analog_deadzone)
      {
         float x    = (float)raw_x_plus;
         float y    = (float)raw_y_plus;
         float mag_sq;

         x     += raw_x_minus;
         y     += raw_y_minus;
         mag_sq = x * x + y * y;
         {
            float dz_raw = input_analog_deadzone * 0x7fff;
            float dz_sq  = dz_raw * dz_raw;
            if (mag_sq <= dz_sq)
               normal_mag = 0.0f;
            else
               normal_mag = INV_0x7fff * sqrtf(mag_sq);
         }
      }

      /* X axis — reuse cached normal_mag */
      if (!*out_x)
      {
         int16_t x_val;
         x_val  = abs(input_stick_axis_scaled(port,
               input_analog_deadzone, input_analog_sensitivity,
               raw_x_plus, normal_mag));
         x_val -= abs(input_stick_axis_scaled(port,
               input_analog_deadzone, input_analog_sensitivity,
               raw_x_minus, normal_mag));

         if (x_val == 0)
         {
            uint16_t key_minus = src.button[1];
            uint16_t key_plus  = src.button[0];
            if (key_plus != NO_BTN && drv->button && drv->button(joypad_info->joy_idx, key_plus))
               x_val  = 0x7fff;
            if (key_minus != NO_BTN && drv->button && drv->button(joypad_info->joy_idx, key_minus))
               x_val += -0x7fff;
         }
         *out_x = x_val;
      }

      /* Y axis — reuse same cached normal_mag */
      if (!*out_y)
      {
         int16_t y_val;
         y_val  = abs(input_stick_axis_scaled(port,
               input_analog_deadzone, input_analog_sensitivity,
               raw_y_plus, normal_mag));
         y_val -= abs(input_stick_axis_scaled(port,
               input_analog_deadzone, input_analog_sensitivity,
               raw_y_minus, normal_mag));

         if (y_val == 0)
         {
            uint16_t key_minus = src.button[3];
            uint16_t key_plus  = src.button[2];
            if (key_plus != NO_BTN && drv->button && drv->button(joypad_info->joy_idx, key_plus))
               y_val  = 0x7fff;
            if (key_minus != NO_BTN && drv->button && drv->button(joypad_info->joy_idx, key_minus))
               y_val += -0x7fff;
         }
         *out_y = y_val;
      }
   }

   return true;
}

/* The RetroPad buttons a port's sticks press in a stick-drives-the-
 * D-pad mode, worked out once a frame and kept for the frame: a core
 * that reads its pad a button at a time read every stick's every axis
 * again for each button - with a deadzone, six reads of the pad an
 * axis. The mode is kept with it: a read under another is made again. */
static uint16_t input_port_dpad_bits(input_driver_state_t *input_st,
      unsigned input_analog_dpad_mode,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      unsigned port,
      const struct retro_keybind *binds)
{
   uint16_t bits      = 0;
   uint16_t mine      = (uint16_t)(1u << port);
   int16_t ret_axis;
   uint8_t s;
   uint8_t a;
   float axis_thr     = joypad_info->axis_threshold;
   float inv_0x7fff   = INV_0x7fff;

   if (     (input_st->frame_valid.dpad & mine)
         && input_st->dpad_cache_mode[port] == input_analog_dpad_mode)
      return input_st->dpad_cache[port];

   for (s = RETRO_DEVICE_INDEX_ANALOG_LEFT; s <= RETRO_DEVICE_INDEX_ANALOG_RIGHT; s++)
   {
      int16_t xy[2];
      if (     (s == RETRO_DEVICE_INDEX_ANALOG_LEFT  && input_analog_dpad_mode == ANALOG_DPAD_RSTICK)
            || (s == RETRO_DEVICE_INDEX_ANALOG_RIGHT && input_analog_dpad_mode == ANALOG_DPAD_LSTICK))
         continue;

      /* the stick read whole: both axes from one read of the pad, as
       * input_joypad_analog_axis() reads them axis for axis - and as it
       * is tilted, not as it is shaped for the core: the threshold is
       * how far the stick is tilted, as it is for an axis bound to a
       * button and for the OpenXR controllers' D-pad. (Through the
       * deadzone, a deadzone of 0.3 put a threshold of 0.5 at a tilt of
       * 0.65, and an anti-deadzone pressed the D-pad at the deadzone's
       * edge.) */
      input_joypad_analog_stick(ANALOG_DPAD_NONE, 0.0f, 1.0f,
            joypad, joypad_info, port, s, binds, &xy[0], &xy[1], NULL);
      for (a = RETRO_DEVICE_ID_ANALOG_X; a <= RETRO_DEVICE_ID_ANALOG_Y; a++)
      {
         ret_axis = xy[a];

         if (ret_axis)
         {
            float norm  = (float)ret_axis * inv_0x7fff;
            int bit     = -1;

            if (a == RETRO_DEVICE_ID_ANALOG_Y && norm < -axis_thr)
            {
               if (input_analog_dpad_mode == ANALOG_DPAD_TWINSTICK && s == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
                  bit = RETRO_DEVICE_ID_JOYPAD_X;
               else
                  bit = RETRO_DEVICE_ID_JOYPAD_UP;
            }
            else if (a == RETRO_DEVICE_ID_ANALOG_Y && norm > axis_thr)
            {
               if (input_analog_dpad_mode == ANALOG_DPAD_TWINSTICK && s == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
                  bit = RETRO_DEVICE_ID_JOYPAD_B;
               else
                  bit = RETRO_DEVICE_ID_JOYPAD_DOWN;
            }

            if (a == RETRO_DEVICE_ID_ANALOG_X && norm < -axis_thr)
            {
               if (input_analog_dpad_mode == ANALOG_DPAD_TWINSTICK && s == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
                  bit = RETRO_DEVICE_ID_JOYPAD_Y;
               else
                  bit = RETRO_DEVICE_ID_JOYPAD_LEFT;
            }
            else if (a == RETRO_DEVICE_ID_ANALOG_X && norm > axis_thr)
            {
               if (input_analog_dpad_mode == ANALOG_DPAD_TWINSTICK && s == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
                  bit = RETRO_DEVICE_ID_JOYPAD_A;
               else
                  bit = RETRO_DEVICE_ID_JOYPAD_RIGHT;
            }

            if (bit > -1)
               bits |= (uint16_t)(1u << bit);
         }
      }
   }

   input_st->dpad_cache[port]       = bits;
   input_st->dpad_cache_mode[port]  = (uint8_t)input_analog_dpad_mode;
   input_st->frame_valid.dpad      |= mine;
   return bits;
}

/* A stick's axis for a port's core, out of one read of the whole stick
 * a frame.
 * What is read is what input_joypad_analog_axis() reads, axis for axis;
 * a core that asks for x and then y - they all do - has the second from
 * the first's read, and a core run more than once a frame has both. */
static int16_t input_port_stick_axis(input_driver_state_t *input_st,
      unsigned input_analog_dpad_mode,
      float input_analog_deadzone,
      float input_analog_sensitivity,
      const input_device_driver_t *drv,
      rarch_joypad_info_t *joypad_info,
      unsigned port, unsigned idx, unsigned ident,
      const struct retro_keybind *binds)
{
   unsigned slot;
   uint16_t bit;

   if (port >= MAX_USERS || !INPUT_ANALOG_AXIS_IS_STICK(idx, ident))
      return input_joypad_analog_axis(input_analog_dpad_mode,
            input_analog_deadzone, input_analog_sensitivity,
            drv, joypad_info, port, idx, ident, binds);

   slot = idx;
   bit  = (uint16_t)(1u << port);

   /* read under another mode - the core has just asked for analog
    * input for the first time, which a plain mode gives way to */
   if (input_st->stick_cache_mode[port] != input_analog_dpad_mode)
   {
      input_st->frame_valid.sticks[0]  &= ~bit;
      input_st->frame_valid.sticks[1]  &= ~bit;
      input_st->stick_cache_mode[port]  = (uint8_t)input_analog_dpad_mode;
   }

   if (!(input_st->frame_valid.sticks[slot] & bit))
   {
      int16_t x = 0;
      int16_t y = 0;
      input_joypad_analog_stick(input_analog_dpad_mode,
            input_analog_deadzone, input_analog_sensitivity,
            drv, joypad_info, port, idx, binds, &x, &y, NULL);
      input_st->stick_cache[port][slot][0]  = x;
      input_st->stick_cache[port][slot][1]  = y;
      input_st->frame_valid.sticks[slot]   |= bit;
   }
   return input_st->stick_cache[port][slot][ident];
}

/* Whether len bytes at s hold a Hebrew or Arabic lead byte */
static bool input_keyboard_text_rtl(const char *s, size_t len)
{
   const unsigned char *p   = (const unsigned char*)s;
   const unsigned char *end = p + len;
   for (; p < end; p++)
      if (*p - 0xD6u < 6)
         return true;
   return false;
}

/* Room for @len bytes at the cursor, with the @cut bytes before it
 * taken out in the same move - the text after the cursor is moved
 * once, by the difference, and not at all when they are the same.
 * Returns where the @len bytes go, for the caller to write; the line
 * already counts them. NULL if there is no room: nothing changes. */
static char *input_keyboard_line_room(struct input_keyboard_line *kb_line,
      size_t cut, size_t len)
{
   char  *dst;
   size_t new_size;

   if (kb_line->select_all)
      cut      = 0;
   if (cut > kb_line->ptr)
      return NULL;
   new_size    = kb_line->select_all ? len : kb_line->size - cut + len;

   /* Overflow guard */
   if (new_size < len)
      return NULL;

   /* A native keyboard's buffer cannot grow or move under it */
   if (new_size > kb_line->capacity && kb_line->fixed)
      return NULL;

   /* Grow buffer with exponential strategy if needed */
   if (new_size > kb_line->capacity)
   {
      /* At least double the current capacity, with a minimum of 64 */
      size_t new_cap = kb_line->capacity ? kb_line->capacity * 2 : 64;
      char *newbuf;

      while (new_cap < new_size)
         new_cap *= 2;

      /* +1 for NUL terminator */
      newbuf = (char*)realloc(kb_line->buffer, new_cap + 1);
      if (!newbuf)
         return NULL;

      kb_line->buffer   = newbuf;
      kb_line->capacity = new_cap;
   }

   if (!kb_line->buffer)
      return NULL;

   if (kb_line->select_all)
   {
      kb_line->ptr        = 0;
      kb_line->size       = 0;
      kb_line->select_all = false;
      kb_line->rtl        = false;
   }

   dst = kb_line->buffer + kb_line->ptr - cut;
   if (len != cut)
      memmove(dst + len, kb_line->buffer + kb_line->ptr,
            kb_line->size - kb_line->ptr);
   kb_line->ptr   = kb_line->ptr - cut + len;
   kb_line->size  = new_size;
   kb_line->buffer[kb_line->size] = '\0';
   return dst;
}

void input_keyboard_line_append(struct input_keyboard_line *kb_line,
      const char *word, size_t len)
{
   char *dst = input_keyboard_line_room(kb_line, 0, len);
   if (!dst)
      return;
   if (!kb_line->rtl)
      kb_line->rtl = input_keyboard_text_rtl(word, len);
   memcpy(dst, word, len);
}

void input_keyboard_line_clear(input_driver_state_t *input_st)
{
   if (input_st->keyboard_line.buffer)
      free(input_st->keyboard_line.buffer);
   input_st->keyboard_line.buffer       = NULL;
   input_st->keyboard_line.ptr          = 0;
   input_st->keyboard_line.size         = 0;
   input_st->keyboard_line.capacity     = 0;
   input_st->keyboard_line.select_all   = false;
   input_st->keyboard_line.fixed        = false;
   input_st->keyboard_line.rtl          = false;
}

/* A line of text has been opened, or closed. This is the one place the
 * platform is told, whoever opened it and whatever types into it.
 *
 * Windows takes the IME away from its window except while a line is
 * open (win32_text_entry()). The other platforms still find out their
 * own ways - Android and iOS are called from the menu, SDL3 and the
 * Vita look every poll - and are to be told from here as well. */
static void input_text_entry_changed(bool active)
{
#ifdef HAVE_OVERLAY
   if (input_driver_st.overlay_ptr)
      input_driver_st.overlay_ptr->edit_repeat_key = 0;
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   win32_text_entry(active);
#else
   (void)active;
#endif
}

void input_keyboard_line_free(input_driver_state_t *input_st)
{
   input_keyboard_line_t *kb_line = (input_keyboard_line_t*)&input_st->keyboard_line;
   if (kb_line->buffer)
      free(kb_line->buffer);
   kb_line->buffer             = NULL;
   kb_line->ptr                =  0;
   kb_line->size               = 0;
   kb_line->capacity           = 0;
   kb_line->cb                 = NULL;
   kb_line->userdata           = NULL;
   kb_line->enabled            = false;
   kb_line->select_all         = false;
   kb_line->fixed              = false;
   kb_line->rtl                = false;
   input_st->osk_textbox_focus = false;
   input_text_entry_changed(false);
}

const char **input_keyboard_start_line(
      void *userdata,
      struct input_keyboard_line *kb_line,
      input_keyboard_line_complete_t cb)
{
   kb_line->buffer                   = NULL;
   kb_line->ptr                      = 0;
   kb_line->size                     = 0;
   kb_line->capacity                 = 0;
   kb_line->cb                       = cb;
   kb_line->userdata                 = userdata;
   kb_line->enabled                  = true;
   kb_line->select_all               = false;
   kb_line->fixed                    = false;
   kb_line->rtl                      = false;
   input_driver_st.osk_textbox_focus = false;
   input_text_entry_changed(true);

   return (const char**)&kb_line->buffer;
}

#ifdef HAVE_OVERLAY
static int16_t input_overlay_device_mouse_state(
      input_overlay_t *ol, unsigned id)
{
   int16_t res;
   input_overlay_pointer_state_t *ptr_st = &ol->pointer_state;

   switch(id)
   {
      case RETRO_DEVICE_ID_MOUSE_X:
         ptr_st->device_mask |= (1 << RETRO_DEVICE_MOUSE);
         res =   (ptr_st->mouse.scale_x)
               * (VIDEO_POS_X(ptr_st->screen_pos)
                  - VIDEO_POS_X(ptr_st->mouse.prev_screen_pos));
         return res;
      case RETRO_DEVICE_ID_MOUSE_Y:
         res =   (ptr_st->mouse.scale_y)
               * (VIDEO_POS_Y(ptr_st->screen_pos)
                  - VIDEO_POS_Y(ptr_st->mouse.prev_screen_pos));
         return res;
      case RETRO_DEVICE_ID_MOUSE_LEFT:
         return    (ptr_st->mouse.click & 0x1)
                || (ptr_st->mouse.hold  & 0x1);
      case RETRO_DEVICE_ID_MOUSE_RIGHT:
         return    (ptr_st->mouse.click & 0x2)
                || (ptr_st->mouse.hold  & 0x2);
      case RETRO_DEVICE_ID_MOUSE_MIDDLE:
         return    (ptr_st->mouse.click & 0x4)
                || (ptr_st->mouse.hold  & 0x4);
      default:
         break;
   }

   return 0;
}

static int16_t input_overlay_lightgun_state(
      bool input_overlay_lightgun_allow_offscreen,
      input_overlay_t *ol, unsigned id)
{
   unsigned rarch_id;
   input_overlay_pointer_state_t *ptr_st = &ol->pointer_state;

   switch(id)
   {
      /* Pointer positions have been clamped earlier in input drivers,   *
       * so if we want to pass true offscreen value, it must be detected */
      case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X:
         ptr_st->device_mask |= (1 << RETRO_DEVICE_LIGHTGUN);
         if (   ( VIDEO_POS_X(ptr_st->ptr[0]) > -0x7fff && VIDEO_POS_X(ptr_st->ptr[0]) != 0x7fff)
               || !input_overlay_lightgun_allow_offscreen)
            return VIDEO_POS_X(ptr_st->ptr[0]);
         return -0x8000;
      case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y:
         if (   ( VIDEO_POS_Y(ptr_st->ptr[0]) > -0x7fff && VIDEO_POS_Y(ptr_st->ptr[0]) != 0x7fff)
               || !input_overlay_lightgun_allow_offscreen)
            return VIDEO_POS_Y(ptr_st->ptr[0]);
         return -0x8000;
      case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN:
         ptr_st->device_mask |= (1 << RETRO_DEVICE_LIGHTGUN);
         return ( input_overlay_lightgun_allow_offscreen
               && input_driver_pointer_is_offscreen(VIDEO_POS_X(ptr_st->ptr[0]), VIDEO_POS_Y(ptr_st->ptr[0])));
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_A:
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_B:
      case RETRO_DEVICE_ID_LIGHTGUN_AUX_C:
      case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER:
      case RETRO_DEVICE_ID_LIGHTGUN_START:
      case RETRO_DEVICE_ID_LIGHTGUN_PAUSE:
      case RETRO_DEVICE_ID_LIGHTGUN_SELECT:
      case RETRO_DEVICE_ID_LIGHTGUN_RELOAD:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT:
      case RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT:
         rarch_id = input_driver_lightgun_id_convert(id);
         break;
      default:
         rarch_id = RARCH_BIND_LIST_END;
         break;
   }

   return (   rarch_id < RARCH_BIND_LIST_END
           && (   ptr_st->lightgun.multitouch_id == rarch_id
               || BIT256_GET(INPUT_OVERLAY_ST(ol)->buttons, rarch_id)));
}

static int16_t input_overlay_pointer_state(input_overlay_t *ol,
      input_overlay_pointer_state_t *ptr_st,
      unsigned idx, unsigned id)
{
   ptr_st->device_mask |= (1 << RETRO_DEVICE_POINTER);

   switch (id)
   {
      case RETRO_DEVICE_ID_POINTER_X:
         return VIDEO_POS_X(ptr_st->ptr[idx]);
      case RETRO_DEVICE_ID_POINTER_Y:
         return VIDEO_POS_Y(ptr_st->ptr[idx]);
      case RETRO_DEVICE_ID_POINTER_PRESSED:
         return (idx < ptr_st->count)
               && VIDEO_POS_X(ptr_st->ptr[idx]) != -0x8000
               && VIDEO_POS_Y(ptr_st->ptr[idx]) != -0x8000;
      case RETRO_DEVICE_ID_POINTER_COUNT:
         return ptr_st->count;
      case RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN:
         return input_driver_pointer_is_offscreen(VIDEO_POS_X(ptr_st->ptr[idx]), VIDEO_POS_Y(ptr_st->ptr[idx]));
   }

   return 0;
}

static int16_t input_overlay_pointing_device_state(
      int input_overlay_lightgun_port,
      bool input_overlay_lightgun_allow_offscreen,
      input_overlay_t *ol, unsigned port, unsigned device,
      unsigned idx, unsigned id)
{
   switch (device)
   {
      case RETRO_DEVICE_MOUSE:
         return input_overlay_device_mouse_state(ol, id);
      case RETRO_DEVICE_LIGHTGUN:
         if (     input_overlay_lightgun_port == -1
               || input_overlay_lightgun_port == (int)port)
            return input_overlay_lightgun_state(
                  input_overlay_lightgun_allow_offscreen,
                  ol, id);
         break;
      case RETRO_DEVICE_POINTER:
         return input_overlay_pointer_state(ol,
               (input_overlay_pointer_state_t*)&ol->pointer_state,
               idx, id);
      default:
         break;
   }

   return 0;
}
#endif

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
static bool input_remote_init_network(input_remote_t *handle,
      uint16_t port, unsigned user)
{
   int fd;
   struct addrinfo *res  = NULL;
   if (!port || port > 65535u - user)
      return false;
   port                  = port + user;

   if (!network_init())
      return false;

   RARCH_LOG("[Network] Bringing up remote interface on port %hu.\n",
         (unsigned short)port);

   if ((fd = socket_init((void**)&res, port, NULL, SOCKET_TYPE_DATAGRAM, AF_INET)) >= 0)
   {
      if (socket_nonblock(fd))
      {
         if (socket_bind(fd, res))
         {
            handle->net_fd[user] = fd;
            handle->port[user]   = port;
            freeaddrinfo_retro(res);
            return true;
         }
         RARCH_ERR("%s\n", msg_hash_to_str(MSG_FAILED_TO_BIND_SOCKET));
      }
      socket_close(fd);
   }

   if (res)
      freeaddrinfo_retro(res);
   return false;
}

void input_remote_free(input_remote_t *handle, unsigned max_users)
{
   int user;
   (void)max_users;
   if (handle->discovery_fd >= 0)
      socket_close(handle->discovery_fd);
   /* The active user count can change while sockets are open. */
   for (user = 0; user < MAX_USERS; user++)
      if (handle->port[user])
         socket_close(handle->net_fd[user]);
   free(handle);
}

static input_remote_t *input_remote_new(
      settings_t *settings,
      uint16_t port, unsigned max_users)
{
   int user;
   input_remote_t      *handle = (input_remote_t*)
      calloc(1, sizeof(*handle));

   if (!handle)
      return NULL;

   handle->discovery_fd = -1;
   for (user = 0; user < MAX_USERS; user++)
      handle->net_fd[user] = -1;
   for (user = 0; user < MAX_USERS && user < (int)max_users; user++)
   {
      if (settings->bools.network_remote_enable_user[user])
         if (!input_remote_init_network(handle, port, user))
         {
            input_remote_free(handle, max_users);
            return NULL;
         }
   }

   for (user = 0; user < MAX_USERS; user++)
      if (handle->port[user])
      {
         handle->discovery_fd = remote_pad_lan_socket(true);
         break;
      }
   return handle;
}

static void input_remote_parse_packet(
      input_remote_state_t *input_state,
      struct remote_message *msg, unsigned user)
{
   /* A sender writes the message in its own byte order. Every device
    * fits in 16 bits, so one from a sender of the other order has its
    * high bytes set. */
   if ((uint32_t)msg->device > 0xffff)
   {
      msg->device = (int)SWAP32((uint32_t)msg->device);
      msg->index  = (int)SWAP32((uint32_t)msg->index);
      msg->id     = (int)SWAP32((uint32_t)msg->id);
      msg->state  = SWAP16(msg->state);
   }

   switch (msg->device)
   {
      case RETRO_DEVICE_JOYPAD:
         if ((unsigned)msg->id < 16)
         {
            input_state->buttons[user] &= ~(1 << msg->id);
            if (msg->state)
               input_state->buttons[user] |= 1 << msg->id;
         }
         break;
      case RETRO_DEVICE_ANALOG:
         if ((unsigned)msg->id < 2 && (unsigned)msg->index < 2)
            input_state->analog[msg->index * 2 + msg->id][user] = msg->state;
         break;
   }
}

input_remote_t *input_driver_init_remote(
      settings_t *settings,
      unsigned num_active_users)
{
   return input_remote_new(settings,
         settings->uints.network_remote_base_port,
         num_active_users);
}

#ifdef HAVE_REMOTE_RETROPAD
/* Change just one listener. Other players keep their held controls
 * and their first-sender locks. Publish the setting only after bind. */
bool input_remote_pad_toggle_player(unsigned user)
{
   settings_t *settings = config_get_ptr();
   input_driver_state_t *st = &input_driver_st;
   input_remote_t *remote = st->remote;
   unsigned i;
   bool enable;

   if (user >= MAX_USERS || user >= settings->uints.input_max_users)
      return false;
   enable = !remote || !remote->port[user];
   if (enable)
   {
      unsigned port = settings->uints.network_remote_base_port;
      if (!port || port > 65535u - user)
         return false;
      if (!remote && !(remote = input_remote_new(settings, port, 0)))
         return false;
      /* A custom player port takes precedence over discovery. */
      if (port + user == REMOTE_PAD_LAN_PORT && remote->discovery_fd >= 0)
      {
         socket_close(remote->discovery_fd);
         remote->discovery_fd = -1;
      }
      if (!input_remote_init_network(remote, port, user))
      {
         if (!st->remote)
            free(remote);
         return false;
      }
      if (remote->discovery_fd < 0)
         remote->discovery_fd = remote_pad_lan_socket(true);
      st->remote = remote;
      /* Previously disabled players must not silently open next launch. */
      if (!settings->bools.network_remote_enable)
         memset(settings->bools.network_remote_enable_user, 0,
               sizeof(settings->bools.network_remote_enable_user));
   }
   else
   {
      socket_close(remote->net_fd[user]);
      remote->net_fd[user] = -1;
      remote->port[user] = 0;
      remote->heard[user] = remote->sender_known[user] = false;
      remote->last[user] = 0;
   }
   st->remote_st_ptr.buttons[user] = 0;
   for (i = 0; i < 4; i++)
      st->remote_st_ptr.analog[i][user] = 0;
   configuration_set_bool(settings, settings->bools.network_remote_enable_user[user], enable);
   for (i = 0; i < MAX_USERS; i++)
      if (remote->port[i])
         break;
   configuration_set_bool(settings, settings->bools.network_remote_enable, i < MAX_USERS);
   if (i == MAX_USERS)
   {
      input_remote_free(remote, MAX_USERS);
      st->remote = NULL;
   }
   return true;
}
#endif

bool input_remote_info(unsigned user, unsigned *port,
      uint32_t *address, bool *heard)
{
   input_remote_t *remote = input_driver_st.remote;

   if (!remote || user >= MAX_USERS || !remote->port[user])
      return false;
   *port    = remote->port[user];
   *address = ntohl(remote->last[user]);
   *heard   = remote->heard[user];
   return true;
}

#ifdef HAVE_OVERLAY
static const char *input_remote_system_pad(void)
{
   core_info_t *core = NULL;
   const char *content = path_get(RARCH_PATH_CONTENT);
   if (content && *content)
   {
      if (remote_pad_assignment)
         return remote_pad_assignment->path;
      core_info_get_current_core(&core);
      return overlay_builtin_preferred(OVERLAY_V2_BUILTIN_PATH, NULL,
            core ? core->databases : NULL, path_get_extension(content));
   }
   return NULL;
}
#endif

/* A query never takes the first-sender lock, counts as input, or
 * discloses another sender's address. Bound the work independently of
 * the input queues, and leave occupied first-sender slots out. */
static void input_remote_answer(input_remote_t *remote, settings_t *settings,
      unsigned max_users, retro_time_t now)
{
   struct sockaddr_in from;
   struct remote_pad_packet packet;
   unsigned n, i;
   int fd = remote->discovery_fd;
   if (fd < 0 || now < remote->discovery_next || !settings->bools.network_remote_enable)
      return;
   remote->discovery_next = now + 50000;
   for (n = 0; n < 8 && remote_pad_read(fd, &from, &packet); n++)
   {
      bool any = false;
      bool named = !memcmp(packet.port, "NAME", 4);
#ifdef HAVE_OVERLAY
      uint16_t requested = !memcmp(packet.port + 1, "PAD1", 4) ? packet.port[0] : 0;
#endif
      if (packet.magic != htonl(REMOTE_PAD_LAN_QUERY))
         continue;
      packet.magic = htonl(REMOTE_PAD_LAN_REPLY);
      memset(packet.port, 0, sizeof(packet.port));
      for (i = 0; i < max_users && i < MAX_USERS && i < REMOTE_PAD_LAN_PLAYERS; i++)
      {
         if (!settings->bools.network_remote_enable_user[i] || !remote->port[i]
               || (settings->bools.network_remote_first_sender
                  && remote->sender_known[i] && remote->sender[i] != from.sin_addr.s_addr))
            continue;
         packet.port[i] = htons(remote->port[i]);
#ifdef HAVE_OVERLAY
         if (requested && requested == packet.port[i])
         {
            const char *pad = input_remote_system_pad();
            if (pad && strlen(pad) < REMOTE_PAD_LAYOUT_SIZE)
            {
               packet.magic = htonl(REMOTE_PAD_LAN_LAYOUT);
               memset(packet.port, 0, sizeof(packet.port));
               packet.port[0] = requested;
               memcpy(packet.port + 1, pad, strlen(pad));
               any = true;
               break;
            }
         }
#endif
         any = true;
      }
      if (any && named && packet.magic == htonl(REMOTE_PAD_LAN_REPLY))
         remote_pad_pack_name(&packet, settings->arrays.remote_pad_name);
      if (any)
         sendto(fd, (const char*)&packet, sizeof(packet), 0,
               (struct sockaddr*)&from, sizeof(from));
   }
}

/* A sender sends one message for each control that changed. All that
 * is queued is taken, so a frame's changes arrive together and none
 * waits a poll for each one before it; the count is bounded, so a
 * flood cannot hold the poll. */
#define INPUT_REMOTE_DRAIN_MAX 64

static void input_remote_poll(input_driver_state_t *input_st,
      settings_t *settings, unsigned max_users)
{
   unsigned user, n;
   bool first_sender = settings->bools.network_remote_first_sender;

   for (user = 0; user < max_users; user++)
   {
      int fd;

      if (!settings->bools.network_remote_enable_user[user])
         continue;
      if ((fd = input_st->remote->net_fd[user]) < 0)
         continue;

      for (n = 0; n < INPUT_REMOTE_DRAIN_MAX; n++)
      {
         struct remote_message msg;
         struct sockaddr_in from;
         socklen_t from_len = sizeof(from);
         ssize_t ret        = recvfrom(fd, (char*)&msg, sizeof(msg), 0,
               (struct sockaddr*)&from, &from_len);

         if (ret == (ssize_t)sizeof(msg))
         {
            if (first_sender)
            {
               input_remote_t *remote = input_st->remote;
               uint32_t addr          = from.sin_addr.s_addr;
               if (!remote->sender_known[user])
               {
                  uint32_t a                 = ntohl(addr);
                  remote->sender[user]       = addr;
                  remote->sender_known[user] = true;
                  RARCH_LOG("[Network] User %u's Network RetroPad listens"
                        " to %u.%u.%u.%u only.\n", user + 1,
                        (unsigned)(a >> 24), (unsigned)((a >> 16) & 0xff),
                        (unsigned)((a >> 8) & 0xff), (unsigned)(a & 0xff));
               }
               else if (remote->sender[user] != addr)
                  continue;
            }
            input_st->remote->last[user]  = from.sin_addr.s_addr;
            input_st->remote->heard[user] = true;
            input_remote_parse_packet(&input_st->remote_st_ptr, &msg, user);
         }
         else if (ret < 0 && isagain((int)ret))
            break; /* nothing more queued */
         else if (ret < 0)
         {
            /* the socket failed: nothing stays held */
            input_remote_state_t *st = &input_st->remote_st_ptr;
            st->buttons[user]        = 0;
            st->analog[0][user]      = 0;
            st->analog[1][user]      = 0;
            st->analog[2][user]      = 0;
            st->analog[3][user]      = 0;
            break;
         }
         /* a message of any other size is not one of ours */
      }
   }
   input_remote_answer(input_st->remote, settings, max_users,
         cpu_features_get_time_usec());
}
#endif

/* ===== BEGIN input turbo and hold =====
 * Advance active release pulses once after an emulated frame. */
void input_hold_frame_advance(hold_buttons_t *hold)
{
   unsigned ports = hold->release_ports;
   while (ports)
   {
      unsigned port = (unsigned)compat_ctz(ports);
      uint16_t low  = hold->release_low[port];
      uint16_t high = hold->release_high[port];

      /* Simultaneous saturating decrement: 11 -> 10 -> 01 -> 00. */
      hold->release_low[port]  = high & ~low;
      hold->release_high[port] = high & low;
      if (!high)
         hold->release_ports &= ~(1U << port);
      ports &= ports - 1;
   }
}

/* Hold and turbo applied to RetroPad button @id of @port, whose
 * plain pressed state is @res; returns the state the core reads. */
static int16_t input_turbo_hold_apply(
      turbo_buttons_t *turbo, hold_buttons_t *hold,
      const settings_t *settings,
      unsigned port, unsigned id, int16_t res)
{
   int32_t button_mask      = 1 << id;
   uint8_t turbo_period     = settings->uints.input_turbo_period;
   uint8_t turbo_duty_cycle = settings->uints.input_turbo_duty_cycle;
   uint8_t turbo_mode       = settings->uints.input_turbo_mode;

   /* A plain press of a held button gets a short release pulse. */
   if (!res)
      hold->button_pressed[port] &= ~button_mask;
   else if (!(hold->button_pressed[port] & button_mask))
   {
      hold->button_pressed[port] |= button_mask;
      if (     !hold->frame_enable[port]
            && (hold->enable[port] & button_mask))
      {
         hold->release_low[port]  |= button_mask;
         hold->release_high[port] |= button_mask;
         hold->release_ports      |= 1U << port;
      }
   }

   /* Apply hold button logic.
    * When hold modifier is pressed, tapping buttons toggles their held state.
    * Held buttons report as pressed even when not physically touched.
    * Physical presses pass through normally (no modification). */

   /* Handle hold modifier state and toggle logic */
   if (!hold->frame_enable[port])
   {
      /* Hold modifier not pressed - clear edge detection state */
      hold->hold_pressed[port] = 0;
   }
   else
   {
      /* Hold modifier is pressed - handle toggle on rising edge */
      if (!res)
         hold->hold_pressed[port] &= ~button_mask;
      else if (!(hold->hold_pressed[port] & button_mask))
      {
         /* Rising edge - toggle hold for this button */
         hold->hold_pressed[port] |= button_mask;
         hold->enable[port] ^= button_mask;
         hold->release_low[port]  &= ~button_mask;
         hold->release_high[port] &= ~button_mask;
         if (!(hold->release_low[port] | hold->release_high[port]))
            hold->release_ports &= ~(1U << port);
      }
   }

   if (!res && (hold->enable[port] & button_mask))
      res = 1;

   /* Apply turbo button if activated. */

   /* Don't allow classic mode turbo for D-pad unless explicitly allowed. */
   if (     turbo_mode <= INPUT_TURBO_MODE_CLASSIC_TOGGLE
         && !settings->bools.input_turbo_allow_dpad
         && id >= RETRO_DEVICE_ID_JOYPAD_UP
         && id <= RETRO_DEVICE_ID_JOYPAD_RIGHT)
      goto report;

   if (turbo_duty_cycle == 0)
      turbo_duty_cycle = turbo_period / 2;

   /* Clear underlying button to prevent duplicates. */
   if (turbo->frame_enable[port])
   {
      /* The empty Turbo Bind uses the port's turbo hotkey,
       * which has no RetroPad button to clear. */
      int turbo_bind = settings->ints.input_turbo_bind;

      if (     turbo_bind >= 0
            && id == settings->uints.input_remap_ids[port][turbo_bind])
         res = 0;
   }

   if (turbo_mode > INPUT_TURBO_MODE_CLASSIC_TOGGLE)
   {
      unsigned turbo_button = settings->uints.input_turbo_button;
      unsigned remap_button = settings->uints.input_remap_ids[port][turbo_button];

      /* Single button modes only care about the defined button. */
      if (id != remap_button)
         goto report;

      /* Pressing turbo bind toggles turbo button on or off.
       * Holding the button will pass through, else
       * the pressed state will be modulated by a
       * periodic pulse defined by the configured duty cycle.
       */

      /* Avoid detecting the turbo button being held as multiple toggles */
      if (!turbo->frame_enable[port])
         turbo->turbo_pressed[port] &= ~(1U << 31);
      else if (!(turbo->turbo_pressed[port] & (1U << 31)))
      {
         turbo->turbo_pressed[port] |= (1U << 31);
         /* Toggle turbo for selected button. */
         if (turbo->enable[port] != (1 << id))
            turbo->enable[port] = (1 << id);
         turbo->mode1_enable[port] ^= 1;
      }

      if (turbo->turbo_pressed[port] & (1U << 31))
      {
         /* Avoid detecting buttons being held as multiple toggles */
         if (!res)
            turbo->turbo_pressed[port] &= ~(1U << id);
         else if (!(turbo->turbo_pressed[port] & (1U << id))
               && turbo_mode == INPUT_TURBO_MODE_SINGLEBUTTON)
         {
            uint16_t enable_new;
            turbo->turbo_pressed[port] |= 1U << id;
            enable_new = turbo->enable[port] ^ (1 << id);
            if (enable_new)
               turbo->enable[port] = enable_new;
         }
      }
      /* Hold mode stops turbo on release */
      else if ((turbo_mode == INPUT_TURBO_MODE_SINGLEBUTTON_HOLD)
            && (turbo->enable[port])
            && (turbo->mode1_enable[port]))
         turbo->mode1_enable[port] = 0;

      if (     (!res)
            && (turbo->mode1_enable[port])
            && (turbo->enable[port] & (1 << id)))
         res = ((turbo->count % turbo_period) < turbo_duty_cycle);
   }
   else if (turbo_mode == INPUT_TURBO_MODE_CLASSIC)
   {
      /* If turbo button is held, all buttons pressed
       * will go into a turbo mode. Until the button is
       * released again, the input state will be modulated by a
       * periodic pulse defined by the configured duty cycle.
       */
      if (res)
      {
         if (turbo->frame_enable[port])
            turbo->enable[port] |= (1 << id);

         if (turbo->enable[port] & (1 << id))
            /* if turbo button is enabled for this key ID */
            res = ((turbo->count % turbo_period) < turbo_duty_cycle);
      }
      else
         turbo->enable[port] &= ~(1 << id);
   }
   else /* Classic toggle mode */
   {
      /* Works pretty much the same as
       * classic mode above but with a
       * toggle mechanic */

      /* Check if it's to enable the turbo func,
       * if we're still holding the button from
       * previous toggle then ignore */
      if (   (res)
          && (turbo->frame_enable[port]))
      {
         if (!(turbo->turbo_pressed[port] & (1U << id)))
         {
            turbo->enable[port] ^= (1 << id);
            /* Remember for the toggle check */
            turbo->turbo_pressed[port] |= (1U << id);
         }
      }
      else
         turbo->turbo_pressed[port] &= ~(1U << id);

      if (res)
      {
         /* If turbo button is enabled for this key ID */
         if (turbo->enable[port] & (1 << id))
            res = ((turbo->count % turbo_period) < turbo_duty_cycle);
      }
   }

report:
   /* Keep the forced release out of the turbo state machine. */
   return ((hold->release_low[port] | hold->release_high[port]) & button_mask)
         ? 0 : res;
}
/* ===== END input turbo and hold ===== */

#ifdef HAVE_VIDEO_WINDOWS
/* A driver's second list of pointers (Android's second display) goes
 * on after the main list's, whoever answers for that: the overlay, else
 * none while the pointer is blocked, else the driver. False where @idx
 * is the main list's. */
static bool input_state_pointer_second(input_driver_state_t *input_st,
      settings_t *settings, unsigned port, unsigned idx, unsigned id,
      int16_t *res)
{
   int16_t main_count = 0;
   int16_t second;

   if (!input_driver_has_device_state())
      return false;
   /* The overlay on the second display holds its touches as it holds
    * the main window's */
   if (     (input_st->flags & INP_FLAG_BLOCK_POINTER_INPUT)
         && video_driver_overlay_on_touch_screen())
      return false;
   second = input_driver_device_state(port, RARCH_DEVICE_POINTER_SECOND,
         0, RETRO_DEVICE_ID_POINTER_COUNT);
   if (second <= 0)
      return false;

#ifdef HAVE_OVERLAY
   if (     (input_st->overlay_ptr)
         && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ENABLE)
         && !(input_st->overlay_ptr->flags & INPUT_OVERLAY_STYLUS_HIDDEN)
         && (settings->bools.input_overlay_pointer_enable))
      main_count = input_overlay_pointer_state(input_st->overlay_ptr,
            &input_st->overlay_ptr->pointer_state, 0,
            RETRO_DEVICE_ID_POINTER_COUNT);
#endif
   if (!main_count && !(input_st->flags & INP_FLAG_BLOCK_POINTER_INPUT))
      main_count = input_driver_device_state(port, RETRO_DEVICE_POINTER,
            0, RETRO_DEVICE_ID_POINTER_COUNT);

   if (id == RETRO_DEVICE_ID_POINTER_COUNT)
      *res = main_count + second;
   else if (idx >= (unsigned)main_count)
      *res = input_driver_device_state(port, RARCH_DEVICE_POINTER_SECOND,
            idx - (unsigned)main_count, id);
   else
      return false;
   return true;
}
#endif

static int16_t input_state_device(
      input_driver_state_t *input_st,
      settings_t *settings,
      input_mapper_t *handle,
      unsigned input_analog_dpad_mode,
      int32_t ret,
      unsigned port, unsigned device,
      unsigned idx, unsigned id,
      bool button_mask)
{
   int16_t res  = 0;

   switch (device)
   {
      case RETRO_DEVICE_JOYPAD:

         if (id < RARCH_FIRST_META_KEY)
         {
#ifdef HAVE_NETWORKGAMEPAD
            /* Don't process binds if input is coming from Remote RetroPad */
            if (     input_st->remote && !input_remote_pad_active()
                  && INPUT_REMOTE_KEY_PRESSED(input_st, id, port))
               res |= 1;
            else
#endif
            {
               bool bind_valid       = RETRO_KEYBIND_VALID(&input_config_binds[port][id]);
               unsigned remap_button = settings->uints.input_remap_ids[port][id];

               /* TODO/FIXME: What on earth is this code doing...? */
               if (!(bind_valid && (id != remap_button)))
               {
                  if (button_mask)
                  {
                     if (ret & (1 << id))
                        res |= (1 << id);
                  }
                  else
                     res = ret;
               }

               if (BIT256_GET(handle->buttons[port], id))
                  res = 1;

#ifdef HAVE_OVERLAY
               /* Check if overlay is active and button
                * corresponding to 'id' has been pressed */
               if (  (port == 0)
                   && input_st->overlay_ptr
                   && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ALIVE)
                   && BIT256_GET(INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons, id))
               {
#ifdef HAVE_MENU
                  bool menu_driver_alive        = !input_remote_pad_active()
                     && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE);
#else
                  bool menu_driver_alive        = false;
#endif
                  bool input_remap_binds_enable = settings->bools.input_remap_binds_enable;

                  /* This button has already been processed
                   * inside input_driver_poll() if all the
                   * following are true:
                   * > Menu driver is not running
                   * > Input remaps are enabled
                   * > 'id' is not equal to remapped button index
                   * If these conditions are met, input here
                   * is ignored */
                  if (   (menu_driver_alive
                      || !input_remap_binds_enable)
                      || (id == remap_button))
                     res |= 1;
               }
#endif
            }

            if (id <= RETRO_DEVICE_ID_JOYPAD_R3)
               res = input_turbo_hold_apply(&input_st->turbo_btns,
                     &input_st->hold_btns, settings, port, id, res);
         }

         break;


      case RETRO_DEVICE_KEYBOARD:

         res = ret;

         if (id < RETROK_LAST)
         {
#ifdef HAVE_OVERLAY
            if (port == 0)
            {
               if (input_st->overlay_ptr
                     && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ALIVE))
               {
                  input_overlay_state_t
                     *ol_state          = INPUT_OVERLAY_ST(input_st->overlay_ptr);

                  if (OVERLAY_GET_KEY(ol_state, id))
                     res               |= 1;
               }
            }
#endif
            if (MAPPER_GET_KEY(handle, id))
               res |= 1;
         }

         break;


      case RETRO_DEVICE_ANALOG:
         {
#if defined(HAVE_NETWORKGAMEPAD) || defined(HAVE_OVERLAY)
            unsigned base           = (idx == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
               ? 2 : 0;
            if (id == RETRO_DEVICE_ID_ANALOG_Y)
               base += 1;
#ifdef HAVE_NETWORKGAMEPAD
            if (     input_st->remote && !input_remote_pad_active()
                  && idx < RETRO_DEVICE_INDEX_ANALOG_BUTTON
                  && input_st->remote_st_ptr.analog[base][port])
               res          = input_st->remote_st_ptr.analog[base][port];
            else
#endif
#endif
            {
               if (id < RARCH_FIRST_META_KEY)
               {
                  bool bind_valid         = RETRO_KEYBIND_VALID(&input_config_binds[port][id]);

                  if (bind_valid)
                  {
                     /* reset_state - used to reset input state of a button
                      * when the gamepad mapper is in action for that button*/
                     bool reset_state        = false;
                     if (idx < 2 && id < 2)
                     {
                        unsigned offset = RARCH_FIRST_CUSTOM_BIND +
                           (idx * 4) + (id * 2);

                        if (settings->uints.input_remap_ids[port][offset] != offset)
                           reset_state = true;
                        else if (settings->uints.input_remap_ids[port][offset + 1] != (offset+1))
                           reset_state = true;

                        /* The empty Turbo Bind has no RetroPad button
                         * to clear. */
                        if (     input_st->turbo_btns.frame_enable[port]
                              && settings->ints.input_turbo_bind >= 0)
                        {
                           unsigned remap_bind = settings->uints.input_remap_ids
                              [port][settings->ints.input_turbo_bind];

                           if (offset == remap_bind || offset + 1 == remap_bind)
                           {
                              res = 0;
                              break;
                           }
                        }
                     }

                     if (reset_state)
                        res = 0;
                     else
                     {
                        res = ret;

#ifdef HAVE_OVERLAY
                        if (idx == RETRO_DEVICE_INDEX_ANALOG_BUTTON && port == 0
                              && (id == RETRO_DEVICE_ID_JOYPAD_L2 || id == RETRO_DEVICE_ID_JOYPAD_R2)
                              && input_st->overlay_ptr
                              && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ALIVE))
                        {
                           int16_t pressure = INPUT_OVERLAY_ST(input_st->overlay_ptr)->triggers[
                                 id == RETRO_DEVICE_ID_JOYPAD_R2];
                           if (pressure > res)
                              res = pressure;
                        }
                        else if (input_st->overlay_ptr
                              && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ALIVE)
                              && (port == 0)
                              && (idx != RETRO_DEVICE_INDEX_ANALOG_BUTTON)
                              && !(    (  input_analog_dpad_mode == ANALOG_DPAD_LSTICK
                                       && idx == RETRO_DEVICE_INDEX_ANALOG_LEFT)
                                    || (  input_analog_dpad_mode == ANALOG_DPAD_RSTICK
                                       && idx == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
                                    || (  (  input_analog_dpad_mode == ANALOG_DPAD_LRSTICK
                                          || input_analog_dpad_mode == ANALOG_DPAD_TWINSTICK)
                                       && (  idx == RETRO_DEVICE_INDEX_ANALOG_LEFT
                                          || idx == RETRO_DEVICE_INDEX_ANALOG_RIGHT))
                                 )
                           )
                        {
                           input_overlay_state_t *ol_state =
                              INPUT_OVERLAY_ST(input_st->overlay_ptr);
                           int16_t ol_analog               =
                                 ol_state->analog[base];

                           /* Analog values are an integer corresponding
                            * to the extent of the analog motion; these
                            * cannot be OR'd together, we must instead
                            * keep the value with the largest magnitude */
                           if (ol_analog)
                           {
                              if (res == 0)
                                 res = ol_analog;
                              else
                              {
                                 int16_t ol_analog_abs = (ol_analog >= 0) ?
                                       ol_analog : -ol_analog;
                                 int16_t res_abs       = (res >= 0) ?
                                       res : -res;

                                 res = (ol_analog_abs > res_abs) ?
                                       ol_analog : res;
                              }
                           }
                        }
#endif
                     }
                  }
               }
            }

            if (idx < 2 && id < 2)
            {
               unsigned offset = 0 + (idx * 4) + (id * 2);
               int        val1 = handle->analog_value[port][offset];
               int        val2 = handle->analog_value[port][offset+1];

               /* OR'ing these analog values is 100% incorrect,
                * but I have no idea what this code is supposed
                * to be doing (val1 and val2 always seem to be
                * zero), so I will leave it alone... */
               if (val1)
                  res          |= val1;
               else if (val2)
                  res          |= val2;
            }
         }
         break;

      case RETRO_DEVICE_TOUCHPAD:
         res = ret;
         break;

      case RETRO_DEVICE_MOUSE:
      case RETRO_DEVICE_LIGHTGUN:
      case RETRO_DEVICE_POINTER:

#ifdef HAVE_VIDEO_WINDOWS
         if (     device == RETRO_DEVICE_POINTER
               && input_state_pointer_second(input_st, settings, port,
                  idx, id, &res))
            break;
#endif

#ifdef HAVE_OVERLAY
         if (     (input_st->overlay_ptr)
               && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ENABLE)
               && !(input_st->overlay_ptr->flags & INPUT_OVERLAY_STYLUS_HIDDEN)
               && (settings->bools.input_overlay_pointer_enable))
            res = input_overlay_pointing_device_state(
                  settings->ints.input_overlay_lightgun_port,
                  settings->bools.input_overlay_lightgun_allow_offscreen,
                  input_st->overlay_ptr, port, device, idx, id);
#endif

         if (res || input_st->flags & INP_FLAG_BLOCK_POINTER_INPUT)
            break;

         if (id < RARCH_FIRST_META_KEY)
         {
            bool bind_valid = RETRO_KEYBIND_VALID(&input_config_binds[port][id]);

            if (bind_valid)
            {
               if (button_mask)
               {
                  if (ret & (1 << id))
                     res |= (1 << id);
               }
               else
                  res = ret;
            }
         }

         break;
   }

   return res;
}


/* What the core hold holds back of a mouse and a lightgun: their
 * buttons, not their positions and not a wheel's notches, which are
 * over as they come. */
#define CORE_HOLD_MOUSE_IDS ( (1u << RETRO_DEVICE_ID_MOUSE_LEFT) \
                            | (1u << RETRO_DEVICE_ID_MOUSE_RIGHT) \
                            | (1u << RETRO_DEVICE_ID_MOUSE_MIDDLE) \
                            | (1u << RETRO_DEVICE_ID_MOUSE_BUTTON_4) \
                            | (1u << RETRO_DEVICE_ID_MOUSE_BUTTON_5))
#define CORE_HOLD_GUN_IDS   ( (1u << RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_AUX_A) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_AUX_B) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_START) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_SELECT) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_AUX_C) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT) \
                            | (1u << RETRO_DEVICE_ID_LIGHTGUN_RELOAD))

/* Macros: buttons of the RetroPad pressed for a user, a step at a time.
 *
 * A macro is steps, and a step is some of the RetroPad's buttons held
 * for a number of the core's frames - not of the screen's, and not a
 * time: the core reads the pad once for each frame it runs, so a macro
 * is the same presses to the game at any speed, on any screen, paused
 * and stepped, and in a replay. It is written in the configuration as
 *
 *    input_macro_1 = "down 2, down+right 2, right 2, a 4"
 *
 * and an entry starts it: input_combo_4 = "r3 : macro_1", for the
 * first user, or "macro_1@2" for the second.
 *
 * It plays into what the user's controller is mapped to, through the
 * same place a remapped button goes (the mapper), so the core is given
 * it as it is given any press - and so with "Remap Controls" off a
 * macro is not started. While one plays for a user that user
 * has remap work at the poll, which is where a step is taken; with
 * none playing there is nothing here on a frame at all.
 *
 * The steps of every macro are in one pool, so room is by what is
 * written and not by what could be: sixteen macros, thirty-two steps
 * to one, 256 steps in all. */
#define INPUT_MACROS_MAX       INPUT_ENTRY_ROWS
#define INPUT_MACRO_STEPS_MAX  32
#define INPUT_MACRO_POOL       256

typedef struct
{
   uint16_t buttons;   /* the RetroPad's, held for the step */
   uint16_t frames;    /* of the core's */
} input_macro_step_t;

static struct
{
   input_macro_step_t pool[INPUT_MACRO_POOL];
   struct
   {
      uint16_t first;  /* in the pool */
      uint8_t  count;
      uint8_t  number; /* the N of its input_macro_N */
   } macro[INPUT_MACROS_MAX];
   struct
   {
      uint16_t done;   /* frames of the step given */
      uint8_t  macro;  /* which is playing */
      uint8_t  step;
   } run[MAX_USERS];
   uint16_t users;     /* bit u: one is playing for user u */
   uint16_t pool_used;
   uint8_t  count;
   uint8_t  slots[INPUT_MACROS_MAX]; /* one-based index per menu number */
} input_macros;

/* What is kept of the users' remaps of the pad.
 *
 * Two things were worked out from the remap table every frame: whether
 * a user has anything remapped at all (a compare of the user's row
 * with the row that maps nothing, for each user at each poll), and
 * which of the RetroPad's sixteen a user has left as themselves (a
 * walk of sixteen, at each read of the pad as a mask). The table
 * changes when someone remaps a control, loads a remap file or sets
 * the defaults; all three are counted as changes, and what is kept
 * here is made again at the first asking after one. */
static struct
{
   bool     valid;
   uint16_t rows_differ;           /* bit u: user u has a button or an axis mapped away from itself */
   uint16_t halves;                /* bit u: user u's touchpad halves are buttons */
   uint16_t work;                  /* ... or a macro playing, or halves: the poll has remap work for user u */
   uint16_t ident16[MAX_USERS];    /* bit n: the RetroPad's n-th is mapped to itself */
   uint16_t moved16[MAX_USERS];    /* bit n: ... is mapped onto another button or an axis */
   uint8_t  axes_moved[MAX_USERS]; /* bit n: axis n is mapped onto another axis or a button */
} input_remap_kept;

INPUT_NOINLINE static void input_remap_kept_make(void)
{
   /* every button and axis mapped to itself */
   static const unsigned unmapped_row[RARCH_FIRST_CUSTOM_BIND + 8] = {
       0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11,
      12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23 };
   unsigned user, id;
   const settings_t *settings = config_get_ptr();
   unsigned gen               = input_config_binds_generation();
   uint16_t differ            = 0;
   uint16_t halves            = 0;

   for (user = 0; user < MAX_USERS; user++)
   {
      const unsigned *row = settings->uints.input_remap_ids[user];
      uint16_t ident      = 0;
      uint16_t moved      = 0;
      uint8_t  axes_moved = 0;
      if (memcmp(row, unmapped_row, sizeof(unmapped_row)))
         differ |= (uint16_t)(1u << user);
      if (settings->uints.input_touchpad[user] == INPUT_TOUCHPAD_HALVES)
         halves |= (uint16_t)(1u << user);
      for (id = 0; id < RARCH_FIRST_CUSTOM_BIND; id++)
      {
         if (row[id] == id)
            ident |= (uint16_t)(1u << id);
         else if (row[id] != RARCH_UNMAPPED)
            moved |= (uint16_t)(1u << id);
      }
      for (id = 0; id < 8; id++)
      {
         unsigned to = row[RARCH_FIRST_CUSTOM_BIND + id];
         if (     to != RARCH_FIRST_CUSTOM_BIND + id
               && to != RARCH_UNMAPPED)
            axes_moved |= (uint8_t)(1u << id);
      }
      input_remap_kept.ident16[user]    = ident;
      input_remap_kept.moved16[user]    = moved;
      input_remap_kept.axes_moved[user] = axes_moved;
   }
   input_remap_kept.rows_differ = differ;
   input_remap_kept.halves      = halves;
   input_remap_kept.work        = differ | halves | input_macros.users;
   /* a change made while this was done, from another thread: asked
    * again at the next reading */
   input_remap_kept.valid       = (input_config_binds_generation() == gen);
}

/* A poll made with no frame of the core to follow it. The devices are
 * read as at any poll; what goes by the core's frames - a macro - is
 * told, and stands still. Whoever polls when the core is not about to
 * run calls this with the poll to make. */
static bool input_poll_no_frame;

void input_driver_poll_between_frames(void (*poll)(void))
{
   input_poll_no_frame = true;
   poll();
   input_poll_no_frame = false;
}

/* A macro stops for a user: nothing more is pressed for them. */
static void input_macro_stop(unsigned user)
{
   input_macros.users     &= (uint16_t)~(1u << user);
   input_remap_kept.work   = input_remap_kept.rows_differ
      | input_remap_kept.halves | input_macros.users;
}

/* Configuration files may use numbers above the menu range. */
INPUT_NOINLINE static unsigned input_macro_index(unsigned number)
{
   unsigned i;
   if (number - 1 < INPUT_MACROS_MAX)
   {
      unsigned slot = input_macros.slots[number - 1];
      return slot ? slot - 1 : input_macros.count;
   }
   for (i = 0; i < input_macros.count; i++)
      if (input_macros.macro[i].number == number)
         break;
   return i;
}

/* Macro @number starts for @user, from its first step; one already
 * playing for them is left for it. False if there is no such macro. */
bool input_macro_start(unsigned number, unsigned user)
{
   unsigned m;
   if (user >= MAX_USERS)
      return false;
   /* It is played where a remapped button goes, and with "Remap
    * Controls" off nothing goes there: it would be started and never
    * played. Not started. */
   if (!config_get_ptr()->bools.input_remap_binds_enable)
      return false;
   m = input_macro_index(number);
   if (m == input_macros.count || !input_macros.macro[m].count)
      return false;
   input_macros.run[user].macro = (uint8_t)m;
   input_macros.run[user].step  = 0;
   input_macros.run[user].done  = 0;
   input_macros.users          |= (uint16_t)(1u << user);
   if (!input_remap_kept.valid)
      input_remap_kept_make();
   input_remap_kept.work        = input_remap_kept.rows_differ
      | input_remap_kept.halves | input_macros.users;
   return true;
}

bool input_macro_playing(unsigned user)
{
   return user < MAX_USERS && ((input_macros.users >> user) & 1);
}

/* The buttons the macro playing for @user presses at this poll, and
 * the macro moved on by a frame. */
INPUT_NOINLINE static unsigned input_macro_frame(unsigned user)
{
   unsigned m     = input_macros.run[user].macro;
   unsigned step  = input_macros.run[user].step;
   const input_macro_step_t *st;

   if (     m >= input_macros.count
         || step >= input_macros.macro[m].count)
   {
      input_macro_stop(user);
      return 0;
   }
   st = &input_macros.pool[input_macros.macro[m].first + step];
   /* Input is polled with no frame of the core to follow, too - the
    * core paused or idle, a load or a netplay stall - for the hotkeys:
    * the macro stands where it is (input_driver_poll_between_frames()).
    * A frame stepped while paused is a frame, and counts; so does each
    * frame shown under run-ahead, once, however many the core runs
    * behind it, since those are run without a poll. */
   if (input_poll_no_frame)
      return st->buttons;
   if (++input_macros.run[user].done >= st->frames)
   {
      input_macros.run[user].done = 0;
      if (++input_macros.run[user].step >= input_macros.macro[m].count)
         input_macro_stop(user);
   }
   return st->buttons;
}

/* One of a user's controls is remapped: written here so that it is
 * counted, and what is kept of the remaps is made again. */
void input_config_set_remap_id(unsigned user, unsigned id, unsigned remap)
{
   settings_t *settings = config_get_ptr();
   if (     !settings
         || user >= MAX_USERS
         || id >= RARCH_CUSTOM_BIND_LIST_END)
      return;
   settings->uints.input_remap_ids[user][id] = remap;
   input_config_binds_changed();
}

/* A port's sixteen RetroPad buttons for the core, in one go.
 *
 * input_state_device() is the rules a button goes through on its way
 * to the core - the remap, what the mapper and the overlay hold, hold
 * and turbo - and a read of the whole pad as a mask called it sixteen
 * times, once a frame for every port. Hold and turbo keep state for
 * each button and are the reason it is a button at a time. Where the
 * port has neither going - nothing held, no turbo armed or running,
 * which is nearly always - they do nothing to any button, and what is
 * left is the same three masks for all sixteen.
 *
 * False, with nothing done, where that is not so: the caller goes
 * through the buttons as before. */
static bool input_state_device_mask_plain(
      input_driver_state_t *input_st,
      settings_t *settings,
      input_mapper_t *handle,
      int32_t ret, unsigned port, int16_t *out)
{
   unsigned id;
   unsigned pass;       /* buttons the pad's and the keys' state reaches the core for */
   unsigned usable;     /* buttons whose bind is usable */
   unsigned ident = 0;  /* buttons remapped to themselves */
   unsigned res;

#ifdef HAVE_NETWORKGAMEPAD
   /* the Remote RetroPad answers for a button in place of the binds */
   if (input_st->remote && !input_remote_pad_active())
      return false;
#endif
   if (     input_st->hold_btns.frame_enable[port]
         || input_st->hold_btns.enable[port]
         || input_st->turbo_btns.frame_enable[port]
         || input_st->turbo_btns.enable[port]
         || input_st->turbo_btns.mode1_enable[port]
         || input_st->turbo_btns.turbo_pressed[port])
      return false;

   /* which of the sixteen the user has left as themselves: kept since
    * the remaps last changed */
   if (!input_remap_kept.valid)
      input_remap_kept_make();
   ident = input_remap_kept.ident16[port];

   /* Which of the sixteen have a usable bind: kept with the port's
    * keys, which this read of the pad has just been through. Each
    * bind's record was looked at for it, sixteen of them a port a
    * frame. Where what is kept is not of the binds as they are - an
    * input driver that gives no list of keys keeps none - the records
    * are looked at as before. */
   if (input_port_keys[port].binds_gen == input_config_binds_generation() + 1)
      usable = input_port_keys[port].usable16;
   else
   {
      const struct retro_keybind *binds = input_config_binds[port];
      usable = 0;
      for (id = 0; binds && id < RARCH_FIRST_CUSTOM_BIND; id++)
         if (RETRO_KEYBIND_VALID(&binds[id]))
            usable |= (1u << id);
   }
   /* remapped to themselves, or with no usable bind */
   pass = ident | (~usable & 0xffff);

   res = ((unsigned)ret & pass)
      | (handle->buttons[port].data[0] & 0xffff);

#ifdef HAVE_OVERLAY
   /* What the overlay holds, unless input_driver_poll() has already
    * put it through the remap (see input_state_device()). */
   if (     (port == 0)
         && input_st->overlay_ptr
         && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ALIVE))
   {
      unsigned held = INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons.data[0]
         & 0xffff;
#ifdef HAVE_MENU
      bool menu_alive = !input_remote_pad_active()
         && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE);
#else
      bool menu_alive = false;
#endif
      if (!menu_alive && settings->bools.input_remap_binds_enable)
         held &= ident;
      res |= held;
   }
#endif

   /* as the hold rule leaves it with no modifier pressed */
   input_st->hold_btns.hold_pressed[port] = 0;
   input_st->hold_btns.button_pressed[port] = 0;

   *out = (int16_t)(res & 0xffff);
   return true;
}

/* "Controller Touchpad": the touchpad of a port's pad - as the pad's
 * handler keeps it, lent through the joypad driver's view(), so it is
 * this poll's and nothing is copied - as the port's touchscreen or
 * mouse. */

/* the pad's width, -0x7fff to 0x7fff, as about two thousand counts */
#define INPUT_TOUCHPAD_MOUSE_DIV 32

/* A port's touchpad as its mouse: the finger followed, and its moves
 * this poll, worked out once at the poll's first ask */
typedef struct
{
   unsigned gen;
   int32_t  last[2];
   int32_t  rest[2];   /* what was too small a move to give yet */
   int16_t  move[2];
   int8_t   finger;    /* -1: none down */
} input_touchpad_mouse_t;

static input_touchpad_mouse_t input_touchpad_mice[MAX_USERS];

static INLINE int16_t input_touchpad_x(const input_pad_view_t *view,
      unsigned f) { return (int16_t)(view->touch[f] & 0xffff); }
static INLINE int16_t input_touchpad_y(const input_pad_view_t *view,
      unsigned f) { return (int16_t)(view->touch[f] >> 16); }

/* the touchpads of a driver that does not lend its pads, taken at a
 * poll's first ask */
static input_pad_view_t input_touchpad_copy[MAX_USERS];
static unsigned         input_touchpad_copy_gen[MAX_USERS];

/* Pad @pad's touchpad this poll, NULL where it has none */
static const input_pad_view_t *input_pad_touchpad(
      const input_device_driver_t *joypad, unsigned pad)
{
   const input_pad_view_t *view = NULL;
   if (!joypad || pad >= MAX_USERS)
      return NULL;
   if (joypad->view)
      view = joypad->view(pad);
   /* or a pad copied: under the HID source's, the driver's are */
   if (!view && joypad->get_touchpad)
   {
      input_pad_view_t *copy = &input_touchpad_copy[pad];
      /* +1: a copy is never taken for a poll before it is asked */
      if (input_touchpad_copy_gen[pad] != input_poll_generation + 1)
      {
         input_touchpad_copy_gen[pad] = input_poll_generation + 1;
         copy->touchpad = joypad->get_touchpad(pad, copy);
      }
      view = copy;
   }
   return (view && view->touchpad) ? view : NULL;
}

/* The touchpad's @n-th finger down from the first, -1 for none */
static INLINE int input_touchpad_nth(unsigned fingers, unsigned n)
{
   if (n == 0)
      return (fingers & 1) ? 0 : (fingers & 2) ? 1 : -1;
   return (n == 1 && fingers == 3) ? 1 : -1;
}

/* The touchpad's Buttons mode: the RetroPad buttons a click presses,
 * the left half's for a finger left of the middle, the right half's
 * for one right of it - both, with a finger on each, as a PlayStation
 * game reads it. Read where the driver keeps the pad, once a poll. */
static unsigned input_touchpad_halves(const settings_t *settings,
      const input_device_driver_t *joypad, unsigned joy_idx, unsigned port)
{
   const input_pad_view_t *view = input_pad_touchpad(joypad, joy_idx);
   unsigned bits                = 0;
   unsigned f;
   if (!view || !(view->touch_down & INPUT_PAD_TOUCH_PRESS))
      return 0;
   for (f = 0; f < 2; f++)
      if (view->touch_down & (1u << f))
         bits |= 1u << (input_touchpad_x(view, f) < 0
               ? settings->uints.input_touchpad_left[port]
               : settings->uints.input_touchpad_right[port]);
   return bits & 0xffff;
}

/* RETRO_DEVICE_TOUCHPAD */
static int16_t input_touchpad_device_state(
      const input_device_driver_t *joypad, unsigned joy_idx,
      unsigned idx, unsigned id)
{
   const input_pad_view_t *view = input_pad_touchpad(joypad, joy_idx);
   unsigned fingers;
   int f;

   /* one touchpad a pad */
   if (!view || idx >= 16)
      return 0;
   fingers = view->touch_down & 3;
   if (id == RETRO_DEVICE_ID_POINTER_COUNT)
      return (int16_t)((fingers & 1) + (fingers >> 1));
   if ((f = input_touchpad_nth(fingers, idx)) < 0)
      return 0;
   switch (id)
   {
      case RETRO_DEVICE_ID_POINTER_X:
         return input_touchpad_x(view, (unsigned)f);
      case RETRO_DEVICE_ID_POINTER_Y:
         return input_touchpad_y(view, (unsigned)f);
      case RETRO_DEVICE_ID_POINTER_PRESSED:
         return 1;
   }
   return 0;
}

static void input_touchpad_mouse_update(input_touchpad_mouse_t *m,
      const input_pad_view_t *view)
{
   unsigned i;
   int f = m->finger;

   m->gen     = input_poll_generation;
   m->move[0] = m->move[1] = 0;
   if (f < 0 || !(view->touch_down & (1 << f)))
   {
      /* a finger put down is followed from where it lands */
      f = (view->touch_down & 1) ? 0 : (view->touch_down & 2) ? 1 : -1;
      m->finger  = (int8_t)f;
      m->rest[0] = m->rest[1] = 0;
      if (f >= 0)
      {
         m->last[0] = input_touchpad_x(view, (unsigned)f);
         m->last[1] = input_touchpad_y(view, (unsigned)f);
      }
      return;
   }
   for (i = 0; i < 2; i++)
   {
      int32_t now = i ? input_touchpad_y(view, (unsigned)f)
                      : input_touchpad_x(view, (unsigned)f);
      int32_t d   = now - m->last[i] + m->rest[i];
      m->last[i]  = now;
      m->move[i]  = (int16_t)(d / INPUT_TOUCHPAD_MOUSE_DIV);
      m->rest[i]  = d - m->move[i] * INPUT_TOUCHPAD_MOUSE_DIV;
   }
}

/* @ret: what the port's own pointer or mouse says */
static int16_t input_touchpad_state(const input_device_driver_t *joypad,
      unsigned mode, unsigned port, unsigned joy_idx,
      unsigned device, unsigned idx, unsigned id, int16_t ret)
{
   const input_pad_view_t *view = input_pad_touchpad(joypad, joy_idx);
   unsigned fingers;

   if (!view)
      return ret;
   fingers = view->touch_down & 3;

   if (device == RETRO_DEVICE_POINTER)
   {
      int f;
      /* the pad's touches stand in for the screen's while it has any */
      if (mode != INPUT_TOUCHPAD_POINTER || !fingers)
         return ret;
      if (id == RETRO_DEVICE_ID_POINTER_COUNT)
         return (int16_t)((fingers & 1) + (fingers >> 1));
      if (id == RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN)
         return 0;
      if ((f = input_touchpad_nth(fingers, idx)) < 0)
         return 0;
      switch (id)
      {
         case RETRO_DEVICE_ID_POINTER_X:
            return input_touchpad_x(view, (unsigned)f);
         case RETRO_DEVICE_ID_POINTER_Y:
            return input_touchpad_y(view, (unsigned)f);
         case RETRO_DEVICE_ID_POINTER_PRESSED:
            return 1;
      }
      return 0;
   }

   if (device == RETRO_DEVICE_MOUSE && mode == INPUT_TOUCHPAD_MOUSE)
   {
      input_touchpad_mouse_t *m = &input_touchpad_mice[port];
      bool press                = (view->touch_down & INPUT_PAD_TOUCH_PRESS) != 0;
      int32_t v;
      if (m->gen != input_poll_generation)
         input_touchpad_mouse_update(m, view);
      switch (id)
      {
         case RETRO_DEVICE_ID_MOUSE_X:
         case RETRO_DEVICE_ID_MOUSE_Y:
            v = ret + m->move[id];
            return (int16_t)(v > 0x7fff ? 0x7fff : v < -0x8000 ? -0x8000 : v);
         case RETRO_DEVICE_ID_MOUSE_LEFT:
            return (int16_t)(ret || (press && fingers != 3));
         case RETRO_DEVICE_ID_MOUSE_RIGHT:
            return (int16_t)(ret || (press && fingers == 3));
      }
   }
   return ret;
}

static int16_t input_state_internal(
      input_driver_state_t *input_st,
      settings_t *settings,
      unsigned port, unsigned device,
      unsigned idx, unsigned id)
{
   rarch_joypad_info_t joypad_info;
   unsigned *input_remap_port_map          = settings->uints.input_remap_port_map[port];
   /* Clamped: the arrays walked below are [MAX_USERS] and the setting
    * comes from the config file. */
   uint8_t max_users                       = (settings->uints.input_max_users
         > MAX_USERS) ? MAX_USERS
         : (uint8_t)settings->uints.input_max_users;
   const input_device_driver_t *joypad     = INPUT_JOYPAD_FOR_READ(
         input_st, input_st->primary_joypad);
   uint8_t mapped_port                     = 0;
   int16_t result                          = 0;
   /* What the menu leaves held as it closes is the core hold's to keep
    * back, control by control; the core's input is not blocked for it. */
   bool input_blocked                      = (input_st->flags & INP_FLAG_BLOCK_LIBRETRO_INPUT) ? true : false;
   bool input_driver_analog_requested      = input_st->analog_requested[port]
         || input_remote_pad_active();
   bool bitmask_enabled                    = false;

   device                                 &= RETRO_DEVICE_MASK;
   bitmask_enabled                         =    (device == RETRO_DEVICE_JOYPAD)
                                             && (id == RETRO_DEVICE_ID_JOYPAD_MASK);

#ifdef HAVE_OPENXR
   /* The headset's laser is the whole of each core port its
    * controllers play on: OR'd with a sharer's mouse it would point
    * nowhere. */
   if (     (device == RETRO_DEVICE_POINTER || device == RETRO_DEVICE_LIGHTGUN)
         && input_openxr_pointer_owned())
   {
      unsigned i;
      int16_t res    = 0;
      uint32_t slots = 0;
      for (i = 0; input_remap_port_map[i] < MAX_USERS; i++)
      {
         unsigned user = input_remap_port_map[i];
         unsigned slot = settings->uints.input_joypad_index[user];
         if (user < max_users && slot < 32)
            slots |= 1u << slot;
      }
      if (input_openxr_pointer(slots, device, idx, id, &res))
         return input_blocked ? 0 : res;
   }
#endif

   /* Cache once; flag does not change during this function */
   {
      bool kb_mapping_blocked = !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED);

   /* Loop over all 'physical' ports mapped to specified
    * 'virtual' port index */
   while ((mapped_port = *(input_remap_port_map++)) < MAX_USERS)
   {
      int16_t ret                    = 0;
      int16_t port_result            = 0;
      uint8_t input_analog_dpad_mode = settings->uints.input_analog_dpad_mode[mapped_port];
      float input_analog_sensitivity = settings->floats.input_player_analog_sensitivity[mapped_port];

      joypad_info.axis_threshold     = settings->floats.input_player_axis_threshold[mapped_port];
      joypad_info.joy_idx            = settings->uints.input_joypad_index[mapped_port];
      if (joypad_info.joy_idx >= MAX_USERS)
         joypad_info.joy_idx         = 0;
      joypad_info.auto_binds         = input_autoconf_binds[joypad_info.joy_idx];

      /* Skip disabled input devices */
      if (mapped_port >= max_users)
         continue;

      /* If core has requested analog input, disable
       * analog to dpad mapping (unless forced) */
      input_analog_dpad_mode = (uint8_t)input_analog_dpad_mode_in_effect(
            input_analog_dpad_mode, input_driver_analog_requested);

      /* TODO/FIXME: This code is gibberish - a mess of nested
       * refactors that make no sense whatsoever. The entire
       * thing needs to be rewritten from scratch... */

      ret = input_state_wrap(
            input_st->current_driver,
            input_st->current_data,
            joypad,
            &joypad_info,
            (const retro_keybind_set *)input_config_binds,
            kb_mapping_blocked,
            mapped_port, device, idx, id);

      /* "Aim From Analog Stick": where the port's stick is held is
       * where its lightgun or pointer points, the stick's centre
       * being the screen's. The stick is read as it comes: a deadzone
       * would make the centre of the screen a place it snaps to. */
      if (     settings->uints.input_aim_stick[mapped_port]
            && (   device == RETRO_DEVICE_LIGHTGUN
                || (device == RETRO_DEVICE_POINTER && idx == 0)))
      {
         int axis = -1;
         if (device == RETRO_DEVICE_LIGHTGUN)
         {
            if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X)
               axis = RETRO_DEVICE_ID_ANALOG_X;
            else if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y)
               axis = RETRO_DEVICE_ID_ANALOG_Y;
            else if (id == RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN)
               ret  = 0; /* a stick is never off the screen */
         }
         else if (id == RETRO_DEVICE_ID_POINTER_X)
            axis = RETRO_DEVICE_ID_ANALOG_X;
         else if (id == RETRO_DEVICE_ID_POINTER_Y)
            axis = RETRO_DEVICE_ID_ANALOG_Y;
         else if (id == RETRO_DEVICE_ID_POINTER_PRESSED && !ret)
            /* the gun's trigger is the pointer's press */
            ret = input_state_wrap(
                  input_st->current_driver,
                  input_st->current_data,
                  joypad,
                  &joypad_info,
                  (const retro_keybind_set *)input_config_binds,
                  kb_mapping_blocked,
                  mapped_port, RETRO_DEVICE_LIGHTGUN, 0,
                  RETRO_DEVICE_ID_LIGHTGUN_TRIGGER);

         if (axis >= 0)
         {
            unsigned stick =
               (settings->uints.input_aim_stick[mapped_port] == INPUT_AIM_STICK_RIGHT)
               ? RETRO_DEVICE_INDEX_ANALOG_RIGHT : RETRO_DEVICE_INDEX_ANALOG_LEFT;
            ret = 0;
            if (joypad && !ret)
               ret = input_joypad_analog_axis(ANALOG_DPAD_NONE, 0.0f, 1.0f,
                     joypad, &joypad_info, mapped_port, stick, (unsigned)axis,
                     input_config_binds[mapped_port]);
         }
      }

      if (device == RETRO_DEVICE_TOUCHPAD)
         ret = input_touchpad_device_state(joypad, joypad_info.joy_idx,
               idx, id);
      else if (settings->uints.input_touchpad[mapped_port]
            && !input_st->touchpad_requested[port]
            && (device == RETRO_DEVICE_POINTER || device == RETRO_DEVICE_MOUSE))
         ret = input_touchpad_state(joypad,
               settings->uints.input_touchpad[mapped_port], mapped_port,
               joypad_info.joy_idx, device, idx, id, ret);

      /* Ignore analog sticks when using Analog to Digital */
      if (     (device == RETRO_DEVICE_ANALOG)
            && (input_analog_dpad_mode != ANALOG_DPAD_NONE))
         ret = 0;

      if (     (device == RETRO_DEVICE_ANALOG)
            && (ret == 0))
      {
         {
            if (idx == RETRO_DEVICE_INDEX_ANALOG_BUTTON)
            {
               if (id < RARCH_FIRST_CUSTOM_BIND)
               {
                  bool valid_bind = RETRO_KEYBIND_VALID(&input_config_binds[mapped_port][id]) &&
                        (id == settings->uints.input_remap_ids[mapped_port][id]);
                  /* Hardest pressure from buttons remapped onto this one. */
                  int16_t remapped = (int16_t)input_st->mapper.buttons[mapped_port].analog_buttons[id];

                  if (valid_bind)
                  {

                     if (joypad && (ret == 0))
                        ret = input_joypad_analog_button(mapped_port,
                              input_st->port_deadzone[mapped_port][1],
                              input_analog_sensitivity,
                              joypad, &joypad_info,
                              id,
                              &input_config_binds[mapped_port][id]);
                  }

                  if (remapped > ret)
                     ret = remapped;
               }
            }
            else
            {
               /* each stick is read whole, once a frame */

               if (joypad && (ret == 0))
                  ret = input_port_stick_axis(input_st,
                        input_analog_dpad_mode,
                        input_st->port_deadzone[mapped_port][0],
                        input_analog_sensitivity,
                        joypad,
                        &joypad_info,
                        mapped_port,
                        idx,
                        id,
                        input_config_binds[mapped_port]);
            }
         }
      }

      if (!input_blocked)
      {
         input_mapper_t *handle = &input_st->mapper;

         if (bitmask_enabled)
         {
            /* all sixteen at once where the port has nothing held or
             * on turbo; a button at a time where it has */
            if (!input_state_device_mask_plain(input_st, settings, handle,
                     ret, mapped_port, &port_result))
            {
               uint8_t i;
               for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
                  if (input_state_device(input_st,
                           settings, handle,
                           input_analog_dpad_mode, ret, mapped_port,
                           device, idx, i, true))
                     port_result |= (1 << i);
            }
         }
         else
            port_result = input_state_device(input_st,
                  settings, handle,
                  input_analog_dpad_mode, ret, mapped_port,
                  device, idx, id, false);

         /* Handle Analog to Digital: what the sticks press, worked
          * out once a frame */
         if (     (device == RETRO_DEVICE_JOYPAD)
               && (input_analog_dpad_mode != ANALOG_DPAD_NONE)
               && joypad
            )
         {
            uint16_t dpad_bits = (mapped_port < MAX_USERS)
               ? input_port_dpad_bits(input_st, input_analog_dpad_mode,
                     joypad, &joypad_info, mapped_port,
                     input_config_binds[mapped_port])
               : 0;
            if (bitmask_enabled)
               port_result |= dpad_bits;
            else if (id < 16 && (dpad_bits & (1u << id)))
            {
               /* Digital results are OR'd together by the caller, so
                * this must be a plain 1 - not the bind index, which
                * would leave stray high bits in the returned value */
               port_result = 1;
               result      = 1;
            }
         }
      }

      /* Digital values are represented by a bitmap;
       * we can just perform the logical OR of
       * successive samples.
       * Analog values are an integer corresponding
       * to the extent of the analog motion; these
       * cannot be OR'd together, we must instead
       * keep the value with the largest magnitude */
      if (device == RETRO_DEVICE_ANALOG)
      {
         if (result == 0)
            result = port_result;
         else
         {
            int16_t port_result_abs = (port_result >= 0)
               ? port_result : -port_result;
            int16_t result_abs      = (result >= 0)
               ? result      : -result;

            if (port_result_abs > result_abs)
               result = port_result;
         }
      }
      else
         result |= port_result;
   }
   } /* kb_mapping_blocked scope */

   return result;
}


#if defined(HAVE_MENU) || defined(HAVE_OVERLAY)
/* The stick values past which a stick is taken for a direction.
 *
 * The menu and the overlay each compared a stick's value, divided by
 * 0x7fff as a float, with the axis threshold: below minus the threshold
 * one way, above it the other - the overlay counting a value that
 * meets the threshold (@inclusive), the menu not. A stick reads one of
 * 65536 values, and the division only ever grows with the value, so
 * each comparison holds from some value on: these are those two values
 * - the greatest still below, the least already above - found by
 * bisection with that very comparison, so what is taken is the same
 * value for value, and a stick costs integer compares where it cost
 * divisions. Worked out again only when the threshold changes; with
 * none that any value passes, they are one outside what a stick reads. */
#define INPUT_STICK_IS_BELOW(v, threshold, inclusive) ((inclusive) \
      ? ((float)(int16_t)(v) / 0x7fff <= -(threshold)) \
      : ((float)(int16_t)(v) / 0x7fff <  -(threshold)))
#define INPUT_STICK_IS_ABOVE(v, threshold, inclusive) ((inclusive) \
      ? ((float)(int16_t)(v) / 0x7fff >=  (threshold)) \
      : ((float)(int16_t)(v) / 0x7fff >   (threshold)))

static void input_stick_limits(float threshold, bool inclusive,
      int *below, int *above)
{
   /* one remembered answer each: [0] the menu's, [1] the overlay's */
   static float for_threshold[2];
   static int   lim_below[2];
   static int   lim_above[2];
   static bool  have[2];
   unsigned n = inclusive ? 1 : 0;

   if (!have[n] || for_threshold[n] != threshold)
   {
      int lo, hi;

      /* the greatest value below: it holds for every value up to it */
      if (!INPUT_STICK_IS_BELOW(-0x8000, threshold, inclusive))
         lim_below[n] = -0x8000 - 1;
      else
      {
         lo = -0x8000;
         hi =  0x7fff;
         while (lo < hi)
         {
            int mid = lo + (hi - lo + 1) / 2;
            if (INPUT_STICK_IS_BELOW(mid, threshold, inclusive))
               lo = mid;
            else
               hi = mid - 1;
         }
         lim_below[n] = lo;
      }

      /* the least value above: it holds for every value from it */
      if (!INPUT_STICK_IS_ABOVE(0x7fff, threshold, inclusive))
         lim_above[n] = 0x7fff + 1;
      else
      {
         lo = -0x8000;
         hi =  0x7fff;
         while (lo < hi)
         {
            int mid = lo + (hi - lo) / 2;
            if (INPUT_STICK_IS_ABOVE(mid, threshold, inclusive))
               hi = mid;
            else
               lo = mid + 1;
         }
         lim_above[n] = lo;
      }

      for_threshold[n] = threshold;
      have[n]          = true;
   }
   *below = lim_below[n];
   *above = lim_above[n];
}
#endif

#ifdef HAVE_OVERLAY
/**
 * input_overlay_add_inputs:
 * @desc : pointer to overlay description
 * @ol_state : pointer to overlay state. If valid, inputs
 *             that are actually 'touched' on the overlay
 *             itself will displayed. If NULL, inputs from
 *             the device connected to 'port' will be displayed.
 * @port : when ol_state is NULL, specifies the port of
 *         the input device from which input will be
 *         displayed.
 *
 * Adds inputs from current_input to the overlay, so it's displayed
 * @return true if an input that is pressed will change the overlay
 */
static bool input_overlay_add_inputs_inner(overlay_desc_t *desc,
      input_driver_state_t *input_st,
      settings_t *settings,
      input_overlay_state_t *ol_state, unsigned port)
{
   switch(desc->type)
   {
      case OVERLAY_TYPE_BUTTONS:
         {
            unsigned i;
            for (i = 0; i < CUSTOM_BINDS_U32_COUNT; i++)
            {
               uint32_t mask = BITS_GET_ELEM(desc->button_mask, i);
               /* Command binds share the last word with custom binds. */
               if (i == CUSTOM_BINDS_U32_COUNT - 1)
                  mask &= UINT32_MAX >> (CUSTOM_BINDS_U32_COUNT * 32
                        - RARCH_CUSTOM_BIND_LIST_END);
               if (!mask)
                  continue;

               if (ol_state)
               {
                  /* A chord lights only when every required bit is held. */
                  if ((BITS_GET_ELEM(ol_state->buttons, i) & mask) != mask)
                  {
                     desc->touch_mask = 0;
                     return false;
                  }
               }
               else
               {
                  /* Query physical inputs in ascending bind order. */
                  do
                  {
                     unsigned id = i * 32 + (unsigned)compat_ctz(mask);
                     if (!input_state_internal(input_st, settings, port,
                              RETRO_DEVICE_JOYPAD, 0, id))
                     {
                        desc->touch_mask = 0;
                        return false;
                     }
                     mask &= mask - 1;
                  } while (mask);
               }
               desc->touch_mask |= 1u << OVERLAY_MAX_TOUCH;
            }

            return (desc->touch_mask != 0);
         }

      case OVERLAY_TYPE_ANALOG_LEFT:
      case OVERLAY_TYPE_ANALOG_RIGHT:
         if (ol_state)
         {
            unsigned index_offset = (desc->type == OVERLAY_TYPE_ANALOG_RIGHT) ? 2 : 0;
            desc->touch_mask     |= (
                   ol_state->analog[index_offset]
                 | ol_state->analog[index_offset + 1]) << OVERLAY_MAX_TOUCH;
         }
         else
         {
            unsigned index        = (desc->type == OVERLAY_TYPE_ANALOG_RIGHT)
               ? RETRO_DEVICE_INDEX_ANALOG_RIGHT
               : RETRO_DEVICE_INDEX_ANALOG_LEFT;
            int16_t analog_x      = input_state_internal(input_st, settings, port, RETRO_DEVICE_ANALOG,
                  index, RETRO_DEVICE_ID_ANALOG_X);
            int16_t analog_y      = input_state_internal(input_st, settings, port, RETRO_DEVICE_ANALOG,
                  index, RETRO_DEVICE_ID_ANALOG_Y);

            /* Only modify overlay delta_x/delta_y values
             * if we are monitoring input from a physical
             * controller */
            desc->delta_x         = (analog_x / (float)0x8000) * (desc->range_x / 2.0f);
            desc->delta_y         = (analog_y / (float)0x8000) * (desc->range_y / 2.0f);
         }

         /* fall-through */

      case OVERLAY_TYPE_ANALOG_L2:
      case OVERLAY_TYPE_ANALOG_R2:
      case OVERLAY_TYPE_DPAD_AREA:
      case OVERLAY_TYPE_ABXY_AREA:
         return (desc->touch_mask != 0);

      case OVERLAY_TYPE_KEYBOARD:
         {
            bool tmp    = false;
            if (ol_state)
            {
               if (OVERLAY_GET_KEY(ol_state, desc->retro_key_idx))
                  tmp   = true;
            }
            else
               tmp      = input_state_internal(input_st, settings, port,
                     RETRO_DEVICE_KEYBOARD, 0, desc->retro_key_idx);

            if (tmp)
            {
               desc->touch_mask |= (1 << OVERLAY_MAX_TOUCH);
               return true;
            }
         }
         break;

      default:
         break;
   }

   return false;
}

static bool input_overlay_add_inputs(input_overlay_t *ol,
      input_overlay_state_t *ol_state,
      input_driver_state_t *input_st,
      settings_t *settings,
      bool show_touched, unsigned port)
{
   size_t i;
   bool button_pressed      = false;

   /* Without touches, keys and axes are clear. A zero stick
    * threshold can still produce synthetic D-pad buttons. */
   if (show_touched && !ol_state->touch_count)
   {
      for (i = 0; i < CUSTOM_BINDS_U32_COUNT; i++)
         if (BITS_GET_ELEM(ol_state->buttons, i))
            break;
      if (i == CUSTOM_BINDS_U32_COUNT)
         return false;
   }

   for (i = 0; i < ol->active->size; i++)
   {
      overlay_desc_t *desc  = &(ol->active->descs[i]);
      if (ol->active->motions && (ol->active->motions[i].toggle ||
               (desc->rotation_range && ol->active->motions[i].hold_position)))
      {
         button_pressed |= ol->active->motions[i].latched;
         continue;
      }
      button_pressed       |= input_overlay_add_inputs_inner(
            desc, input_st,
            settings,
            show_touched
            ? ol_state
            : NULL,
            port);
   }

   return button_pressed;
}

/**
 * input_overlay_set_eightway_diagonal_sensitivity:
 *
 * Gets the slope limits defining each eightway type's diagonal zones.
 */
void input_overlay_set_eightway_diagonal_sensitivity(void)
{
   settings_t           *settings = config_get_ptr();
   input_driver_state_t *input_st = &input_driver_st;

   input_overlay_get_eightway_slope_limits(
         settings->uints.input_overlay_dpad_diagonal_sensitivity,
         &input_st->overlay_eightway_dpad_slopes[0],
         &input_st->overlay_eightway_dpad_slopes[1]);

   input_overlay_get_eightway_slope_limits(
         settings->uints.input_overlay_abxy_diagonal_sensitivity,
         &input_st->overlay_eightway_abxy_slopes[0],
         &input_st->overlay_eightway_abxy_slopes[1]);
}

/**
 * input_overlay_get_eightway_state:
 * @desc : overlay descriptor handle for an eightway area
 * @out : current input state to be OR'd with eightway state
 * @x_dist : X offset from eightway area center
 * @y_dist : Y offset from eightway area center
 *
 * Gets the eightway area's current input state based on (@x_dist, @y_dist).
 **/
static INLINE void input_overlay_get_eightway_state(
      const struct overlay_desc *desc,
      overlay_eightway_config_t *eightway,
      input_bits_t *out,
      float x_dist, float y_dist)
{
   uint32_t *data;
   unsigned dirs = overlay_vector_dirs(x_dist / desc->range_x, y_dist / desc->range_y,
         *eightway->slope_low, *eightway->slope_high);
   switch (dirs)
   {
      case OVERLAY_CONTACT_UP:    data = eightway->up.data; break;
      case OVERLAY_CONTACT_DOWN:  data = eightway->down.data; break;
      case OVERLAY_CONTACT_LEFT:  data = eightway->left.data; break;
      case OVERLAY_CONTACT_RIGHT: data = eightway->right.data; break;
      case OVERLAY_CONTACT_UP | OVERLAY_CONTACT_RIGHT:
         data = eightway->up_right.data; break;
      case OVERLAY_CONTACT_UP | OVERLAY_CONTACT_LEFT:
         data = eightway->up_left.data; break;
      case OVERLAY_CONTACT_DOWN | OVERLAY_CONTACT_RIGHT:
         data = eightway->down_right.data; break;
      default:
         data = eightway->down_left.data; break;
   }
   bits_or_bits(out->data, data, CUSTOM_BINDS_U32_COUNT);
}

/**
 * input_overlay_get_analog_state:
 * @out : Overlay input state to be modified
 * @desc : Overlay descriptor handle
 * @base : 0 or 2 for analog_left or analog_right
 * @x : X coordinate
 * @y : Y coordinate
 * @x_dist : X offset from analog center
 * @y_dist : Y offset from analog center
 * @first_touch : Set true if analog was not controlled in previous poll
 *
 * Gets the analog input state based on @x and @y, and applies to @out.
 */
static void input_overlay_get_analog_state(
      input_overlay_state_t *out, struct overlay_desc *desc,
      unsigned base, float x, float y, float *x_dist, float *y_dist,
      bool first_touch)
{
   float x_val, y_val;
   float x_val_sat, y_val_sat;

   /* Anchor steering to touchdown so grabbing off-centre never turns
    * the car. Ignore vertical drift even with stick recentering enabled. */
   if (desc->flags & OVERLAY_DESC_HORIZONTAL)
   {
      out->analog[base] = input_overlay_steer(desc, x, first_touch);
      *x_dist = desc->range_x * (out->analog[base] / 32767.0f);
      *y_dist = 0.0f;
      return;
   }

   if (first_touch)
      overlay_stick_origin((desc->stick.floating || desc->grip_pressed) ? 100 :
            config_get_ptr()->uints.input_overlay_analog_recenter_zone,
            x, y, desc->x_shift, desc->y_shift, desc->range_x, desc->range_y,
            &desc->steering_origin, &desc->stick_origin_y);

   *x_dist   = x - desc->steering_origin;
   *y_dist   = y - desc->stick_origin_y;
   x_val     = *x_dist / desc->range_x;
   y_val     = *y_dist / desc->range_y;
   x_val_sat = x_val   / desc->analog_saturate_pct;
   y_val_sat = y_val   / desc->analog_saturate_pct;

   if (desc->stick.gate)
   {
      overlay_stick_limit(desc->stick.gate, &x_val, &y_val);
      *x_dist = x_val * desc->range_x;
      *y_dist = y_val * desc->range_y;
   }
   overlay_stick_response(&desc->stick, &x_val_sat, &y_val_sat);
   if (desc->stick.reactive || desc->stick.haptics)
   {
      desc->stick_level = overlay_stick_level(desc->stick.gate, x_val_sat, y_val_sat);
      if (first_touch)
         desc->gate_state = 0;
      desc->gate_changed = desc->stick.haptics &&
            overlay_stick_gate_step(&desc->gate_state, desc->stick.gate,
                  desc->stick_level, x_val_sat, y_val_sat);
   }
   out->analog[base + 0] = x_val_sat * 32767.0f;
   out->analog[base + 1] = y_val_sat * 32767.0f;
}

/**
 * input_overlay_coords_inside_hitbox:
 * @desc                  : Overlay descriptor handle.
 * @x                     : X coordinate value.
 * @y                     : Y coordinate value.
 * @use_range_mod         : Set true to use range_mod hitbox
 *
 * Check whether the given @x and @y coordinates of the overlay
 * descriptor @desc is inside the overlay descriptor's hitbox.
 *
 * Returns: true (1) if X, Y coordinates are inside a hitbox,
 * otherwise false (0).
 **/
static bool input_overlay_coords_inside_hitbox(const struct overlay_desc *desc,
      float x, float y, bool use_range_mod)
{
   float range_x, range_y;

   if (use_range_mod)
   {
      range_x = desc->range_x_mod;
      range_y = desc->range_y_mod;
   }
   else
   {
      range_x = desc->range_x_hitbox;
      range_y = desc->range_y_hitbox;
   }

   switch (desc->hitbox)
   {
      case OVERLAY_HITBOX_RADIAL:
      {
         /* Ellipse. */
         float x_dist  = (x - desc->x_hitbox) / range_x;
         float y_dist  = (y - desc->y_hitbox) / range_y;
         float sq_dist = x_dist * x_dist + y_dist * y_dist;
         return (sq_dist <= 1.0f);
      }
      case OVERLAY_HITBOX_RECT:
         return
               (fabs(x - desc->x_hitbox) <= range_x)
            && (fabs(y - desc->y_hitbox) <= range_y);
      case OVERLAY_HITBOX_NONE:
         break;
   }
   return false;
}

/**
 * input_overlay_poll:
 * @out                   : Polled output data.
 * @touch_idx             : Touch pointer index.
 * @old_touch_idx         : Touch pointer index from previous poll, or -1.
 * @norm_x                : Normalized X coordinate.
 * @norm_y                : Normalized Y coordinate.
 * @touch_scale           : Overlay scale.
 *
 * Polls input overlay for a single touch pointer.
 *
 * @norm_x and @norm_y are the result of
 * video_driver_translate_coord_viewport().
 *
 * @return true if touch pointer is inside any hitbox
 **/
/* The ways a finger's contact covers on a D-pad or face-button area
 * (common/overlay_contact.h), from the contact the driver published
 * for touch @touch_idx; with none, the way its centre lies */
static void input_overlay_get_eightway_contact(const input_overlay_t *ol,
      const struct overlay_desc *desc, overlay_eightway_config_t *eightway,
      input_bits_t *out, int touch_idx, float x_dist, float y_dist,
      float touch_scale, unsigned contact_scale)
{
   video_viewport_t vp;
   unsigned dirs;
   unsigned major = 0;
   unsigned minor = 0;
   float angle    = 0.0f;
   float w        = 0.0f;
   float h        = 0.0f;

   vp.pos         = 0;
   vp.dims        = 0;
   vp.full_dims   = 0;
   if (     touch_idx >= 0
         && (unsigned)touch_idx < input_touch_contact_count
         && input_driver_poll_viewport(&vp))
   {
      /* the pointer's space: the window for a full-screen overlay, as
       * its touches are read, else the drawn area */
      unsigned dims = ((ol->active->flags & OVERLAY_FULL_SCREEN)
            || video_driver_get_views_layout()) ? vp.full_dims : vp.dims;
      w     = (float)VIDEO_SCALE_W(dims) * ol->active->mod_w * desc->range_x;
      h     = (float)VIDEO_SCALE_H(dims) * ol->active->mod_h * desc->range_y;
      if (w > 0.0f && h > 0.0f)
      {
         major = OVERLAY_CONTACT_MAJOR(input_touch_contacts[touch_idx]);
         minor = OVERLAY_CONTACT_MINOR(input_touch_contacts[touch_idx]);
         angle = OVERLAY_CONTACT_ANGLE(input_touch_angles[touch_idx]);
      }
   }

   dirs = overlay_contact_dirs(x_dist / desc->range_x, y_dist / desc->range_y,
         major, minor, angle,
         major ? touch_scale / w : 0.0f, major ? touch_scale / h : 0.0f,
         (float)contact_scale / 100.0f);

   if (dirs & OVERLAY_CONTACT_UP)
      bits_or_bits(out->data, eightway->up.data, ARRAY_SIZE(out->data));
   if (dirs & OVERLAY_CONTACT_DOWN)
      bits_or_bits(out->data, eightway->down.data, ARRAY_SIZE(out->data));
   if (dirs & OVERLAY_CONTACT_LEFT)
      bits_or_bits(out->data, eightway->left.data, ARRAY_SIZE(out->data));
   if (dirs & OVERLAY_CONTACT_RIGHT)
      bits_or_bits(out->data, eightway->right.data, ARRAY_SIZE(out->data));
}

static bool input_overlay_poll(
      input_overlay_t *ol,
      input_overlay_state_t *out,
      int touch_idx, int old_touch_idx,
      int16_t norm_x, int16_t norm_y, float touch_scale)
{
   size_t i, j;
   bool use_range_mod;
   struct overlay_desc *descs = ol->active->descs;
   unsigned int highest_prio  = 0;
   bool any_hitbox_pressed    = false;

   /* norm_x and norm_y is in [-0x7fff, 0x7fff] range,
    * like RETRO_DEVICE_POINTER. */
   float x = (float)(norm_x + 0x7fff) / 0xffff;
   float y = (float)(norm_y + 0x7fff) / 0xffff;

   x -= ol->active->mod_x;
   y -= ol->active->mod_y;
   x /= ol->active->mod_w;
   y /= ol->active->mod_h;

   x *= touch_scale;
   y *= touch_scale;

   for (i = 0; i < ol->active->size; i++)
   {
      float x_dist, y_dist;
      unsigned int base         = 0;
      unsigned int desc_prio    = 0;
      struct overlay_desc *desc = &descs[i];

      /* Use range_mod if this touch pointer contributed
       * to desc's touch_mask in the previous poll */
      use_range_mod = (old_touch_idx != -1)
            && BIT32_GET(desc->old_touch_mask, old_touch_idx);

      /* A second finger cannot reset a wheel or floating stick origin. */
      if (((desc->flags & OVERLAY_DESC_HORIZONTAL) || desc->stick.floating || desc->grip)
            && !use_range_mod && (desc->old_touch_mask || desc->touch_mask)
            && (desc->type == OVERLAY_TYPE_ANALOG_LEFT ||
                desc->type == OVERLAY_TYPE_ANALOG_RIGHT))
         continue;

      if (!input_overlay_coords_inside_hitbox(desc, x, y, use_range_mod))
         continue;

      /* Check for exclusive hitbox, which blocks other input.
       * range_mod_exclusive has priority over exclusive. */
      if (use_range_mod && (desc->flags & OVERLAY_DESC_RANGE_MOD_EXCLUSIVE))
         desc_prio = 2;
      else if (desc->flags & OVERLAY_DESC_EXCLUSIVE)
         desc_prio = 1;

      if (highest_prio > desc_prio)
         continue;

      if (desc_prio > highest_prio)
      {
         highest_prio = desc_prio;
         memset(out, 0, offsetof(input_overlay_state_t, touch));
         for (j = 0; j < i; j++)
            BIT32_CLEAR(descs[j].touch_mask, touch_idx);
      }

      BIT32_SET(desc->touch_mask, touch_idx);
      x_dist = x - desc->x_shift;
      y_dist = y - desc->y_shift;

      switch (desc->type)
      {
         case OVERLAY_TYPE_BUTTONS:
            if (ol->active->motions && ol->active->motions[i].toggle)
               break;
            if (ol->active->motions && ol->active->motions[i].threshold)
            {
               struct overlay_v2_motion *m = &ol->active->motions[i];
               /* Bottom is rest, top is fully depressed. Wait for exclusive
                * hitbox arbitration before contributing the button mask. */
               int16_t travel = input_overlay_slide_travel(desc, y);
               if (travel > m->travel)
                  m->travel = travel;
               break;
            }
            bits_or_bits(out->buttons.data,
                  desc->button_mask.data,
                  ARRAY_SIZE(desc->button_mask.data));

            if (BIT256_GET(desc->button_mask, RARCH_OVERLAY_NEXT))
               ol->next_index = desc->next_index;
            break;
         case OVERLAY_TYPE_KEYBOARD:
            if (desc->retro_key_idx < RETROK_LAST)
               OVERLAY_SET_KEY(out, desc->retro_key_idx);
            break;
         case OVERLAY_TYPE_DPAD_AREA:
         case OVERLAY_TYPE_ABXY_AREA:
            /* Gate on eightway_config because task_overlay_desc_
             * populate_eightway_config can legitimately fail its
             * calloc under OOM and leave this field NULL for an
             * area-type desc that requires it.  Without the
             * gate input_overlay_get_eightway_state NULL-derefs
             * on eightway->slope_high below. */
            if (desc->eightway_config)
            {
               settings_t *settings = config_get_ptr();
               unsigned method      = (desc->type == OVERLAY_TYPE_DPAD_AREA)
                  ? settings->uints.input_overlay_dpad_method
                  : settings->uints.input_overlay_abxy_method;
               if (method != OVERLAY_CONTACT_METHOD_AREA)
                  input_overlay_get_eightway_state(
                        desc, desc->eightway_config,
                        &out->buttons, x_dist, y_dist);
               if (method != OVERLAY_CONTACT_METHOD_VECTOR)
                  input_overlay_get_eightway_contact(ol, desc,
                        desc->eightway_config, &out->buttons, touch_idx,
                        x_dist, y_dist, touch_scale,
                        settings->uints.input_overlay_contact_scale);
            }
            break;
         case OVERLAY_TYPE_ANALOG_L2:
         case OVERLAY_TYPE_ANALOG_R2:
            {
               int16_t travel = input_overlay_pedal(desc, x_dist, y_dist);
               out->triggers[desc->type == OVERLAY_TYPE_ANALOG_R2] = travel;
               if (desc->detents)
               {
                  float position = travel * (2.0f / 32767.0f) - 1.0f;
                  if (desc->flags & OVERLAY_DESC_INVERT)
                     position = -position;
                  x_dist = position * desc->range_x;
                  y_dist = position * desc->range_y;
               }
               /* Two pedals may share a binding. Only this pedal's own
                * touches should drive its appearance and detent. */
               if ((ol->active->flags & OVERLAY_HAS_TRAVEL)
                     && travel > ol->active->motions[i].travel)
                  ol->active->motions[i].travel = travel;
            }
            /* The pedal face travels less than the finger so the user
             * can still see the track endpoints under their thumb. */
            if (desc->flags & OVERLAY_DESC_HORIZONTAL)
            {
               x_dist = (desc->fader ? 1.0f : 0.25f) * clamp_float(x_dist, -desc->range_x, desc->range_x);
               y_dist = 0.0f;
            }
            else
            {
               x_dist = 0.0f;
               y_dist = (desc->fader ? 1.0f : 0.25f) * clamp_float(y_dist, -desc->range_y, desc->range_y);
            }
            break;
         case OVERLAY_TYPE_ANALOG_RIGHT:
            base = 2;
            /* fall-through */
         default:
            if (desc->rotation_range && ol->active->motions && ol->active->motions[i].hold_position)
            {
               struct overlay_v2_motion *m = &ol->active->motions[i];
               m->travel = input_overlay_selector(desc, m, x, !use_range_mod);
               out->analog[base] = m->travel;
               break;
            }
            if (desc->grip && desc->stick.grip_button != OVERLAY_GRIP_OFF)
            {
               if (!use_range_mod)
                  desc->grip_pressed = overlay_grip_hit(x_dist, y_dist,
                        desc->visual_range_x, desc->visual_range_y);
               if (desc->grip_pressed)
               {
                  unsigned button = desc->stick.grip_button == OVERLAY_GRIP_SHOULDER
                     ? (base ? RETRO_DEVICE_ID_JOYPAD_R : RETRO_DEVICE_ID_JOYPAD_L)
                     : (base ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2);
                  BIT256_SET(out->buttons, button);
               }
            }
            input_overlay_get_analog_state(
                  out, desc, base, x, y,
                  &x_dist, &y_dist, !use_range_mod);
            break;
      }

      if (desc->flags & OVERLAY_DESC_MOVABLE)
      {
         desc->delta_x = clamp_float(x_dist, -desc->range_x, desc->range_x)
            * ol->active->mod_w;
         desc->delta_y = clamp_float(y_dist, -desc->range_y, desc->range_y)
            * ol->active->mod_h;
         if (desc->stick.travel)
         {
            desc->delta_x *= desc->stick.travel * 0.01f;
            desc->delta_y *= desc->stick.travel * 0.01f;
         }
         if (desc->stick.floating)
         {
            float dx = (desc->steering_origin - desc->x_shift) * ol->active->mod_w;
            float dy = (desc->stick_origin_y - desc->y_shift) * ol->active->mod_h;
            desc->delta_x += dx;
            desc->delta_y += dy;
            if (desc->floating_ring)
            {
               desc[-1].delta_x = dx;
               desc[-1].delta_y = dy;
            }
         }
      }

      any_hitbox_pressed = true;
   }

   if (ol->flags & INPUT_OVERLAY_BLOCKED)
      memset(out, 0, offsetof(input_overlay_state_t, touch));

   return any_hitbox_pressed;
}

/**
 * input_overlay_update_desc_geom:
 * @ol                    : overlay handle.
 * @desc                  : overlay descriptors handle.
 *
 * Update input overlay descriptors' vertex geometry.
 **/
static void input_overlay_update_desc_geom(input_overlay_t *ol,
      struct overlay_desc *desc)
{
   struct overlay_v2_motion *m = ol->active->motions
      ? &ol->active->motions[desc - ol->active->descs] : NULL;
   float scale = (m && m->duration_ms) ? m->visual_scale : 1.0f;
   if ((m && m->keycap) || !(desc->flags & OVERLAY_DESC_HAS_IMAGE)
         || (!(desc->flags & OVERLAY_DESC_MOVABLE) && !(m && m->duration_ms)))
      return;
   if (desc->stick.reactive && ol->iface->set_tint)
   {
      uint8_t level = desc->touch_mask ? desc->stick_level : 0;
      if (level != desc->sent_level || (m && m->rainbow))
      {
         uint32_t rgb = m && m->rainbow ?
               overlay_v2_rainbow_rgb(m->phase_us, m->duration_ms) : 0xffffffu;
         ol->iface->set_tint(ol->iface_data, desc->image_index,
               overlay_stick_tint(rgb, level));
         desc->sent_level = level;
      }
   }
   if (desc->shaft && ol->iface->vertex_geom && desc->image_index)
   {
      /* The floating socket was submitted immediately before this cap. */
      float bx = desc->floating_ring ? desc[-1].sent_dx : 0;
      float by = desc->floating_ring ? desc[-1].sent_dy : 0;
      if (desc->floating_ring || desc->delta_x != desc->sent_dx ||
            desc->delta_y != desc->sent_dy)
      {
         float dx = desc->mod_w > 0 ? (desc->delta_x-bx)/desc->mod_w : 0;
         float dy = desc->mod_h > 0 ? (desc->delta_y-by)/desc->mod_h : 0;
         float length = sqrtf(dx*dx + dy*dy);
         float w = desc->mod_w * length, h = desc->mod_h * length;
         if (length > 0 && ol->iface->vertex_rotate)
            ol->iface->vertex_rotate(ol->iface_data, desc->image_index-1,
                  desc->mod_x + (desc->mod_w-w+bx+desc->delta_x)*0.5f,
                  desc->mod_y + (desc->mod_h-h+by+desc->delta_y)*0.5f,
                  w, h, (float)atan2(dy, dx));
         else
            ol->iface->vertex_geom(ol->iface_data, desc->image_index-1, 0, 0, 0, 0);
      }
   }
   if (desc->grip && desc->stick.grip_button != OVERLAY_GRIP_OFF && ol->iface->vertex_geom)
   {
      bool lit = desc->touch_mask && desc->grip_pressed && !(ol->flags & INPUT_OVERLAY_BLOCKED);
      if (lit && (!desc->grip_lit || desc->delta_x != desc->sent_dx ||
               desc->delta_y != desc->sent_dy || (m && scale != m->sent_scale)))
      {
         float w = desc->mod_w * scale, h = desc->mod_h * scale;
         ol->iface->vertex_geom(ol->iface_data, desc->image_index + 1,
               desc->mod_x + desc->delta_x + (desc->mod_w-w)*0.5f + OVERLAY_GRIP_LIGHT_X*w,
               desc->mod_y + desc->delta_y + (desc->mod_h-h)*0.5f + OVERLAY_GRIP_LIGHT_Y*h,
               OVERLAY_GRIP_LIGHT_SIZE*w, OVERLAY_GRIP_LIGHT_SIZE*h);
      }
      else if (!lit && desc->grip_lit)
         ol->iface->vertex_geom(ol->iface_data, desc->image_index + 1, 0, 0, 0, 0);
      desc->grip_lit = lit;
   }
   if (ol->iface->vertex_geom && (desc->delta_x != desc->sent_dx
            || desc->delta_y != desc->sent_dy
            || (m && m->duration_ms && scale != m->sent_scale)))
   {
      float w = desc->mod_w * scale;
      float h = desc->mod_h * scale;
      float x = desc->mod_x + (desc->mod_w - w) * 0.5f;
      float y = desc->mod_y + (desc->mod_h - h) * 0.5f;
      if (desc->track_light && ol->iface->set_tint &&
            (desc[-1].flags & OVERLAY_DESC_HAS_IMAGE))
      {
         bool horizontal = (desc->flags & OVERLAY_DESC_HORIZONTAL) != 0;
         float range = horizontal ? desc->range_x * ol->active->mod_w
               : desc->range_y * ol->active->mod_h;
         float offset = horizontal ? desc->delta_x : desc->delta_y;
         if (desc->flags & OVERLAY_DESC_INVERT)
            offset = -offset;
         ol->iface->set_tint(ol->iface_data, desc[-1].image_index,
               overlay_v2_track_tint(range > 0 ? offset / range : 0));
      }
      if (m && m->fixed_rim)
         y += desc->mod_h * overlay_v2_cap_drop(scale);
      if (desc->rotation_range)
      {
         float travel = desc->range_x * ol->active->mod_w;
         float turn = travel > 0.0f ? desc->delta_x / travel : 0.0f;
         if (ol->iface->vertex_rotate)
            ol->iface->vertex_rotate(ol->iface_data, desc->image_index,
                  x, y, w, h, turn * desc->rotation_range * (float)(M_PI / 180.0));
         else
            ol->iface->vertex_geom(ol->iface_data, desc->image_index,
                  x + turn * w * 0.05f, y, w, h);
      }
      else
         ol->iface->vertex_geom(ol->iface_data, desc->image_index,
               x + desc->delta_x, y + desc->delta_y, w, h);
      desc->sent_dx = desc->delta_x;
      desc->sent_dy = desc->delta_y;
      if (m)
         m->sent_scale = scale;
   }

   desc->delta_x = 0.0f;
   desc->delta_y = 0.0f;
}


#ifdef HAVE_RPNG
/* Show one frame of a two-frame APNG, from the pair composed at load.
 * The pair is the pack's and never written again, so the surface
 * uploads the frame from where it lies, the video thread included.
 * False when the surface is still the video thread's or the submit
 * failed: the caller keeps its current state, so the next poll tries
 * again instead of the press or release being lost. */
static bool input_overlay_update_apng_frame(input_overlay_t *ol,
      size_t i, int target_frame)
{
   gfx_surface_t *s    = (gfx_surface_t*)ol->surfaces[i];
   const uint32_t *pix = ol->anim_2frame_pix[i];
   gfx_surface_src_t src;

   if (!pix || !s || s->inflight)
      return false;

   /* the second frame is past the first and the two shared rows */
   src.pixels       = pix + (target_frame
         ? VIDEO_SCALE_AREA(s->dims) + 2 * VIDEO_SCALE_W(s->dims) : 0);
   src.payload      = NULL;
   src.payload_free = NULL;
   src.pixfmt       = IMAGE_PIXFMT_8888;
   src.rgba         = ol->images[i]->supports_rgba;
   switch (gfx_surface_submit_external(s, &src, NULL, NULL))
   {
      case GFX_SURFACE_SUBMIT_DONE:
      case GFX_SURFACE_SUBMIT_QUEUED:
         return true;
      default:
         break;
   }
   return false;
}

/* Update every two-frame APNG to the frame matching its aggregated
 * press state. Called after desc press state has been collected. */
static void input_overlay_update_2frame(input_overlay_t *ol)
{
   size_t i;

   if (!(ol->flags & INPUT_OVERLAY_HAS_PAIRS) || !ol->surfaces)
      return;

   for (i = 0; i < ol->num_images; i++)
   {
      uint8_t target;
      if (!ol->anim_2frame[i])
         continue;

      target = ol->anim_2frame_pressed[i] ? 1 : 0;
      if (ol->anim_2frame_cur[i] != target)
      {
         /* one texture with both: the rectangle moves */
         if (ol->anim_2frame[i] == INPUT_OVERLAY_2FRAME_ATLAS)
         {
            ol->anim_2frame_cur[i] = target;
            input_overlay_atlas_frames(ol, i);
         }
         else if (input_overlay_update_apng_frame(ol, i, target))
            ol->anim_2frame_cur[i] = target;
      }
      ol->anim_2frame_pressed[i] = 0;
   }
}

/* An image's surface, as the pack made it at upload. */
static gfx_surface_t *input_overlay_anim_surface(void *user, unsigned dims,
      unsigned num_slots, uint32_t pixfmt)
{
   gfx_surface_t *s = (gfx_surface_t*)*(void**)user;
   if (     !s || s->dims != dims || s->num_slots < num_slots
         || s->pixfmt != pixfmt)
      return NULL;
   return s;
}

/* The texture handle stands across frames: nothing to adopt. */
static void input_overlay_anim_shown(void *user, gfx_surface_t *s)
{
   (void)user;
   (void)s;
}

/* Advance every animated image of the pack whose frame is due, once
 * per input poll on the main thread. A frame is composed by the
 * stream into the image's slot and submitted: the texture is updated
 * in place, so the page's handles stand and a page switch is still an
 * upload of nothing. A slot still with the video thread means the
 * frame is skipped rather than waited for - the overlay is a control
 * surface, and a late button image is worse than a dropped one. */
void input_overlay_animate(input_overlay_t *ol, retro_time_t now)
{
   size_t i;

   if (     !ol
         || !ol->anim_stream
         || !ol->anim_player
         || !(ol->flags & INPUT_OVERLAY_ENABLE)
         || !ol->surfaces)
      return;

   for (i = 0; i < ol->num_images; i++)
   {
      gfx_surface_player_t *gsp = (gfx_surface_player_t*)ol->anim_player[i];
      gfx_surface_t *s          = (gfx_surface_t*)ol->surfaces[i];

      if (!ol->anim_stream[i] || !s || !s->num_slots)
         continue;
      /* Two-frame APNGs are driven by desc press state, not time. */
      if (ol->anim_2frame && ol->anim_2frame[i])
         continue;
      /* A frame the driver dropped goes again before the next one;
       * the schedule ran on as if it had been shown. */
      if (ol->anim_resend[i])
      {
         if (!s->inflight)
            input_overlay_anim_submit(ol, i);
         continue;
      }
      if (!gsp)
      {
         gfx_surface_player_cbs_t cb;
         cb.user    = &ol->surfaces[i];
         cb.surface = input_overlay_anim_surface;
         cb.shown   = input_overlay_anim_shown;
         cb.feed    = NULL;
         cb.feed_user = NULL;
         /* Overlays loop whatever the file says: an animated control
          * surface is for that. */
         if (!(gsp = gfx_surface_player_new(ol->anim_stream[i],
               IMAGE_TYPE_PNG, 0, &ol->surfaces[i], &cb,
               VIDEO_PLAYER_INLINE)))
            continue;
         ol->anim_player[i] = gsp;
      }
      video_player_poll(gsp->vp, now);
   }
}
#endif

/* Explicit procedural indicators stay dark when the LED driver is off.
 * The alpha pass ignores the slot map for packs with named LEDs. */
static const unsigned *input_overlay_led_map(const input_overlay_t *ol)
{
   if (!(input_driver_st.flags & INP_FLAG_OVERLAY_LEDS)
         && !(ol && ol->active && (ol->flags & INPUT_OVERLAY_HAS_LEDS)
            && (ol->active->flags & OVERLAY_HAS_SHAPES)))
      return NULL;
   return config_get_ptr()->uints.led_map;
}

/**
 * input_overlay_post_poll:
 *
 * Called after all the input_overlay_poll() calls to
 * update alpha mods for pressed/unpressed controls
 **/
static void input_overlay_post_poll(
      input_overlay_t *ol,
      bool show_input, float opacity)
{
   size_t i;

   input_overlay_alpha_pass(ol, opacity, show_input, opacity,
         input_driver_st.overlay_leds_lit, input_overlay_led_map(ol));

   for (i = 0; i < ol->active->size; i++)
   {
      struct overlay_desc *desc = &ol->active->descs[i];

#ifdef HAVE_RPNG
      /* A two-frame APNG shares its press state across every desc
       * that uses the same image. The anim arrays are per unique
       * image of the pack, not per page entry, so they are indexed
       * by pack_image_index rather than image_index. */
      if (     desc->touch_mask != 0
            && (ol->flags & INPUT_OVERLAY_HAS_PAIRS)
            && (desc->flags & OVERLAY_DESC_HAS_IMAGE)
            && desc->pack_image_index < ol->num_images
            && ol->anim_2frame[desc->pack_image_index])
         ol->anim_2frame_pressed[desc->pack_image_index] = 1;
#endif

      input_overlay_update_desc_geom(ol, desc);

      desc->old_touch_mask = desc->touch_mask;
      desc->touch_mask     = 0;
   }

#ifdef HAVE_RPNG
   input_overlay_update_2frame(ol);
#endif
}

static void input_overlay_desc_init_hitbox(struct overlay_desc *desc)
{
   desc->x_hitbox       =
         ((desc->x_shift + desc->range_x * desc->reach_right) +
          (desc->x_shift - desc->range_x * desc->reach_left)) / 2.0f;

   desc->y_hitbox       =
         ((desc->y_shift + desc->range_y * desc->reach_down) +
          (desc->y_shift - desc->range_y * desc->reach_up)) / 2.0f;

   desc->range_x_hitbox =
         (desc->range_x * desc->reach_right +
          desc->range_x * desc->reach_left) / 2.0f;

   desc->range_y_hitbox =
         (desc->range_y * desc->reach_down +
          desc->range_y * desc->reach_up) / 2.0f;

   desc->range_x_mod    = desc->range_x_hitbox * desc->range_mod;
   desc->range_y_mod    = desc->range_y_hitbox * desc->range_mod;
}

/**
 * input_overlay_scale:
 * @ol                    : Overlay handle.
 * @layout                : Scale + offset factors.
 *
 * Scales the overlay and all its associated descriptors
 * and applies any aspect ratio/offset factors.
 **/
static void input_overlay_scale(struct overlay *ol,
      const overlay_layout_t *layout)
{
   size_t i;

   ol->mod_w = ol->w * layout->x_scale;
   ol->mod_h = ol->h * layout->y_scale;
   ol->mod_x = (ol->center_x + (ol->x - ol->center_x) *
         layout->x_scale) + layout->x_offset;
   ol->mod_y = (ol->center_y + (ol->y - ol->center_y) *
         layout->y_scale) + layout->y_offset;

   for (i = 0; i < ol->size; i++)
   {
      struct overlay_desc *desc = &ol->descs[i];
      float x_shift_offset      = 0.0f;
      float y_shift_offset      = 0.0f;
      float scale_w;
      float scale_h;
      float adj_center_x;
      float adj_center_y;

      /* Apply 'x separation' factor */
      if (desc->x < (0.5f - 0.0001f))
         x_shift_offset = layout->x_separation * -1.0f;
      else if (desc->x > (0.5f + 0.0001f))
         x_shift_offset = layout->x_separation;

      desc->x_shift     = desc->x + x_shift_offset;

      /* Apply 'y separation' factor */
      if (desc->y < (0.5f - 0.0001f))
         y_shift_offset = layout->y_separation * -1.0f;
      else if (desc->y > (0.5f + 0.0001f))
         y_shift_offset = layout->y_separation;

      desc->y_shift     = desc->y + y_shift_offset;

      scale_w           = ol->mod_w * desc->visual_range_x;
      scale_h           = ol->mod_h * desc->visual_range_y;
      adj_center_x      = ol->mod_x + desc->x_shift * ol->mod_w;
      adj_center_y      = ol->mod_y + desc->y_shift * ol->mod_h;

      desc->mod_w       = 2.0f * scale_w;
      desc->mod_h       = 2.0f * scale_h;
      desc->mod_x       = adj_center_x - scale_w;
      desc->mod_y       = adj_center_y - scale_h;

      input_overlay_desc_init_hitbox(desc);
   }
}

static void input_overlay_parse_layout(
      const struct overlay *ol,
      const overlay_layout_desc_t *layout_desc,
      float display_aspect_ratio,
      overlay_layout_t *overlay_layout)
{
   /* Set default values */
   overlay_layout->x_scale      = 1.0f;
   overlay_layout->y_scale      = 1.0f;
   overlay_layout->x_separation = 0.0f;
   overlay_layout->y_separation = 0.0f;
   overlay_layout->x_offset     = 0.0f;
   overlay_layout->y_offset     = 0.0f;

   /* Perform auto-scaling, if required */
   if (layout_desc->auto_scale)
   {
      /* Sanity check - if scaling is blocked,
       * or aspect ratios are invalid, then we
       * can do nothing */
      if (   (ol->flags & OVERLAY_BLOCK_SCALE)
          || (ol->aspect_ratio <= 0.0f)
          || (display_aspect_ratio <= 0.0f))
         return;

      /* If display is wider than overlay,
       * reduce width */
      if (display_aspect_ratio > ol->aspect_ratio)
      {
         overlay_layout->x_scale = ol->aspect_ratio /
               display_aspect_ratio;

         if (overlay_layout->x_scale <= 0.0f)
         {
            overlay_layout->x_scale = 1.0f;
            return;
         }

         /* If auto-scale X separation is enabled, move elements
          * horizontally towards the edges of the screen */
         if (ol->flags & OVERLAY_AUTO_X_SEPARATION)
            overlay_layout->x_separation = ((1.0f / overlay_layout->x_scale) - 1.0f) * 0.5f;
      }
      /* If display is taller than overlay,
       * reduce height */
      else
      {
         overlay_layout->y_scale = display_aspect_ratio /
               ol->aspect_ratio;

         if (overlay_layout->y_scale <= 0.0f)
         {
            overlay_layout->y_scale = 1.0f;
            return;
         }

         /* If auto-scale Y separation is enabled, move elements
          * vertically towards the edges of the screen */
         if (ol->flags & OVERLAY_AUTO_Y_SEPARATION)
            overlay_layout->y_separation = ((1.0f / overlay_layout->y_scale) - 1.0f) * 0.5f;
      }

      return;
   }

   /* Regular 'manual' scaling/position adjustment
    * > Landscape display orientations */
   if (display_aspect_ratio > 1.0f)
   {
      float scale              = layout_desc->scale_landscape;
      float aspect_adjust      = layout_desc->aspect_adjust_landscape;
      /* Note: Y offsets have their sign inverted,
       * since from a usability perspective positive
       * values should move the overlay upwards */
      overlay_layout->x_offset = layout_desc->x_offset_landscape;
      overlay_layout->y_offset = layout_desc->y_offset_landscape * -1.0f;

      if (!(ol->flags & OVERLAY_BLOCK_X_SEPARATION))
         overlay_layout->x_separation = layout_desc->x_separation_landscape;
      if (!(ol->flags & OVERLAY_BLOCK_Y_SEPARATION))
         overlay_layout->y_separation = layout_desc->y_separation_landscape;

      if (!(ol->flags & OVERLAY_BLOCK_SCALE))
      {
         /* In landscape orientations, aspect correction
          * adjusts the overlay width */
         overlay_layout->x_scale = (aspect_adjust >= 0.0f) ?
               (scale * (aspect_adjust + 1.0f)) :
               (scale / ((aspect_adjust * -1.0f) + 1.0f));
         overlay_layout->y_scale = scale;
      }
   }
   /* > Portrait display orientations */
   else
   {
      float scale              = layout_desc->scale_portrait;
      float aspect_adjust      = layout_desc->aspect_adjust_portrait;

      overlay_layout->x_offset = layout_desc->x_offset_portrait;
      overlay_layout->y_offset = layout_desc->y_offset_portrait * -1.0f;

      if (!(ol->flags & OVERLAY_BLOCK_X_SEPARATION))
         overlay_layout->x_separation = layout_desc->x_separation_portrait;
      if (!(ol->flags & OVERLAY_BLOCK_Y_SEPARATION))
         overlay_layout->y_separation = layout_desc->y_separation_portrait;

      if (!(ol->flags & OVERLAY_BLOCK_SCALE))
      {
         /* In portrait orientations, aspect correction
          * adjusts the overlay height */
         overlay_layout->x_scale = scale;
         overlay_layout->y_scale = (aspect_adjust >= 0.0f) ?
               (scale * (aspect_adjust + 1.0f)) :
               (scale / ((aspect_adjust * -1.0f) + 1.0f));
      }
   }
}

static void input_overlay_set_vertex_geom(input_overlay_t *ol)
{
   size_t i;

   if (!ol->iface->vertex_geom)
      return;

   if (ol->active->flags & OVERLAY_HAS_BASE_IMAGE)
      ol->iface->vertex_geom(ol->iface_data, 0,
            ol->active->mod_x, ol->active->mod_y,
            ol->active->mod_w, ol->active->mod_h);

   for (i = 0; i < ol->active->size; i++)
   {
      struct overlay_desc *desc = &ol->active->descs[i];
      struct overlay_v2_motion *m = ol->active->motions ? &ol->active->motions[i] : NULL;
      if (m && desc->stick.spring)
         m->spring.x = m->spring.y = 0;
      desc->sent_dx = m && m->toggle == 2
         ? input_overlay_switch_offset(m, desc, ol->active->mod_w) : 0.0f;
      if (desc->flags & OVERLAY_DESC_HAS_IMAGE)
      {
         if (m && m->keycap)
         {
            m->pressed = false;
            input_overlay_key_legend(ol, desc, m,
                  input_overlay_shift_active(ol, INPUT_OVERLAY_ST(ol)), true);
            if (m->preview_index)
            {
               m->preview_visible = false;
               ol->iface->vertex_geom(ol->iface_data, m->preview_index, 0, 0, 0, 0);
            }
            desc->sent_level = 0;
            if (ol->iface->set_tint)
               ol->iface->set_tint(ol->iface_data, desc->image_index, 0xffffffu);
         }
         if (desc->stick.reactive && ol->iface->set_tint)
         {
            desc->sent_level = 0;
            ol->iface->set_tint(ol->iface_data, desc->image_index,
                  overlay_stick_tint(0xffffffu, 0));
         }
         if (desc->track_light && ol->iface->set_tint &&
               (desc[-1].flags & OVERLAY_DESC_HAS_IMAGE))
            ol->iface->set_tint(ol->iface_data, desc[-1].image_index,
                  overlay_v2_track_tint(0));
         if (desc->grip && desc->stick.grip_button != OVERLAY_GRIP_OFF)
         {
            desc->grip_lit = false;
            ol->iface->vertex_geom(ol->iface_data, desc->image_index + 1, 0, 0, 0, 0);
         }
         if (desc->shaft && desc->image_index)
            ol->iface->vertex_geom(ol->iface_data, desc->image_index-1, 0, 0, 0, 0);
         if (ol->active->motions && ol->active->motions[i].fixed_rim)
            ol->iface->vertex_geom(ol->iface_data, desc->image_index - 1,
                  desc->mod_x, desc->mod_y, desc->mod_w, desc->mod_h);
         ol->iface->vertex_geom(ol->iface_data, desc->image_index,
               desc->mod_x + desc->sent_dx, desc->mod_y, desc->mod_w, desc->mod_h);
      }
      if (m)
         m->sent_scale = 1.0f;
      desc->sent_dy = 0.0f;
   }
}

/**
 * input_overlay_set_scale_factor:
 * @ol                    : Overlay handle.
 * @layout_desc           : Scale + offset factors.
 *
 * Scales the overlay and applies any aspect ratio/
 * offset factors.
 **/
void input_overlay_set_scale_factor(
      input_overlay_t *ol, const overlay_layout_desc_t *layout_desc,
      unsigned output_dims)
{
   size_t i;
   float display_aspect_ratio = 0.0f;
   const struct overlay_builtin_keyboard *keyboard;

   if (!ol || !layout_desc)
      return;

   keyboard = overlay_builtin_keyboard_find(ol->path);
   if (VIDEO_SCALE_H(output_dims) > 0)
      display_aspect_ratio = (float)VIDEO_SCALE_W(output_dims) /
         (float)VIDEO_SCALE_H(output_dims);

   for (i = 0; i < ol->size; i++)
   {
      struct overlay *current_overlay = &ol->overlays[i];
      overlay_layout_t overlay_layout;

      input_overlay_parse_layout(current_overlay,
            layout_desc, display_aspect_ratio, &overlay_layout);
      if (keyboard && display_aspect_ratio > 0.0f)
      {
         /* Apply one transform to artwork and pointer coordinates. */
         overlay_builtin_keyboard_size(keyboard, display_aspect_ratio,
               &overlay_layout.x_scale, &overlay_layout.y_scale);
         overlay_layout.y_offset = (1.0f - overlay_layout.y_scale) * 0.5f - 0.015f;
      }
      input_overlay_scale(current_overlay, &overlay_layout);
   }

   input_overlay_set_vertex_geom(ol);
}

/* The video driver is about to go: every pack's textures, active or
 * cached, are unloaded while it can still do so. A pack whose pixels
 * went to the driver it is losing has nothing to upload again and is
 * reloaded from its path (input_overlay_has_source). */
void input_overlay_video_teardown(void)
{
   input_overlay_release_textures(input_driver_st.overlay_ptr);
   input_overlay_release_textures(input_driver_st.overlay_cache_ptr);
}

static void input_overlay_load_active_geom(
      input_overlay_t *ol, float opacity);

void input_overlay_load_active(input_overlay_t *ol, float opacity)
{
   /* No page in the driver, no per-image state to set on it: the
    * setters would index whatever the driver held before. */
   if (input_overlay_load_page(ol) != INPUT_OVERLAY_PAGE_NONE)
      input_overlay_load_active_geom(ol, opacity);
}

/* The per-page state that follows either load: alpha, geometry,
 * full-screen. */
static void input_overlay_load_active_geom(
      input_overlay_t *ol, float opacity)
{
   input_overlay_set_alpha_mod(ol, opacity);
   input_overlay_set_vertex_geom(ol);

   if (ol->iface->secondary_display)
      ol->iface->secondary_display(ol->iface_data,
            (ol->active->flags & OVERLAY_SECONDARY_DISPLAY) != 0);
   if (ol->iface->full_screen)
      ol->iface->full_screen(ol->iface_data,
            (ol->active->flags & OVERLAY_FULL_SCREEN));
}

/**
 * input_overlay_next_move_touch_masks
 * @ol : Overlay handle.
 *
 * Finds similar descs in the next overlay (i.e. same location and type)
 * and moves touch masks from active overlay to next.
 */
void input_overlay_next_move_touch_masks(input_overlay_t *ol)
{
   const struct overlay *active = ol->active;
   const struct overlay *next   = ol->overlays + ol->next_index;
   size_t i, j;

   if (active != next)
   {
      input_overlay_reset_travel(ol->active);
      ol->edit_repeat_key = 0;
      memset(&ol->chord, 0, sizeof(ol->chord));
   }
   for (i = 0; i < active->size; i++)
   {
      struct overlay_desc *desc = active->descs + i;

      if (desc->old_touch_mask)
      {
         for (j = 0; j < next->size; j++)
         {
            struct overlay_desc *desc2 = next->descs + j;

            if (     desc2->type == desc->type
                  && fabs(desc2->x - desc->x) < 0.01f
                  && fabs(desc2->y - desc->y) < 0.01f)
               desc2->old_touch_mask = desc->old_touch_mask;
         }

         desc->old_touch_mask = 0;
      }
   }
}

/**
 * input_overlay_poll_clear:
 * @ol                    : overlay handle
 *
 * Call when there is nothing to poll. Allows overlay to
 * clear certain state.
 **/
static void input_overlay_poll_clear(
      input_overlay_t *ol, float opacity)
{
   size_t i;

   ol->flags &= ~INPUT_OVERLAY_BLOCKED;

   input_overlay_set_alpha_mod(ol, opacity);

   for (i = 0; i < ol->active->size; i++)
   {
      struct overlay_desc *desc = &ol->active->descs[i];

      desc->old_touch_mask      = desc->touch_mask;
      desc->touch_mask          = 0;

      input_overlay_update_desc_geom(ol, desc);
   }

#ifdef HAVE_RPNG
   input_overlay_update_2frame(ol);
#endif
}

void input_overlay_set_alpha_mod(input_overlay_t *ol, float mod)
{
   input_overlay_alpha_pass(ol, mod, false, mod,
         input_driver_st.overlay_leds_lit, input_overlay_led_map(ol));
}

static void input_overlay_free_images(input_overlay_t *ol)
{
   size_t i;

   if (!ol || !ol->images)
      return;

   for (i = 0; i < ol->num_images; i++)
      image_texture_free(ol->images[i]);

   /* the playbacks borrow the streams */
   input_overlay_anim_stop(ol);
#ifdef HAVE_RPNG
   if (ol->anim_stream)
      for (i = 0; i < ol->num_images; i++)
         if (ol->anim_stream[i])
            rpng_apng_stream_close((rpng_apng_stream_t*)ol->anim_stream[i]);
#endif
   if (ol->anim_data)
      for (i = 0; i < ol->num_images; i++)
         free(ol->anim_data[i]);
   if (ol->anim_2frame_pix)
      for (i = 0; i < ol->num_images; i++)
         free(ol->anim_2frame_pix[i]);
   free(ol->anim_data);
   ol->anim_stream         = NULL;
   ol->anim_data           = NULL;
   ol->anim_player         = NULL;
   ol->anim_resend         = NULL;
   ol->anim_2frame         = NULL;
   ol->anim_2frame_pressed = NULL;
   ol->anim_2frame_cur     = NULL;
   ol->anim_2frame_pix     = NULL;

   free(ol->images);
   ol->images = NULL;
}

static void input_overlay_free_overlays(input_overlay_t *ol)
{
   size_t i;

   if (!ol || !ol->overlays)
      return;

   for (i = 0; i < ol->size; i++)
      input_overlay_free_overlay(&ol->overlays[i]);

   free(ol->overlays);
   ol->overlays = NULL;
}

void input_overlay_free_overlay(struct overlay *overlay)
{
   size_t i;

   if (!overlay)
      return;

   for (i = 0; i < overlay->size; i++)
   {
      if (overlay->descs[i].eightway_config)
         free(overlay->descs[i].eightway_config);
      overlay->descs[i].eightway_config = NULL;
   }

   free(overlay->motions);
   overlay->motions = NULL;
   if (overlay->load_images)
      free(overlay->load_images);
   overlay->load_images = NULL;
   if (overlay->descs)
      free(overlay->descs);
   overlay->descs       = NULL;
}

/**
 * input_overlay_free:
 * @ol                    : Overlay handle.
 *
 * Frees overlay handle.
 **/
static input_overlay_t *input_overlay_parked;

static void input_overlay_free_memory(input_overlay_t *ol)
{
   input_overlay_free_images(ol);

   config_file_free(ol->editable_conf);
   input_overlay_free_overlays(ol);

   if (ol->path)
   {
      free(ol->path);
      ol->path = NULL;
   }

   /* alpha_want is the second half of the same block. */
   free(ol->alpha_sent);

   free(ol);
}

static void input_overlay_free(input_overlay_t *ol)
{
   if (!ol)
      return;

   /* The driver's page refers to the pack's textures: it lets go of
    * them first, before they are unloaded - under threaded video a
    * frame can be drawn between the two calls. */
   if (ol->iface && ol->iface->enable)
      ol->iface->enable(ol->iface_data, false);

   input_overlay_release_textures(ol);
   /* A page queued for the driver reads the pack's pixels when it is
    * handed on: the pack waits for it, parked, and goes at a poll. */
   if (!input_overlay_retired_free())
   {
      ol->parked_next      = input_overlay_parked;
      input_overlay_parked = ol;
      return;
   }
   input_overlay_free_memory(ol);
}

void input_overlay_reap(void)
{
   if (!input_overlay_retired_free())
      return;
   while (input_overlay_parked)
   {
      input_overlay_t *ol  = input_overlay_parked;
      input_overlay_parked = ol->parked_next;
      input_overlay_free_memory(ol);
   }
}

void input_overlay_auto_rotate_(
      unsigned output_dims,
      bool input_overlay_enable,
      input_overlay_t *ol)
{
   bool tmp = false;
   if (!ol || !(ol->flags & INPUT_OVERLAY_ALIVE) || !input_overlay_enable)
      return;

   /* Passing false prevents recursive auto-rotation. */
   if (input_overlay_rotation_destination(ol->active,
            VIDEO_SCALE_W(output_dims) > VIDEO_SCALE_H(output_dims)
            ? OVERLAY_ORIENTATION_LANDSCAPE : OVERLAY_ORIENTATION_PORTRAIT,
            &ol->next_index))
      command_event(CMD_EVENT_OVERLAY_NEXT, &tmp);
}

/**
 * input_overlay_poll_lightgun
 * @settings : pointer to settings
 * @ol : overlay handle
 * @old_ptr_count : previous poll's non-hitbox pointer count
 *
 * Updates multi-touch button state of the overlay lightgun.
 */
static void input_overlay_poll_lightgun(settings_t *settings,
      input_overlay_t *ol, const int old_ptr_count)
{
   input_overlay_pointer_state_t *ptr_st = &ol->pointer_state;
   const int ptr_count                   = ptr_st->count;
   unsigned action                       = OVERLAY_LIGHTGUN_ACTION_NONE;
   int8_t trig_delay                     =
         settings->uints.input_overlay_lightgun_trigger_delay;
   int8_t delay_idx;

   static uint16_t trig_buf;
   static uint8_t now_idx;
   static uint8_t peak_ptr_count;
   static const unsigned action_to_id[OVERLAY_LIGHTGUN_ACTION_END] = {
      RARCH_BIND_LIST_END,
      RARCH_LIGHTGUN_TRIGGER,
      RARCH_LIGHTGUN_RELOAD,
      RARCH_LIGHTGUN_AUX_A,
      RARCH_LIGHTGUN_AUX_B,
      RARCH_LIGHTGUN_AUX_C,
      RARCH_LIGHTGUN_START,
      RARCH_LIGHTGUN_SELECT,
      RARCH_LIGHTGUN_DPAD_UP,
      RARCH_LIGHTGUN_DPAD_DOWN,
      RARCH_LIGHTGUN_DPAD_LEFT,
      RARCH_LIGHTGUN_DPAD_RIGHT
   };

   /* Update peak pointer count */
   if (!old_ptr_count && ptr_count)
      peak_ptr_count = ptr_count;
   else
      peak_ptr_count = MAX(ptr_count, peak_ptr_count);

   /* Apply trigger delay */
   now_idx   = (now_idx + 1) % (OVERLAY_LIGHTGUN_TRIG_MAX_DELAY + 1);
   delay_idx = (now_idx + trig_delay) % (OVERLAY_LIGHTGUN_TRIG_MAX_DELAY + 1);

   if (ptr_count > 0)
      BIT16_SET(trig_buf, delay_idx);
   else
      BIT16_CLEAR(trig_buf, delay_idx);

   /* Create button input if we're past the trigger delay */
   if (BIT16_GET(trig_buf, now_idx))
   {
      switch (peak_ptr_count)
      {
         case 1:
            if (settings->bools.input_overlay_lightgun_trigger_on_touch)
               action = OVERLAY_LIGHTGUN_ACTION_TRIGGER;
            break;
         case 2:
            action = settings->uints.input_overlay_lightgun_two_touch_input;
            break;
         case 3:
            action = settings->uints.input_overlay_lightgun_three_touch_input;
            break;
         case 4:
            action = settings->uints.input_overlay_lightgun_four_touch_input;
            break;
         default:
            break;
      }
   }

   ptr_st->lightgun.multitouch_id = action_to_id[action];
}

static void input_overlay_get_mouse_scale(settings_t *settings,
      float *scale_x, float *scale_y,
      int *swipe_thres_x, int *swipe_thres_y)
{
   const struct retro_game_geometry *geom = video_driver_get_core_geometry();

   if (geom->base_height)
   {
      float adj_x, adj_y;
      unsigned output_size = video_driver_get_output_dims();
      float speed          = settings->floats.input_overlay_mouse_speed;
      float swipe_thres    =
            655.35f * settings->floats.input_overlay_mouse_swipe_threshold;
      float display_aspect = (float)VIDEO_SCALE_W(output_size)
                           / VIDEO_SCALE_H(output_size);
      float core_aspect    = (float)geom->base_width / geom->base_height;

      if (display_aspect > core_aspect)
      {
         adj_x = speed * (display_aspect / core_aspect);
         adj_y = speed;
      }
      else
      {
         adj_y = speed * (core_aspect / display_aspect);
         adj_x = speed;
      }

      *scale_x = (adj_x * geom->base_width) / (float)0x7fff;
      *scale_y = (adj_y * geom->base_height) / (float)0x7fff;

      if (display_aspect > 1.0f)
      {
         *swipe_thres_x = (int)(swipe_thres / display_aspect);
         *swipe_thres_y = (int)swipe_thres;
      }
      else
      {
         *swipe_thres_x = (int)swipe_thres;
         *swipe_thres_y = (int)(swipe_thres / display_aspect);
      }
   }
}

/**
 * input_overlay_poll_mouse
 * @settings : pointer to settings
 * @mouse_st : pointer to overlay mouse state
 * @ol : overlay handle
 * @ptr_count : this poll's non-hitbox pointer count
 * @old_ptr_count : previous poll's non-hitbox pointer count
 *
 * Updates button state of the overlay mouse.
 */
static void input_overlay_poll_mouse(settings_t *settings,
      struct input_overlay_mouse_state *mouse_st,
      input_overlay_t *ol,
      const int ptr_count,
      const int old_ptr_count)
{
   input_overlay_pointer_state_t *ptr_st = &ol->pointer_state;
   const retro_time_t now_usec           = cpu_features_get_time_usec();
   const retro_time_t hold_usec          = settings->uints.input_overlay_mouse_hold_msec * 1000;
   const retro_time_t dtap_usec          = settings->uints.input_overlay_mouse_dtap_msec * 1000;
   const uint8_t alt_2touch              = settings->uints.input_overlay_mouse_alt_two_touch_input;
   int swipe_thres_x                     = 0;
   int swipe_thres_y                     = 0;
   const bool hold_to_drag               = settings->bools.input_overlay_mouse_hold_to_drag;
   const bool dtap_to_drag               = settings->bools.input_overlay_mouse_dtap_to_drag;
   bool want_feedback                    = false;
   bool is_swipe, is_brief, is_long;

   static retro_time_t start_usec;
   static retro_time_t last_down_usec;
   static retro_time_t last_up_usec;
   static retro_time_t pending_click_usec;
   static retro_time_t click_dur_usec;
   static retro_time_t click_end_usec;
   static int x_start;
   static int y_start;
   static int peak_ptr_count;
   static int old_peak_ptr_count;
   static bool check_gestures;
   static bool pending_click;
   static const uint8_t btns[OVERLAY_MAX_TOUCH + 1] =
         {0x0, 0x1, 0x2, 0x4};  /* none, lmb, rmb, mmb */

   input_overlay_get_mouse_scale(settings,
         (float*)&mouse_st->scale_x, &mouse_st->scale_y,
         &swipe_thres_x, &swipe_thres_y);

   /* Check for pointer count changes */
   if (ptr_count != old_ptr_count)
   {
      mouse_st->click = 0;
      pending_click   = false;

      /* Assume main pointer changed. Reset deltas */
      mouse_st->prev_screen_pos = ptr_st->screen_pos;
      x_start = VIDEO_POS_X(ptr_st->screen_pos);
      y_start = VIDEO_POS_Y(ptr_st->screen_pos);

      if (ptr_count > old_ptr_count)
      {
         /* Pointer added */
         peak_ptr_count = ptr_count;
         start_usec     = now_usec;

         /* Alt 2-touch input. After gesture checks,
          * use 2nd touch as a button */
         if (!check_gestures && ptr_count == 2)
            mouse_st->hold = btns[alt_2touch];
      }
      else
      {
         /* Pointer removed */
         mouse_st->hold = 0;
         if (!ptr_count)
            old_peak_ptr_count = peak_ptr_count;
      }
   }

   /* Action type */
   is_swipe = abs(VIDEO_POS_X(ptr_st->screen_pos) - x_start) > swipe_thres_x ||
              abs(VIDEO_POS_Y(ptr_st->screen_pos) - y_start) > swipe_thres_y;
   is_brief = (now_usec - start_usec) < 200000;
   is_long  = (now_usec - start_usec) > (hold_to_drag ? hold_usec : 250000);

   /* Check if new button input should be created */
   if (check_gestures)
   {
      if (!is_swipe)
      {
         if (     hold_to_drag
               && is_long && ptr_count && !mouse_st->hold)
         {
            /* Long press */
            mouse_st->hold = btns[ptr_count];
            want_feedback  = true;
         }
         else if (is_brief)
         {
            if (ptr_count && !old_ptr_count)
            {
               /* New input. Check for double tap */
               if (     dtap_to_drag
                     && now_usec - last_up_usec < dtap_usec)
                  mouse_st->hold = btns[old_peak_ptr_count];

               last_down_usec = now_usec;
            }
            else if (!ptr_count && old_ptr_count)
            {
               /* Finished a tap. Send click */
               click_dur_usec = (now_usec - last_down_usec) + 5000;

               if (dtap_to_drag)
               {
                  pending_click      = true;
                  pending_click_usec = now_usec + dtap_usec;
               }
               else
               {
                  mouse_st->click    = btns[peak_ptr_count];
                  click_end_usec     = now_usec + click_dur_usec;
               }

               last_up_usec = now_usec;
            }
         }
      }
      else
      {
         /* Swiping. Stop gesture checks and possibly hold a button */
         if (ptr_count > 1)
         {
            if (hold_to_drag && !alt_2touch)
            {
               mouse_st->hold = btns[ptr_count];
               want_feedback = true;
            }
            else if (alt_2touch && !hold_to_drag
                  && ptr_count == 2)
               mouse_st->hold = btns[alt_2touch];
         }
         check_gestures = false;
      }
   }

   /* Check for pending click */
   if (pending_click && now_usec >= pending_click_usec)
   {
      mouse_st->click = (1 << (old_peak_ptr_count - 1));
      click_end_usec  = now_usec + click_dur_usec;
      pending_click   = false;
   }

   if (!ptr_count)
      check_gestures = true;
   else if (is_long)
      check_gestures = false;

   /* Remove stale clicks */
   if (mouse_st->click && now_usec > click_end_usec)
      mouse_st->click = 0;

   if (want_feedback && settings->bools.vibrate_on_keypress)
   {
      input_driver_t *input = input_driver_st.current_driver;
      if (input && input->keypress_vibrate)
         input->keypress_vibrate();
   }
}

/**
 * input_overlay_track_touch_inputs
 * @state : Overlay input state for this poll
 * @old_state : Overlay input state for previous poll
 * @old_index_lut : Previous touch index for each current touch, or -1
 *
 * Matches current touch inputs to previous poll's, based on distance.
 */
static void input_overlay_track_touch_inputs(
      input_overlay_state_t *state, input_overlay_state_t *old_state,
      int8_t *old_index_lut)
{
   int i, j, t, new_idx;
   float x_dist, y_dist, sq_dist, outlier;
   float min_sq_dist[OVERLAY_MAX_TOUCH];

   if (!state->touch_count)
      return;

   if (!old_state->touch_count)
   {
      memset(old_index_lut, -1, sizeof(*old_index_lut) * OVERLAY_MAX_TOUCH);
      return;
   }

   /* Compute (squared) distances and match new indexes to old */
   for (i = 0; i < state->touch_count; i++)
   {
      int x = VIDEO_POS_X(state->touch[i]);
      int y = VIDEO_POS_Y(state->touch[i]);
      float best;
      int best_idx = 0;

      /* There is always a first candidate. */
      x_dist = x - VIDEO_POS_X(old_state->touch[0]);
      y_dist = y - VIDEO_POS_Y(old_state->touch[0]);
      best   = x_dist * x_dist + y_dist * y_dist;
      for (j = 1; j < old_state->touch_count; j++)
      {
         x_dist = x - VIDEO_POS_X(old_state->touch[j]);
         y_dist = y - VIDEO_POS_Y(old_state->touch[j]);

         sq_dist = x_dist * x_dist + y_dist * y_dist;

         if (sq_dist < best)
         {
            best     = sq_dist;
            best_idx = j;
         }
      }
      if (state->touch_count > old_state->touch_count)
         min_sq_dist[i] = best < 3e8f ? best : 3e8f;
      old_index_lut[i] = best < 3e8f ? (int8_t)best_idx : -1;
   }

   /* If touch_count increased, find the outliers and assign -1 */
   for (t = old_state->touch_count; t < state->touch_count; t++)
   {
      new_idx = OVERLAY_MAX_TOUCH - 1;
      outlier = 0;

      for (i = 0; i < state->touch_count; i++)
         if (min_sq_dist[i] > outlier)
         {
            outlier        = min_sq_dist[i];
            new_idx        = i;
            min_sq_dist[i] = 0;
         }

      old_index_lut[new_idx] = -1;
   }
}

static void input_overlay_update_pointer_coords(
      input_overlay_pointer_state_t *ptr_st, int touch_idx)
{
   void *input_data      = input_driver_st.current_data;
   input_driver_t *input = (input_driver_t*)input_driver_st.current_driver;

   /* Need multi-touch coordinates for pointer only */
   if (     ptr_st->count
         && !(ptr_st->device_mask & (1 << RETRO_DEVICE_POINTER)))
   {
      ptr_st->count++;
      return;
   }

   /* Need viewport pointers for pointer and lightgun */
   if (     ptr_st->device_mask
         & ((1 << RETRO_DEVICE_LIGHTGUN) | (1 << RETRO_DEVICE_POINTER)))
   {
      ptr_st->ptr[ptr_st->count] = VIDEO_POS_PACK(
            input_frame_or_driver(input, input_data, NULL, NULL, NULL, true, 0,
               RETRO_DEVICE_POINTER, touch_idx, RETRO_DEVICE_ID_POINTER_X),
            input_frame_or_driver(input, input_data, NULL, NULL, NULL, true, 0,
               RETRO_DEVICE_POINTER, touch_idx, RETRO_DEVICE_ID_POINTER_Y));
   }

   /* Need fullscreen pointer for mouse only */
   if (     !ptr_st->count
         && (ptr_st->device_mask & (1 << RETRO_DEVICE_MOUSE)))
   {
      ptr_st->mouse.prev_screen_pos = ptr_st->screen_pos;
      ptr_st->screen_pos            = VIDEO_POS_PACK(
            input_frame_or_driver(input, input_data, NULL, NULL, NULL, true, 0,
               RARCH_DEVICE_POINTER_SCREEN, touch_idx,
               RETRO_DEVICE_ID_POINTER_X),
            input_frame_or_driver(input, input_data, NULL, NULL, NULL, true, 0,
               RARCH_DEVICE_POINTER_SCREEN, touch_idx,
               RETRO_DEVICE_ID_POINTER_Y));
   }

   ptr_st->count++;
}

/* A stick's two axes as four buttons: past the threshold one way or
 * the other on x, and on y. @below and @above are the stick values the
 * threshold comes to (input_stick_limits(), inclusive). */
#define INPUT_OVERLAY_STICK_TO_BUTTONS(state, below, above, x, y, left, right, up, down) \
   do \
   { \
      if ((x) <= (below)) \
         BIT256_SET((state)->buttons, left); \
      if ((x) >= (above)) \
         BIT256_SET((state)->buttons, right); \
      if ((y) <= (below)) \
         BIT256_SET((state)->buttons, up); \
      if ((y) >= (above)) \
         BIT256_SET((state)->buttons, down); \
   } while (0)

static void input_overlay_repeat_edit(input_driver_state_t *input_st,
      input_overlay_t *ol, const input_overlay_state_t *now,
      const input_overlay_state_t *prev);

/*
 * input_poll_overlay:
 *
 * Poll pressed buttons/keys on currently active overlay.
 **/
INPUT_NOINLINE static void input_poll_overlay(
      bool keyboard_mapping_blocked,
      settings_t *settings,
      void *ol_data,
      float opacity,
      unsigned analog_dpad_mode,
      float axis_threshold)
{
   input_overlay_state_t *old_ol_state;
   int8_t old_touch_index_lut[OVERLAY_MAX_TOUCH];
   int i, j;
   input_overlay_t *ol                      = (input_overlay_t*)ol_data;
   int blocked_touch_idx                    = -1;
   bool travel_click                        = false;
   bool key_click                           = false;
   const input_bits_t *slide_released       = NULL;
   input_bits_t combined_releases;
   uint32_t pedal_released                  = 0;
   uint16_t ptrdev_touch_mask               = 0;
   uint16_t hitbox_touch_mask               = 0;
   bool button_pressed                      = false;
   input_driver_state_t *input_st           = &input_driver_st;
   void *input_data                         = input_st->current_data;
   input_overlay_state_t *ol_state          = INPUT_OVERLAY_ST(ol);
   input_overlay_pointer_state_t *ptr_state = &ol->pointer_state;
   input_driver_t *input                    = (input_driver_t*)input_st->current_driver;
   enum overlay_show_input_type
         input_overlay_show_inputs          = (enum overlay_show_input_type)
               (input_remote_pad_active() ? OVERLAY_SHOW_INPUT_PHYSICAL
                  : settings->uints.input_overlay_show_inputs);
   unsigned input_overlay_show_inputs_port  = input_remote_pad_active()
         ? 0 : settings->uints.input_overlay_show_inputs_port;
   float touch_scale                        = (float)settings->uints.input_touch_scale;
   bool ol_ptr_enable                       = settings->bools.input_overlay_pointer_enable;
   bool osk_state_changed                   = false;
   const video_views_layout_t *views        = video_driver_get_views_layout();

   static int old_ptr_count;
   static int old_blocked_touch_idx;
   static int16_t old_ptrdev_touch_mask;
   static int16_t old_hitbox_touch_mask;

   if (!ol_state)
      return;

   /* the last poll's state stays where it is: this poll writes the
    * other, its keys, sticks and buttons cleared, its touches as read */
   old_ol_state          = ol_state;
   ol->state_cur        ^= 1;
   ol_state              = INPUT_OVERLAY_ST(ol);
   memset(ol_state, 0, offsetof(input_overlay_state_t, touch));
   ol_state->touch_count = 0;

   if (ol_ptr_enable)
   {
      old_ptr_count    = ptr_state->count;
      ptr_state->count = 0;
   }

   /* input_data is dereferenced by the driver's pointer paths, so a
    * NULL current_data (mid driver teardown/reinit, e.g. Android
    * surface recreation) must skip driver input for this frame
    * instead of faulting inside the input driver.
    *
    * A stylus-hidden overlay reads no touches either: with none, the
    * rest of this poll releases whatever a finger was holding (button,
    * key, pointing device) the same way lifting it would. */
   if (     input->input_state
         && input_data
         && !(ol->flags & INPUT_OVERLAY_STYLUS_HIDDEN))
   {
      rarch_joypad_info_t joypad_info;
      /* Views draw a non-fullscreen overlay over the whole window, and
       * the pointer device reports packed-frame coordinates; a driver's
       * own touch screen has the overlay across all of it. */
      unsigned device                 =
            (     (ol->active->flags & OVERLAY_FULL_SCREEN)
               || views
               || video_driver_overlay_on_touch_screen())
         ? RARCH_DEVICE_POINTER_SCREEN
         : RETRO_DEVICE_POINTER;
      const input_device_driver_t
         *joypad                      = input_st->primary_joypad;

      joypad_info.joy_idx             = 0;
      joypad_info.auto_binds          = NULL;
      joypad_info.axis_threshold      = 0.0f;

      /* Get driver input: each finger from what the driver published,
       * at one look, or asked of the driver.
       * Bound check first: the PRESSED query must never be issued
       * with idx == OVERLAY_MAX_TOUCH, since drivers index their
       * touch arrays by idx and are not required to range-check it. */
      for (i = 0; i < OVERLAY_MAX_TOUCH; i++)
      {
         uint32_t pos;
         int down = input_pointer_frame_finger(0, device, (unsigned)i, &pos);
         if (down < 0)
         {
            if (!input->input_state(input_data, joypad, &joypad_info,
                     NULL, 0, device, i, RETRO_DEVICE_ID_POINTER_PRESSED))
               break;
            pos = VIDEO_POS_PACK(
                  input->input_state(input_data, joypad, &joypad_info,
                     NULL, 0, device, i, RETRO_DEVICE_ID_POINTER_X),
                  input->input_state(input_data, joypad, &joypad_info,
                     NULL, 0, device, i, RETRO_DEVICE_ID_POINTER_Y));
         }
         else if (!down)
            break;
         ol_state->touch[i] = pos;
      }
#if defined(HAVE_REMOTE_RETROPAD) && defined(HAVE_GFX_WIDGETS)
      if (remote_pad_active && !remote_pad_entering && gfx_widgets_ready()
            && (i || remote_toolbar.touched))
      {
         unsigned hit = 0;
         if (i == 1 && (!remote_toolbar.touched || remote_toolbar.captured))
         {
            unsigned dims = gfx_widgets_layout_dims(
                  video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_NOTIFICATIONS),
                  video_driver_ui_display_aspect());
            unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
            int x = VIDEO_POS_X(ol_state->touch[0]);
            int y = VIDEO_POS_Y(ol_state->touch[0]);
            if (device != RARCH_DEVICE_POINTER_SCREEN)
            {
               x = input_frame_or_driver(input, input_data, NULL, NULL, NULL, true, 0,
                     RARCH_DEVICE_POINTER_SCREEN, 0, RETRO_DEVICE_ID_POINTER_X);
               y = input_frame_or_driver(input, input_data, NULL, NULL, NULL, true, 0,
                     RARCH_DEVICE_POINTER_SCREEN, 0, RETRO_DEVICE_ID_POINTER_Y);
            }
            hit = remote_bar_hit(w, h, remote_toolbar.until != 0,
                  ((x + 32768u) * w) >> 16, ((y + 32768u) * h) >> 16);
         }
         if (remote_bar_pointer(&remote_toolbar, i, hit, runloop_state_get_ptr()->iter_time))
            i = 0;
      }
#endif
      ol_state->touch_count = i;

      /* Update lookup table of new to old touch indexes */
      input_overlay_track_touch_inputs(ol_state, old_ol_state,
            old_touch_index_lut);

      /* Poll overlay */
      for (i = 0; i < ol_state->touch_count; i++)
      {
         input_overlay_state_t polled_data;
         input_overlay_state_t *out = i ? &polled_data : ol_state;
         int old_i           = old_touch_index_lut[i];
         bool hitbox_pressed = false;

         if (old_i != -1)
         {
            /* Keep each touch pointer dedicated to the same input type
             * (hitbox or pointing device) from the previous poll */
            if (BIT16_GET(old_hitbox_touch_mask, old_i))
               BIT16_SET(hitbox_touch_mask, i);
            else if (BIT16_GET(old_ptrdev_touch_mask, old_i))
               BIT16_SET(ptrdev_touch_mask, i);

            /* Skip blocked touch pointer and freeze any overlay_next
             * input until the blocked touch is removed */
            if (old_i == old_blocked_touch_idx)
            {
               blocked_touch_idx = i;
               if (BIT256_GET(old_ol_state->buttons, RARCH_OVERLAY_NEXT))
                  BIT256_SET(ol_state->buttons, RARCH_OVERLAY_NEXT);
               continue;
            }
         }

         /* Check hitboxes only if this touch pointer
          * is not controlling a pointing device.
          * Drivers hide the overlay while views draw the UI per eye. */
         if (   ol->flags & INPUT_OVERLAY_ENABLE
             && !(ol->flags & INPUT_OVERLAY_GAMEPAD_HIDDEN)
             && !(views && views->ui_per_eye)
             && !BIT16_GET(ptrdev_touch_mask, i))
         {
            /* The first touch owns the cleared frame state. Later
             * touches need private storage for exclusive hitboxes. */
            if (i)
               memset(out, 0, offsetof(input_overlay_state_t, touch));
            hitbox_pressed = input_overlay_poll(
                  ol, out, i, old_i,
                  VIDEO_POS_X(ol_state->touch[i]),
                  VIDEO_POS_Y(ol_state->touch[i]), touch_scale);
         }
         else
            ol->flags &= ~INPUT_OVERLAY_BLOCKED;

         if (hitbox_pressed)
         {
            /* Block touch pointer if overlay_next was pressed */
            if (BIT256_GET(out->buttons, RARCH_OVERLAY_NEXT))
               blocked_touch_idx = i;

            if (i)
            {
               bits_or_bits(ol_state->buttons.data,
                     polled_data.buttons.data,
                     ARRAY_SIZE(polled_data.buttons.data));

               for (j = 0; j < (int)ARRAY_SIZE(ol_state->keys); j++)
                  ol_state->keys[j] |= polled_data.keys[j];

               /* Fingers pressed later take priority and matched up
                * with overlay poll priorities. */
               for (j = 0; j < 4; j++)
                  if (polled_data.analog[j])
                     ol_state->analog[j] = polled_data.analog[j];
               for (j = 0; j < 2; j++)
                  if (polled_data.triggers[j] > ol_state->triggers[j])
                     ol_state->triggers[j] = polled_data.triggers[j];
            }

            hitbox_touch_mask |= (1 << i);
         }
         else if (   ol_ptr_enable
                  && ptr_state->device_mask
                  && !BIT16_GET(hitbox_touch_mask, i)
                  && !(ol->flags & INPUT_OVERLAY_BLOCKED))
         {
            input_overlay_update_pointer_coords(ptr_state, i);
            ptrdev_touch_mask |= (1 << i);
         }
      }
   }

   if (ol_ptr_enable)
   {
      if (ptr_state->device_mask & (1 << RETRO_DEVICE_LIGHTGUN))
         input_overlay_poll_lightgun(settings, ol, old_ptr_count);
      if (ptr_state->device_mask & (1 << RETRO_DEVICE_MOUSE))
         input_overlay_poll_mouse(settings, &ptr_state->mouse, ol,
               ptr_state->count, old_ptr_count);
   }

   if (ol->active->flags & OVERLAY_HAS_TRAVEL)
   {
      size_t d;
      for (d = 0; d < ol->active->size; d++)
      {
         struct overlay_v2_motion *m = &ol->active->motions[d];
         struct overlay_desc *desc = &ol->active->descs[d];
         bool pedal = desc->type == OVERLAY_TYPE_ANALOG_L2 ||
               desc->type == OVERLAY_TYPE_ANALOG_R2;
         if (m->toggle)
         {
            if (input_overlay_toggle(m, desc, ol->active->mod_w,
                     (ol->flags & INPUT_OVERLAY_BLOCKED) != 0))
               travel_click = true;
            if (m->latched)
               bits_or_bits(ol_state->buttons.data, desc->button_mask.data,
                     ARRAY_SIZE(desc->button_mask.data));
            continue;
         }
         if (m->hold_position && !pedal)
         {
            input_overlay_hold_selector(ol_state, desc, m, ol->active->mod_w,
                  (ol->flags & INPUT_OVERLAY_BLOCKED) != 0);
            continue;
         }
         if (m->hold_position)
            input_overlay_hold_fader(ol_state, desc, m,
                  ol->active->mod_w, ol->active->mod_h, (ol->flags & INPUT_OVERLAY_BLOCKED) != 0);
         else if (!m->threshold && !m->digital_threshold && !(pedal && m->depth))
         {
            m->travel = 0;
            continue;
         }
         else if (!desc->touch_mask || (ol->flags & INPUT_OVERLAY_BLOCKED))
            m->travel = 0;
         if (m->threshold)
         {
            bool held = m->latched;
            if (overlay_v2_detent(m))
               travel_click = true;
            else if (!pedal && held && !m->latched)
            {
               /* Borrow a single released mask. Merge only when several
                * slide buttons release in the same poll. */
               if (!slide_released)
                  slide_released = &desc->button_mask;
               else
               {
                  if (slide_released != &combined_releases)
                     combined_releases = *slide_released;
                  bits_or_bits(combined_releases.data, desc->button_mask.data,
                        ARRAY_SIZE(combined_releases.data));
                  slide_released = &combined_releases;
               }
            }
         }
         if (m->digital_threshold)
         {
            bool held = m->digital_pressed;
            if (input_overlay_trigger_click(ol_state, m, desc->type))
               travel_click = true;
            if (held && !m->digital_pressed)
               BIT32_SET(pedal_released, desc->type == OVERLAY_TYPE_ANALOG_R2
                     ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2);
         }
         if (!pedal && m->latched)
            bits_or_bits(ol_state->buttons.data, desc->button_mask.data,
                  ARRAY_SIZE(desc->button_mask.data));
         if (m->depth)
            m->visual_scale = 1.0f - (m->travel / 32767.0f) * (m->depth * 0.01f);
         m->travel = 0;
      }
   }

   /* Only touches set overlay keys. Keep the release poll, then
    * skip unchanged words before collecting modifiers. */
   if (ol_state->touch_count || old_ol_state->touch_count)
   {
      uint16_t key_mod = 0;
      uint32_t changed = 0;
      if (ol->one_handed)
         input_overlay_one_handed(&ol->chord, ol_state, old_ol_state);
      i = (int)ARRAY_SIZE(ol_state->keys);
      while (i && !changed)
      {
         i--;
         changed = ol_state->keys[i] ^ old_ol_state->keys[i];
      }

      if (changed)
      {
         osk_state_changed = true;
         if (ol->builtin_keyboard)
         {
            input_overlay_update_locks(ol, ol_state, old_ol_state);
            key_mod = ol->keyboard_locks;
         }
         if (     OVERLAY_GET_KEY(ol_state, RETROK_LSHIFT)
               || OVERLAY_GET_KEY(ol_state, RETROK_RSHIFT))
            key_mod |= RETROKMOD_SHIFT;

         if (     OVERLAY_GET_KEY(ol_state, RETROK_LCTRL)
               || OVERLAY_GET_KEY(ol_state, RETROK_RCTRL))
            key_mod |= RETROKMOD_CTRL;

         if (     OVERLAY_GET_KEY(ol_state, RETROK_LALT)
               || OVERLAY_GET_KEY(ol_state, RETROK_RALT))
            key_mod |= RETROKMOD_ALT;

         if (     OVERLAY_GET_KEY(ol_state, RETROK_LMETA)
               || OVERLAY_GET_KEY(ol_state, RETROK_RMETA))
            key_mod |= RETROKMOD_META;
      }

      while (changed)
      {
         uint32_t new_bits = ol_state->keys[i];
         do
         {
            unsigned bit = (unsigned)compat_ctz(changed);
            unsigned rk  = i * 32 + bit;
            uint32_t c   = input_keymaps_translate_rk_to_ascii(
                  (enum retro_key)rk, (enum retro_mod)key_mod);
            input_keyboard_event((new_bits & (1u << bit)) != 0,
                  rk, c, key_mod, RETRO_DEVICE_POINTER);
            changed &= changed - 1;
         } while (changed);

         while (i && !changed)
         {
            i--;
            changed = ol_state->keys[i] ^ old_ol_state->keys[i];
         }
      }
   }

   /* Map the four adjacent +/- bind pairs to analog axes. */
   {
      uint32_t buttons = BITS_GET_ELEM(INPUT_OVERLAY_ST(ol)->buttons, 0);
      if (buttons & (0xffu << RARCH_ANALOG_LEFT_X_PLUS))
         for (j = 0; j < 4; j++)
         {
            unsigned plus = RARCH_ANALOG_LEFT_X_PLUS + 2 * j;
            if (!(buttons & (3u << plus)) || ol_state->analog[j])
               continue;
            if (buttons & (1u << plus))
               ol_state->analog[j] += 0x7fff;
            if (buttons & (2u << plus))
               ol_state->analog[j] -= 0x7fff;
         }
   }

   if (ol->builtin_keyboard && (ol_state->touch_count || ol->edit_repeat_key))
      input_overlay_repeat_edit(input_st, ol, ol_state, old_ol_state);

   /* Check for analog_dpad_mode.
    * Map analogs to d-pad buttons when configured: the sticks the mode
    * takes, as the table of the modes has them. */
   if (     analog_dpad_mode < ANALOG_DPAD_LAST
         && !(input_analog_dpad_modes[analog_dpad_mode] & 4))
   {
      unsigned sticks = input_analog_dpad_modes[analog_dpad_mode] & 3;
      int stick_below;
      int stick_above;

      input_stick_limits(axis_threshold, true, &stick_below, &stick_above);

      if (analog_dpad_mode == ANALOG_DPAD_TWINSTICK)
      {
         /* the left stick is the D-pad, the right one the face buttons */
         INPUT_OVERLAY_STICK_TO_BUTTONS(ol_state, stick_below, stick_above,
               ol_state->analog[0], ol_state->analog[1],
               RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
               RETRO_DEVICE_ID_JOYPAD_UP,   RETRO_DEVICE_ID_JOYPAD_DOWN);
         INPUT_OVERLAY_STICK_TO_BUTTONS(ol_state, stick_below, stick_above,
               ol_state->analog[2], ol_state->analog[3],
               RETRO_DEVICE_ID_JOYPAD_Y,    RETRO_DEVICE_ID_JOYPAD_A,
               RETRO_DEVICE_ID_JOYPAD_X,    RETRO_DEVICE_ID_JOYPAD_B);
      }
      else if (sticks)
      {
         /* the one stick it takes; with both, the left, and the right
          * where the left is at rest */
         int16_t x = (sticks & 1) ? ol_state->analog[0] : ol_state->analog[2];
         int16_t y = (sticks & 1) ? ol_state->analog[1] : ol_state->analog[3];

         if (sticks == 3)
         {
            if (!x)
               x = ol_state->analog[2];
            if (!y)
               y = ol_state->analog[3];
         }
         INPUT_OVERLAY_STICK_TO_BUTTONS(ol_state, stick_below, stick_above, x, y,
               RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
               RETRO_DEVICE_ID_JOYPAD_UP,   RETRO_DEVICE_ID_JOYPAD_DOWN);
      }
   }

   /* From the touches, but where the overlay shows the physical
    * controller: with Show Inputs off too, or a movable stick took the
    * controller's stick, at rest, over the finger's every poll */
   button_pressed = input_overlay_add_inputs(ol, ol_state, input_st,
         settings,
         (input_overlay_show_inputs != OVERLAY_SHOW_INPUT_PHYSICAL),
         input_overlay_show_inputs_port);

   /* Block other touchscreen input as needed. A stylus-hidden overlay
    * blocks nothing: the pen's pointer state has to reach the core. */
   if (ol->flags & INPUT_OVERLAY_STYLUS_HIDDEN)
      input_st->flags &= ~INP_FLAG_BLOCK_POINTER_INPUT;
   else if (button_pressed
#if TARGET_OS_IPHONE
         || (ptr_state->device_mask & (1 << RETRO_DEVICE_LIGHTGUN))
         || (ol->flags & INPUT_OVERLAY_BLOCKED))
#else
         || ol_ptr_enable)
#endif
      input_st->flags |=  INP_FLAG_BLOCK_POINTER_INPUT;
   else
      input_st->flags &= ~INP_FLAG_BLOCK_POINTER_INPUT;

   if (input_overlay_show_inputs == OVERLAY_SHOW_INPUT_NONE)
      button_pressed = false;

   /* menu_toggle fires on release and cannot tell a lift from a
    * slide-off, so a slide-off must cancel it here. */
   if (ol_state->touch_count)
   {
      int d, t;
      for (d = 0; d < (int)ol->active->size; d++)
      {
         struct overlay_desc *desc = &ol->active->descs[d];

         if (desc->touch_mask && !(ol->flags & INPUT_OVERLAY_BLOCKED)
               && (desc->gate_changed || (desc->detents &&
                  input_overlay_step_changed(desc, ol->active->mod_w, ol->active->mod_h))))
            for (t = 0; t < ol_state->touch_count; t++)
            {
               int old_t = old_touch_index_lut[t];
               if (old_t >= 0 && BIT32_GET(desc->touch_mask, t) &&
                     BIT32_GET(desc->old_touch_mask, old_t))
               {
                  travel_click = true;
                  break;
               }
            }

         if (    desc->touch_mask
             || !desc->old_touch_mask
             || !BIT256_GET(desc->button_mask, RARCH_MENU_TOGGLE))
            continue;

         for (t = 0; t < ol_state->touch_count; t++)
         {
            int old_t = old_touch_index_lut[t];
            if (old_t >= 0 && BIT32_GET(desc->old_touch_mask, old_t))
            {
               input_st->flags |= INP_FLAG_MENU_PRESS_CANCEL;
               break;
            }
         }
      }
   }

   if (ol->active->motions)
   {
      size_t d;
      retro_time_t now = cpu_features_get_time_usec();
      bool shift = ol->builtin_keyboard && input_overlay_shift_active(ol, ol_state);
      for (d = 0; d < ol->active->size; d++)
      {
         struct overlay_v2_motion *m = &ol->active->motions[d];
         struct overlay_desc *desc = &ol->active->descs[d];
         enum overlay_type type = desc->type;
         if (m->keycap)
         {
            if (desc->type == OVERLAY_TYPE_KEYBOARD && input_overlay_key_click(ol, desc))
               key_click = true;
            input_overlay_key_legend(ol, desc, m, shift, false);
            input_overlay_key_feedback(ol, desc, m, now,
                  input_overlay_show_inputs != OVERLAY_SHOW_INPUT_NONE);
            continue;
         }
         if (desc->stick.spring)
         {
            float bx = desc->floating_ring ? desc[-1].delta_x : 0;
            float by = desc->floating_ring ? desc[-1].delta_y : 0;
            float dx = desc->delta_x - bx, dy = desc->delta_y - by;
            overlay_stick_spring(&desc->stick, &m->spring, now,
                  desc->touch_mask != 0, &dx, &dy);
            desc->delta_x = dx + bx;
            desc->delta_y = dy + by;
         }
         if (!m->depth || (!m->threshold && type != OVERLAY_TYPE_ANALOG_L2
               && type != OVERLAY_TYPE_ANALOG_R2))
            overlay_v2_motion_sample(m, now, m->toggle ? m->latched : ol->active->descs[d].touch_mask != 0);
      }
   }
   if (button_pressed || ol_state->touch_count)
      input_overlay_post_poll(ol,
            button_pressed, opacity);
   else
      input_overlay_poll_clear(ol, opacity);

   /* The page and hide keys are commands. Showing physical controls
    * can clear their visual touch masks, so use the actual button bits. */
   if (ol->builtin_keyboard && !key_click)
      key_click = input_overlay_keyboard_command_click(ol_state, old_ol_state);

   /* A deliberate threshold crossing still counts when a different
    * finger lifts in the same poll. Coalesce both stages into one tick. */
   if (     input->keypress_vibrate
         && settings->bools.vibrate_on_keypress
         && ol_state->touch_count
         && (ol->builtin_keyboard ? key_click
            : travel_click || (ol_state->touch_count >= old_ol_state->touch_count
               && (osk_state_changed || input_overlay_feedback_changed(
                     ol_state, old_ol_state, pedal_released, slide_released)))))
      input->keypress_vibrate();

#ifdef HAVE_REMOTE_RETROPAD
   if (remote_pad_active && !remote_pad_entering)
   {
      uint32_t pos = ol_state->touch_count ? ol_state->touch[0] : 0;
      remote_pad_hold_poll(&remote_pad_exit, ol_state->touch_count,
            hitbox_touch_mask || (ol->flags & INPUT_OVERLAY_BLOCKED),
            VIDEO_POS_X(pos), VIDEO_POS_Y(pos), runloop_state_get_ptr()->iter_time);
   }
#endif
   old_hitbox_touch_mask  = hitbox_touch_mask;
   old_ptrdev_touch_mask  = ptrdev_touch_mask;
   old_blocked_touch_idx  = blocked_touch_idx;
   ptr_state->device_mask = 0;
}
#endif

/**
 * input_config_translate_str_to_rk:
 * @str                            : String to translate to key ID.
 *
 * Translates string representation to key identifier.
 *
 * Returns: key identifier.
 **/
enum retro_key input_config_translate_str_to_rk(const char *str, size_t len)
{
   const struct input_key_map *entry;
   char first;
   if (len == 1 && ISALPHA((int)*str))
      return (enum retro_key)(RETROK_a + (TOLOWER((int)*str) - (int)'a'));
   /* What most binds in a configuration file say */
   if (*str == 'n' && string_is_equal(str, "nul"))
      return RETROK_UNKNOWN;
   /* All key names begin with a lowercase ASCII letter. */
   first = (char)(*str | 0x20);
   for (entry = input_config_key_map; entry->str[0]; entry++)
      if (entry->str[0] == first
            && string_is_equal_noncase(entry->str + 1, str + 1))
         return (enum retro_key)entry->key;
   return RETROK_UNKNOWN;
}

/**
 * input_config_translate_str_to_bind_id:
 * @str                            : String to translate to bind ID.
 *
 * Translate string representation to bind ID.
 *
 * Returns: Bind ID value on success, otherwise
 * RARCH_BIND_LIST_END on not found.
 **/
unsigned input_config_translate_str_to_bind_id(const char *str)
{
   unsigned i;

   for (i = 0; input_config_bind_map[i].valid; i++)
      if (string_is_equal(str, input_config_bind_map[i].base))
         return i;

   return RARCH_BIND_LIST_END;
}

/* Every helper below returns the untruncated (would-be) length of what
 * it formatted, so one bind label longer than the destination pushes
 * _len past len, and each later "len - _len" size underflows to a huge
 * size_t: bionic's FORTIFY aborts on it, and the next copy's "s + _len"
 * writes out of bounds everywhere else. Saturate the offset at the last
 * writable byte after every segment. */
#define BIND_STR_CLAMP(_l, _cap) (((_l) < (_cap)) ? (_l) : ((_cap) - 1))

size_t input_config_get_bind_string(
      void *settings_data,
      char *s,
      const struct retro_keybind *bind,
      const struct retro_keybind *auto_bind,
      const struct input_bind_label *label,
      const struct input_bind_label *auto_label,
      bool show_auto,
      size_t len)
{
   settings_t *settings                 = (settings_t*)settings_data;
   const char *auto_suffix              = show_auto ? "(Auto)" : "";
   size_t _len                          = 0;
   int delim                            = 0;
   bool  input_descriptor_label_show    =
      settings->bools.input_descriptor_label_show;

   if (len == 0)
      return 0;
   *s                                 = '\0';

   if      (bind      && bind->joykey  != NO_BTN)
      _len = input_config_get_bind_string_joykey(
            input_descriptor_label_show,
            s, "", bind, label, len);
   else if (bind      && bind->joyaxis != AXIS_NONE)
      _len = input_config_get_bind_string_joyaxis(
            input_descriptor_label_show,
            s, "", bind, label, len);
   else if (auto_bind && auto_bind->joykey != NO_BTN)
      _len = input_config_get_bind_string_joykey(
            input_descriptor_label_show,
            s, auto_suffix, auto_bind, auto_label, len);
   else if (auto_bind && auto_bind->joyaxis != AXIS_NONE)
      _len = input_config_get_bind_string_joyaxis(
            input_descriptor_label_show,
            s, auto_suffix, auto_bind, auto_label, len);
   _len = BIND_STR_CLAMP(_len, len);

   if (*s)
      delim = 1;

#ifndef RARCH_CONSOLE
   {
      const char *key = input_keymaps_get_key_name(RETRO_KEYBIND_KEY(bind));
      if (*key && RETRO_KEYBIND_KEY(bind) != RETROK_UNKNOWN)
      {
         if (delim)
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, ", ", len - _len), len);
         _len     = BIND_STR_CLAMP(
               _len + snprintf(s + _len, len - _len,
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_KEY), key),
               len);
         delim = 1;
      }
   }
#endif

   if (RETRO_KEYBIND_HAS_MBUTTON(bind))
   {
      int tag = 0;
      switch (RETRO_KEYBIND_MBUTTON(bind))
      {
         case RETRO_DEVICE_ID_MOUSE_LEFT:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_LEFT;
            break;
         case RETRO_DEVICE_ID_MOUSE_RIGHT:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_RIGHT;
            break;
         case RETRO_DEVICE_ID_MOUSE_MIDDLE:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_MIDDLE;
            break;
         case RETRO_DEVICE_ID_MOUSE_BUTTON_4:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_BUTTON4;
            break;
         case RETRO_DEVICE_ID_MOUSE_BUTTON_5:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_BUTTON5;
            break;
         case RETRO_DEVICE_ID_MOUSE_WHEELUP:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_WHEEL_UP;
            break;
         case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_WHEEL_DOWN;
            break;
         case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_HORIZ_WHEEL_UP;
            break;
         case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN:
            tag = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_HORIZ_WHEEL_DOWN;
            break;
      }

      if (tag != 0)
      {
         if (delim)
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, ", ", len - _len), len);
         _len     = BIND_STR_CLAMP(
               _len + strlcpy(s + _len,
                     msg_hash_to_str((enum msg_hash_enums)tag), len - _len),
               len);
      }
   }

   /*completely empty?*/
   if (*s == '\0')
      _len = BIND_STR_CLAMP(
            _len + strlcpy(s + _len, RARCH_NO_BIND, len - _len), len);
   return _len;
}

size_t input_config_get_bind_string_joykey(
      bool input_descriptor_label_show,
      char *s, const char *suffix,
      const struct retro_keybind *bind,
      const struct input_bind_label *label, size_t len)
{
   const char *joykey_label = label ? label->joykey : NULL;
   size_t _len = 0;
   if (len == 0)
      return 0;
   if (GET_HAT_DIR(bind->joykey))
   {
      if (      joykey_label
            && (joykey_label && *joykey_label)
            && input_descriptor_label_show)
         return BIND_STR_CLAMP(fill_pathname_join_delim(s,
               joykey_label, suffix, ' ', len), len);
      /* TODO/FIXME - localize */
      _len  = BIND_STR_CLAMP((size_t)snprintf(s, len,
            "Hat #%u ", (unsigned)GET_HAT(bind->joykey)), len);
      switch (GET_HAT_DIR(bind->joykey))
      {
         case HAT_UP_MASK:
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, "Up",    len - _len), len);
            break;
         case HAT_DOWN_MASK:
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, "Down",  len - _len), len);
            break;
         case HAT_LEFT_MASK:
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, "Left",  len - _len), len);
            break;
         case HAT_RIGHT_MASK:
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, "Right", len - _len), len);
            break;
         default:
            _len  = BIND_STR_CLAMP(
                  _len + strlcpy_lit(s + _len, "?",     len - _len), len);
            break;
      }
   }
   else
   {
      if (      joykey_label
            && (joykey_label && *joykey_label)
            && input_descriptor_label_show)
         return BIND_STR_CLAMP(fill_pathname_join_delim(s,
               joykey_label, suffix, ' ', len), len);

      /* TODO/FIXME - localize */
      _len  = BIND_STR_CLAMP(strlcpy_lit(s, "Button ", len), len);
      _len  = BIND_STR_CLAMP(
            _len + snprintf(s + _len, len - _len, "%u",
                  (unsigned)bind->joykey), len);
   }

   if (suffix && *suffix)
      _len  = BIND_STR_CLAMP(
            _len + snprintf(s + _len, len - _len, " %s", suffix), len);

   return _len;
}

size_t input_config_get_bind_string_joyaxis(
      bool input_descriptor_label_show,
      char *s, const char *suffix,
      const struct retro_keybind *bind,
      const struct input_bind_label *label, size_t len)
{
   const char *joyaxis_label = label ? label->joyaxis : NULL;
   size_t _len = 0;
   if (len == 0)
      return 0;
   if (      joyaxis_label
         && (joyaxis_label && *joyaxis_label)
         && input_descriptor_label_show)
      return BIND_STR_CLAMP(fill_pathname_join_delim(s,
            joyaxis_label, suffix, ' ', len), len);

   /* TODO/FIXME - localize */
   _len = BIND_STR_CLAMP(strlcpy_lit(s, "Axis ", len), len);

   if (AXIS_NEG_GET(bind->joyaxis) != AXIS_DIR_NONE)
      _len  = BIND_STR_CLAMP(
            _len + snprintf(s + _len, len - _len, "-%u",
                  (unsigned)AXIS_NEG_GET(bind->joyaxis)), len);
   else if (AXIS_POS_GET(bind->joyaxis) != AXIS_DIR_NONE)
      _len  = BIND_STR_CLAMP(
            _len + snprintf(s + _len, len - _len, "+%u",
                  (unsigned)AXIS_POS_GET(bind->joyaxis)), len);

   if (suffix && *suffix)
      _len  = BIND_STR_CLAMP(
            _len + snprintf(s + _len, len - _len, " %s", suffix), len);

   return _len;
}

void osk_update_last_codepoint(
      unsigned *last_codepoint,
      unsigned *last_codepoint_len,
      const char *word)
{
   const char *letter         = word;
   const char    *pos         = letter;

   if (word[0] == 0)
   {
      *last_codepoint         = 0;
      *last_codepoint_len     = 0;
      return;
   }

   for (;;)
   {
      unsigned codepoint      = utf8_walk(&letter);
      if (letter[0] == 0)
      {
         *last_codepoint      = codepoint;
         *last_codepoint_len  = (unsigned)(letter - pos);
         break;
      }
      pos                     = letter;
   }
}

/* osk_update_last_codepoint() for the whole line: its last character
 * is found from the end, not by decoding the line from the start each
 * time a character goes in or comes out. */
static void osk_update_last_codepoint_of_line(
      unsigned *last_codepoint,
      unsigned *last_codepoint_len,
      const char *line, size_t size)
{
   const char *end = line + size;
   const char *pos = end;

   if (!size)
   {
      *last_codepoint     = 0;
      *last_codepoint_len = 0;
      return;
   }
   while (--pos > line && IS_UTF8_CONTINUATION(*pos));
   *last_codepoint_len = (unsigned)(end - pos);
   *last_codepoint     = utf8_walk(&pos);
}

#ifdef HAVE_LANGEXTRA
/* combine 3 korean elements. make utf8 character */
static unsigned get_kr_utf8(int c1, int c2, int c3)
{
   int  uv = c1 * (28 * 21) + c2 * 28 + c3 + 0xac00;
   int  tv = (uv >> 12) | ((uv & 0x0f00) << 2) | ((uv & 0xc0) << 2) | ((uv & 0x3f) << 16);
   return  (tv | 0x8080e0);
}

/* utf8 korean composition */
static unsigned get_kr_composition(char* pcur, char* padd)
{
   size_t _len;
   static char cc1[] = {"ㄱㄱㄲ ㄷㄷㄸ ㅂㅂㅃ ㅅㅅㅆ ㅈㅈㅉ"};
   static char cc2[] = {"ㅗㅏㅘ ㅗㅐㅙ ㅗㅣㅚ ㅜㅓㅝ ㅜㅔㅞ ㅜㅣㅟ ㅡㅣㅢ"};
   static char cc3[] = {"ㄱㄱㄲ ㄱㅅㄳ ㄴㅈㄵ ㄴㅎㄶ ㄹㄱㄺ ㄹㅁㄻ ㄹㅂㄼ ㄹㅅㄽ ㄹㅌㄾ ㄹㅍㄿ ㄹㅎㅀ ㅂㅅㅄ ㅅㅅㅆ"};
   static char s1[]  = {"ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣㆍㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ"};
   char *tmp1        = NULL;
   char *tmp2        = NULL;
   int c1            = -1;
   int c2            = -1;
   int c3            =  0;
   int nv            = -1;
   char utf8[8]      = {0, 0, 0, 0, 0, 0, 0, 0};
   unsigned ret      =  *((unsigned*)pcur);

   /* check korean */
   if (!pcur[0] || !pcur[1] || !pcur[2] || pcur[3])
      return ret;
   if (!padd[0] || !padd[1] || !padd[2] || padd[3])
      return ret;
   if ((tmp1 = strstr(s1, pcur)))
      c1 = (int)((tmp1 - s1) / 3);
   if ((tmp1 = strstr(s1, padd)))
      nv = (int)((tmp1 - s1) / 3);
   if (nv == -1 || nv >= 19 + 21)
      return ret;

   /* single element composition  */
   _len = strlcpy(utf8, pcur, sizeof(utf8));
   strlcpy(utf8 + _len, padd, sizeof(utf8) - _len);

   if ((tmp2 = strstr(cc1, utf8)))
   {
      *((unsigned*)padd) = *((unsigned*)(tmp2 + 6)) & 0xffffff;
      return 0;
   }
   else if ((tmp2 = strstr(cc2, utf8)))
   {
      *((unsigned*)padd) = *((unsigned*)(tmp2 + 6)) & 0xffffff;
      return 0;
   }
   if (tmp2 && tmp2 < cc2 + sizeof(cc2) - 10)
   {
      *((unsigned*)padd) = *((unsigned*)(tmp2 + 6)) & 0xffffff;
      return 0;
   }

   if (c1 >= 19)
      return ret;

   if (c1 == -1)
   {
      int tv = ((pcur[0] & 0x0f) << 12) | ((pcur[1] & 0x3f) << 6) | (pcur[2] & 0x03f);
      tv     = tv  - 0xac00;
      c1     = tv  / (28 * 21);
      c2     = (tv % (28 * 21)) / 28;
      c3     = (tv % (28));
      if (c1 < 0 || c1 >= 19 || c2 < 0 || c2 > 21 || c3 < 0 || c3 > 28)
         return ret;
   }

   if (c1 == -1 && c2 == -1 && c3 == 0)
      return ret;

   if (c2 == -1 && c3 == 0)
   {
      /* 2nd element attach */
      if (nv < 19)
         return ret;
      c2  = nv - 19;
   }
   else
      if (c2 >= 0 && c3 == 0)
      {
         if (nv < 19)
         {
            /* 3rd element attach */
            if (!(tmp1 = strstr(s1 + (19 + 21) * 3, padd)))
               return ret;
            c3 = (int)((tmp1 - s1) / 3 - 19 - 21);
         }
         else
         {
            /* 2nd element transform */
            strlcpy(utf8, s1 + (19 + c2) * 3, 4);
            utf8[3] = 0;
            strlcpy(utf8 + 3, padd, sizeof(utf8) - 3);
            if (    !(tmp2 = strstr(cc2, utf8))
                  || (tmp2 >= cc2 + sizeof(cc2) - 10))
               return ret;
            strlcpy(utf8, tmp2 + 6, 4);
            utf8[3] = 0;
            if (!(tmp1 = strstr(s1 + (19) * 3, utf8)))
               return ret;
            c2 = (int)((tmp1 - s1) / 3 - 19);
         }
      }
      else
         if (c3 > 0)
         {
            strlcpy(utf8, s1 + (19 + 21 + c3) * 3, 4);
            utf8[3] = 0;
            if (nv < 19)
            {
               /* 3rd element transform */
               strlcpy(utf8 + 3, padd, sizeof(utf8) - 3);
               if (    !(tmp2 = strstr(cc3, utf8))
                     || (tmp2 >= cc3 + sizeof(cc3) - 10))
                     return ret;
               strlcpy(utf8, tmp2 + 6, 4);
               utf8[3] = 0;
               if (!(tmp1 = strstr(s1 + (19 + 21) * 3, utf8)))
                  return ret;
               c3 = (int)((tmp1 - s1) / 3 - 19 - 21);
            }
            else
            {
               int tv = 0;
               if ((tmp2 = strstr(cc3, utf8)))
                  tv = (tmp2 - cc3) % 10;
               if (tv == 6)
               {
                  /*  complex 3rd element -> disassemble */
                  strlcpy(utf8, tmp2 - 3, 4);
                  if (!(tmp1 = strstr(s1, utf8)))
                     return ret;
                  tv = (int)((tmp1 - s1) / 3);
                  strlcpy(utf8, tmp2 - 6, 4);
                  if (!(tmp1 = strstr(s1 + (19 + 21) * 3, utf8)))
                     return ret;
                  c3 = (int)((tmp1 - s1) / 3 - 19 - 21);
               }
               else
               {
                  if (!(tmp1 = strstr(s1, utf8)) || (tmp1 - s1) >= 19 * 3)
                     return ret;
                  tv = (int)((tmp1 - s1) / 3);
                  c3 = 0;
               }
               *((unsigned*)padd) = get_kr_utf8(tv, nv - 19, 0);
               return get_kr_utf8(c1, c2, c3);
            }
         }
         else
            return ret;
   *((unsigned*)padd) = get_kr_utf8(c1, c2, c3);
   return 0;
}
#endif

#ifdef HAVE_LANGEXTRA
/* The composition shown in the line - a Korean syllable being made, as
 * UTF-8 in its low 3 bytes - which what comes next replaces. */
static uint32_t input_keyboard_composition;

/* How much of the line before the cursor is that composition. */
static size_t input_keyboard_composition_cut(
      const input_keyboard_line_t *state)
{
   size_t len = strlen((const char*)&input_keyboard_composition);
   return (     input_keyboard_composition && state->buffer
             && state->size >= len && state->ptr >= len) ? len : 0;
}
#endif

/**
 * input_keyboard_line_event:
 * @state                    : Input keyboard line handle.
 * @character                : Inputted character.
 *
 * Called on every keyboard character event.
 *
 * Returns: true (1) on success, otherwise false (0).
 **/
static bool input_keyboard_line_event(
      input_driver_state_t *input_st,
      input_keyboard_line_t *state, uint32_t character)
{
   char array[2];
   bool            ret         = false;
   const char            *word = NULL;
   char            c           = (character >= 128) ? '?' : character;
#ifdef HAVE_LANGEXTRA
   /* reset composition, when edit box is opened. */
   if (state->size == 0 || state->select_all)
      input_keyboard_composition = 0;
   /* reset composition, when 1 byte(=english) input */
   if (character && character < 0xff)
      input_keyboard_composition = 0;
   if (IS_COMPOSITION(character) || IS_END_COMPOSITION(character))
   {
      /* the composition shown in the line, which what comes now
       * replaces: taken out in the same move as that goes in */
      size_t cut = input_keyboard_composition_cut(state);

      if (IS_COMPOSITION_KR(character) && input_keyboard_composition)
      {
         unsigned new_comp;
         if (cut)
            input_keyboard_line_room(state, cut, 0);
         character   = character & 0xffffff;
         new_comp    = get_kr_composition((char*)&input_keyboard_composition, (char*)&character);
         if (new_comp)
            input_keyboard_line_append(state, (char*)&new_comp, 3);
         input_keyboard_composition = character;
         if (character)
            input_keyboard_line_append(state, (char*)&character,
                  strlen((char*)&character));
      }
      else
      {
         char  *dst = NULL;
         size_t n   = 0;

         if (IS_END_COMPOSITION(character))
            input_keyboard_composition = 0;
         else
            input_keyboard_composition = character & 0xffffff;
         character     &= 0xffffff;

         if (character)
         {
            n = strlen((char*)&character);
            if ((dst = input_keyboard_line_room(state, cut, n)))
               memcpy(dst, (char*)&character, n);
         }

         if (dst)
         {
            if (!state->rtl)
               state->rtl = input_keyboard_text_rtl(dst, n);
         }
         else if (cut)
            input_keyboard_line_room(state, cut, 0);
      }
      word = state->buffer;
   }
   else
#endif

   /* Treat extended chars as ? as we cannot support
    * printable characters for unicode stuff. */
   if (c == '\r' || c == '\n')
   {
      state->cb(state->userdata, state->buffer);

      array[0] = c;
      array[1] = 0;

      ret      = true;
      word     = array;
   }
   else if (c == '\b' || c == '\x7f') /* 0x7f is ASCII for del */
   {
      if (state->select_all)
      {
         state->buffer[0] = '\0';
         state->ptr = state->size = 0;
         state->select_all = false;
         state->rtl        = false;
         word = state->buffer;
      }
      else if (state->ptr && state->buffer)
      {
         size_t ptr = state->ptr;

         while (state->ptr)
         {
            state->ptr--;
            if (!IS_UTF8_CONTINUATION(state->buffer[state->ptr]))
               break;
         }

         memmove(state->buffer + state->ptr,
               state->buffer + ptr,
               state->size - ptr + 1);
         state->size -= ptr - state->ptr;
         if (state->rtl)
            state->rtl = input_keyboard_text_rtl(state->buffer, state->size);

         word     = state->buffer;
      }
   }
   else if (ISPRINT(c))
   {
      size_t new_size = state->select_all ? 1 : state->size + 1;
      input_keyboard_line_append(state, &c, 1);
      if (state->select_all || state->size != new_size)
         return false;

      array[0] = c;
      array[1] = 0;

      word     = array;
   }

   /* OSK - update last character */
   if (word && word == state->buffer)
      osk_update_last_codepoint_of_line(
            &input_st->osk_last_codepoint,
            &input_st->osk_last_codepoint_len,
            state->buffer, state->size);
   else if (word)
      osk_update_last_codepoint(
            &input_st->osk_last_codepoint,
            &input_st->osk_last_codepoint_len,
            word);

   return ret;
}

/* Paste into the edit buffer only. A pasted Return must never activate
 * the setting's completion callback. Reserve once, then filter directly
 * into the gap so that replacing a selection is all or nothing. */
static bool input_keyboard_line_paste(const char *text, size_t length, void *userdata)
{
   input_driver_state_t *input_st = (input_driver_state_t*)userdata;
   input_keyboard_line_t *line = &input_st->keyboard_line;
   size_t i, n = 0, cut = 0;
   char *dst;

   for (i = 0; i < length; i++)
      if ((unsigned char)text[i] >= 0x20 && text[i] != 0x7f)
         n++;
   if (!n)
      return false;
#ifdef HAVE_LANGEXTRA
   if (!line->select_all && line->size)
      cut = input_keyboard_composition_cut(line);
#endif
   if (!(dst = input_keyboard_line_room(line, cut, n)))
      return false;
   if (n == length)
      memcpy(dst, text, n);
   else
   {
      size_t out = 0;
      for (i = 0; i < length; i++)
         if ((unsigned char)text[i] >= 0x20 && text[i] != 0x7f)
            dst[out++] = text[i];
   }
#ifdef HAVE_LANGEXTRA
   input_keyboard_composition = 0;
#endif
   if (!line->rtl)
      line->rtl = input_keyboard_text_rtl(dst, n);
   osk_update_last_codepoint_of_line(&input_st->osk_last_codepoint,
         &input_st->osk_last_codepoint_len, line->buffer, line->size);
   input_st->osk_textbox_focus = true;
   return true;
}

static bool input_keyboard_command_modifier(uint16_t mod)
{
#if defined(__APPLE__)
   return (mod & (RETROKMOD_META | RETROKMOD_CTRL | RETROKMOD_ALT)) == RETROKMOD_META;
#else
   return (mod & (RETROKMOD_META | RETROKMOD_CTRL | RETROKMOD_ALT)) == RETROKMOD_CTRL;
#endif
}

static void input_keyboard_line_clipboard(input_driver_state_t *input_st, bool paste)
{
   if (paste)
      frontend_clipboard_read_text(input_keyboard_line_paste, input_st);
   else if (input_st->keyboard_line.size)
      frontend_clipboard_set_text(input_st->keyboard_line.buffer);
}

bool input_osk_native_active(void)
{
   /* Drivers that can report the panel state themselves raise the
    * flag from their poll, on the main thread. Everything below is a
    * backend whose panel state lives outside the input driver. */
   if (input_state_get_ptr()->flags & INP_FLAG_NATIVE_KB_SHOWN)
      return true;
#ifdef HAVE_MIST
   if (steam_has_osk_open())
      return true;
#endif
#ifdef HAVE_COCOATOUCH
   if (ios_keyboard_active())
      return true;
#endif
   return false;
}

bool input_osk_native_available(void)
{
   /* No Steam arm here: steam_has_osk_open() answers whether the
    * panel is up, which is not the same question, and the Steam OSK
    * has no cheap availability query. */
   if (input_state_get_ptr()->flags & INP_FLAG_NATIVE_KB_AVAIL)
      return true;
#ifdef HAVE_COCOATOUCH
   return true;
#else
   return false;
#endif
}

#ifdef HAVE_LANGEXTRA
#include "chinese_osk_pages.h"

/* The Chinese keyboard's first page for each pinyin initial, indexed by
 * the initial. i, u and v have no page: they begin no syllable. */
static const enum osk_type osk_chinese_first_page[] = {
   OSK_CHINESE_A_1,  OSK_CHINESE_B_1,  OSK_CHINESE_C_1,  OSK_CHINESE_D_1,
   OSK_CHINESE_E_1,  OSK_CHINESE_F_1,  OSK_CHINESE_G_1,  OSK_CHINESE_H_1,
   OSK_TYPE_UNKNOWN, OSK_CHINESE_J_1,  OSK_CHINESE_K_1,  OSK_CHINESE_L_1,
   OSK_CHINESE_M_1,  OSK_CHINESE_N_1,  OSK_CHINESE_O_1,  OSK_CHINESE_P_1,
   OSK_CHINESE_Q_1,  OSK_CHINESE_R_1,  OSK_CHINESE_S_1,  OSK_CHINESE_T_1,
   OSK_TYPE_UNKNOWN, OSK_TYPE_UNKNOWN, OSK_CHINESE_W_1,  OSK_CHINESE_X_1,
   OSK_CHINESE_Y_1,  OSK_CHINESE_Z_1
};

/* A page of the table for every character page, and none over. */
typedef char chinese_osk_pages_match_enum[
      (ARRAY_SIZE(chinese_osk_pages) == OSK_TYPE_LAST - OSK_CHINESE_A_1) ? 1 : -1];

/* The keys of the character page shown, each a character and its end:
 * what the grid's keys point at. One keyboard is shown at a time. */
static char osk_chinese_keys[CHINESE_OSK_PAGE_CHARS][4];

/* A Chinese page laid out in @grid (44 keys): the index as it is, or a
 * page of characters as the 4x11 grid. */
void input_osk_chinese_grid(char **grid, enum osk_type osk_idx)
{
   static const char *top[11] = {
      "1","2","3","4","5","6","7","8","9","0","\xe2\x87\xa6" /* ⇦ */ };
   static const char *row_end[3] = {
      "\xe2\x8f\x8e" /* ⏎ */, "\xe2\x87\xa9" /* ⇩ */, "\xe2\x8c\x82" /* ⌂ */ };
   const char *page;
   unsigned i;

   if (osk_idx == OSK_CHINESE_INDEX)
   {
      for (i = 0; i < 44; i++)
         grid[i] = (char*)chinese_index_grid[i];
      return;
   }
   if (osk_idx < OSK_CHINESE_A_1 || osk_idx >= OSK_TYPE_LAST)
      return;
   page = chinese_osk_pages[osk_idx - OSK_CHINESE_A_1];
   for (i = 0; i < 11; i++)
      grid[i] = (char*)top[i];
   for (i = 0; i < CHINESE_OSK_PAGE_CHARS; i++)
   {
      char *key = osk_chinese_keys[i];
      if (page[0])
      {
         key[0] = page[0];
         key[1] = page[1];
         key[2] = page[2];
         page  += 3;
      }
      else
         key[0] = '\0';
      key[3] = '\0';
      if (!key[0])
         key[1] = key[2] = '\0';
      grid[11 + (i / 10) * 11 + (i % 10)] = key;
   }
   for (i = 0; i < 3; i++)
      grid[21 + i * 11] = (char*)row_end[i];
}
#endif

/* The page after (@dir > 0) or before (< 0) @osk_idx, as the next-page
 * key and the menu's page triggers step: through the Latin pages, the
 * symbols if they are shown, and the other languages' pages, the
 * Chinese ones by their index alone - its pages of characters are
 * stepped through among themselves, the index before the first and
 * after the last. */
enum osk_type input_osk_step(enum osk_type osk_idx, int dir,
      bool show_symbol_pages)
{
   enum osk_type last = show_symbol_pages
#ifdef HAVE_LANGEXTRA
      ? OSK_CHINESE_INDEX
#else
      ? (enum osk_type)(OSK_TYPE_LAST - 1)
#endif
      : OSK_SYMBOLS_PAGE1;
#ifdef HAVE_LANGEXTRA
   if (osk_idx > OSK_CHINESE_INDEX)
   {
      if (dir < 0)
         return (enum osk_type)(osk_idx - 1);  /* the first: the index */
      return (osk_idx < OSK_TYPE_LAST - 1)
         ? (enum osk_type)(osk_idx + 1) : OSK_CHINESE_INDEX;
   }
#endif
   if (dir < 0)
      return (osk_idx > OSK_TYPE_UNKNOWN + 1)
         ? (enum osk_type)(osk_idx - 1) : last;
   return (osk_idx < last)
      ? (enum osk_type)(osk_idx + 1) : (enum osk_type)(OSK_TYPE_UNKNOWN + 1);
}

void input_event_osk_append(
      input_keyboard_line_t *keyboard_line,
      enum osk_type *osk_idx,
      unsigned *osk_last_codepoint,
      unsigned *osk_last_codepoint_len,
      int ptr,
      bool show_symbol_pages,
      const char *word,
      size_t len)
{
   if (*osk_idx == OSK_UPPERCASE_LATIN && (ptr == 0 || ptr == 1))
   {
      input_keyboard_line_clipboard(&input_driver_st, ptr == 1);
      return;
   }
#ifdef HAVE_LANGEXTRA
   if (memcmp(word, "\xe2\x87\xa6", 4) == 0) /* backspace character */
      input_keyboard_event(true, '\x7f', '\x7f', 0, RETRO_DEVICE_KEYBOARD);
   else if (memcmp(word, "\xe2\x8f\x8e", 4) == 0) /* return character */
      input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);
   else if (   *osk_idx >= OSK_CHINESE_INDEX
            && (   memcmp(word, "\xe2\x87\xa7", 4) == 0 /* up arrow */
                || memcmp(word, "\xe2\x8c\x82", 4) == 0)) /* house */
   {
      /* Chinese pages come last in the enum, so this covers all of
       * them. On a page it is "back to the initial index"; the index
       * itself is its own parent, so there it leaves the keyboard. */
      *osk_idx = (*osk_idx == OSK_CHINESE_INDEX)
            ? OSK_LOWERCASE_LATIN : OSK_CHINESE_INDEX;
   }
   else if (memcmp(word, "\xe2\x87\xa7", 4) == 0) /* up arrow */
      *osk_idx = OSK_UPPERCASE_LATIN;
   else if (memcmp(word, "\xe2\x87\xa9", 4) == 0) /* down arrow */
      *osk_idx = OSK_LOWERCASE_LATIN;
   else if (memcmp(word, "\xe2\x8a\x95", 4) == 0) /* plus sign (next button) */
   {
      if (*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE) == RETRO_LANGUAGE_KOREAN)
      {
         static int prv_osk = OSK_TYPE_UNKNOWN + 1;
         if (*osk_idx < OSK_KOREAN_PAGE1)
         {
            prv_osk = *osk_idx;
            *osk_idx = OSK_KOREAN_PAGE1;
         }
         else
            *osk_idx = (enum osk_type)prv_osk;
      }
      else
         *osk_idx = input_osk_step(*osk_idx, 1, show_symbol_pages);
   }
   else if (*osk_idx == OSK_KOREAN_PAGE1 && word && len == 3)
   {
      unsigned character = *((unsigned*)word) | 0x01000000;
      input_keyboard_line_event(&input_driver_st, keyboard_line, character);
   }
   else if (   *osk_idx == OSK_CHINESE_INDEX
            && len == 1 && word[0] >= 'a' && word[0] <= 'z')
   {
      /* an initial on the index page: its first page */
      enum osk_type first = osk_chinese_first_page[word[0] - 'a'];
      if (first != OSK_TYPE_UNKNOWN)
         *osk_idx = first;
   }
#else
   if (memcmp(word, "Bksp", 5) == 0)
      input_keyboard_event(true, '\x7f', '\x7f', 0, RETRO_DEVICE_KEYBOARD);
   else if (memcmp(word, "Enter", 6) == 0)
      input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);
   else if (memcmp(word, "Upper", 6) == 0)
      *osk_idx = OSK_UPPERCASE_LATIN;
   else if (memcmp(word, "Lower", 6) == 0)
      *osk_idx = OSK_LOWERCASE_LATIN;
   else if (memcmp(word, "Next", 5) == 0)
      *osk_idx = input_osk_step(*osk_idx, 1, show_symbol_pages);
#endif
   else
   {
      input_keyboard_line_append(keyboard_line, word, len);
      osk_update_last_codepoint(
            osk_last_codepoint,
            osk_last_codepoint_len,
            word);
   }
}

void *input_driver_init_wrap(input_driver_t *input, const char *name)
{
   void *ret = NULL;
   if (!input || !input->init)
      return NULL;
   /* the keyboards and mice listed are the last driver's; the one
    * starting lists its own, if it can tell them apart */
   input_config_clear_keyboard_display_names();
   input_config_clear_mouse_info();
   /* Only the listed identities are read. The driver fills them anew. */
   memset(input_driver_st.keyboard_choice, 0,
         sizeof(input_driver_st.keyboard_choice));
   input_driver_st.keyboard_identities = 0;
   input_driver_st.keyboard_absent     = 0;
   input_driver_st.mouse_identities    = 0;
   input_driver_st.mouse_pinned        = 0;
   input_driver_st.mouse_absent        = 0;
   if ((ret = input->init(name)))
   {
      /* Sensor enables belong to the previous driver instance. Let the
       * next poll replay any outstanding core or shader requests. */
      input_driver_st.frontend_sensors_enabled = false;
      input_driver_init_joypads();
      return ret;
   }
   return NULL;
}

bool input_driver_find_driver(settings_t *settings,
      const char *prefix, bool verbosity_enabled)
{
   int i = (int)driver_find_index("input_driver",
         settings->arrays.input_driver);

   if (i >= 0)
   {
      input_driver_st.current_driver = (input_driver_t*)input_drivers[i];
      RARCH_LOG("[Input] Found %s: \"%s\".\n", prefix,
            input_driver_st.current_driver->ident);
   }
   else
   {
      input_driver_t *tmp = NULL;
      if (verbosity_enabled)
      {
         unsigned d;
         RARCH_ERR("Couldn't find any %s named \"%s\"\n", prefix,
               settings->arrays.input_driver);
         RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
         for (d = 0; input_drivers[d]; d++)
            RARCH_LOG_OUTPUT("\t%s\n", input_drivers[d]->ident);
         RARCH_WARN("Going to default to first %s...\n", prefix);
      }

      tmp = (input_driver_t*)input_drivers[0];
      if (!tmp)
         return false;
      input_driver_st.current_driver = tmp;
   }

   return true;
}

void input_mapper_reset(void *data)
{
   unsigned i;
   input_mapper_t *handle = (input_mapper_t*)data;

   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned j;
      for (j = 0; j < 8; j++)
      {
         handle->analog_value[i][j]           = 0;
         handle->buttons[i].data[j]           = 0;
         handle->buttons[i].analogs[j]        = 0;
      }
      for (j = 0; j < ARRAY_SIZE(handle->buttons[i].analog_buttons); j++)
         handle->buttons[i].analog_buttons[j] = 0;
   }
   for (i = 0; i < RETROK_LAST; i++)
      handle->key_button[i]         = 0;
   for (i = 0; i < (RETROK_LAST / 32 + 1); i++)
      handle->keys[i]               = 0;
}

/**
 * Sets the sensor state. Used by RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE.
 *
 * @param port
 * @param action
 * @param rate
 *
 * @return true if the sensor state has been successfully set
 **/
bool input_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate)
{
   settings_t *settings        = config_get_ptr();
   /* Default to enabled if settings not loaded yet (matches config default) */
   bool input_sensors_enable   = settings
      ? settings->bools.input_sensors_enable
      : true;
   unsigned joy_idx            = settings
      ? settings->uints.input_joypad_index[port]
      : port;
   return input_driver_set_sensor(
      joy_idx, input_sensors_enable, action, rate);
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* Once a session lays out its ports: false past console k's block,
 * else its port moved to the global one */
static bool runloop_console_port(unsigned k, unsigned *port)
{
   const runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (!runloop_st->consoles[0].port_count)
      return true;
   if (*port >= runloop_st->consoles[k].port_count)
      return false;
   *port += runloop_st->consoles[k].port_base;
   return true;
}
#endif

/* ===== BEGIN input core sensor wrappers ===== */
/* Core-facing wrappers that track which sensors the core has enabled.
 * Used as the retro_sensor_interface callbacks so the frontend knows
 * what the core requested independently of shader/platform enables. */
static bool input_core_set_sensor_state_inst(unsigned slot,
      unsigned port, enum retro_sensor_action action, unsigned rate)
{
   input_driver_state_t *input_st = &input_driver_st;
   unsigned idx                   = RETRO_SENSOR_INDEX(action);

   CORE_INSTANCE_PROBE("sensor_set", NULL, slot);

   /* A sub-device's sensor (RETRO_SENSOR_SUBDEVICE): passed on as it
    * came, for a joypad driver that knows the controller's parts */
   if (idx)
   {
      uint8_t bit;
      if (idx > INPUT_SENSOR_SUBDEVICES)
         return false;
      switch (RETRO_SENSOR_BASE(action))
      {
         case RETRO_SENSOR_ACCELEROMETER_ENABLE:
         case RETRO_SENSOR_ACCELEROMETER_DISABLE:
            bit = (uint8_t)(1u << (2 * (idx - 1)));
            break;
         case RETRO_SENSOR_GYROSCOPE_ENABLE:
         case RETRO_SENSOR_GYROSCOPE_DISABLE:
            bit = (uint8_t)(2u << (2 * (idx - 1)));
            break;
         default:
            return false;
      }
      if (     RETRO_SENSOR_BASE(action) == RETRO_SENSOR_ACCELEROMETER_ENABLE
            || RETRO_SENSOR_BASE(action) == RETRO_SENSOR_GYROSCOPE_ENABLE)
      {
         if (!input_set_sensor_state(port, action, rate))
            return false;
         input_st->core_sub_sensors |= bit;
         return true;
      }
      input_st->core_sub_sensors &= (uint8_t)~bit;
      return input_set_sensor_state(port, action, rate);
   }

   switch (action)
   {
      case RETRO_SENSOR_ACCELEROMETER_ENABLE:
         input_st->core_accel_rate = rate;
         break;
      case RETRO_SENSOR_ACCELEROMETER_DISABLE:
         input_st->core_accel_rate = 0;
         break;
      case RETRO_SENSOR_GYROSCOPE_ENABLE:
         input_st->core_gyro_rate = rate;
         break;
      case RETRO_SENSOR_GYROSCOPE_DISABLE:
         input_st->core_gyro_rate = 0;
         break;
      default:
         break;
   }

   /* pass through to the driver directly. */
   return input_set_sensor_state(port, action, rate);
}

bool input_core_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate)
{
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (!runloop_console_port(0, &port))
      return false;
#endif
   return input_core_set_sensor_state_inst(CORE_INSTANCE_MAIN_SLOT, port,
         action, rate);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static bool input_core_set_sensor_state_shadow(unsigned port,
      enum retro_sensor_action action, unsigned rate)
{
   return input_core_set_sensor_state_inst(CORE_INSTANCE_SHADOW_SLOT, port,
         action, rate);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define INPUT_CORE_SET_SENSOR_STATE_CONSOLE(k) \
static bool input_core_set_sensor_state_console##k(unsigned port, \
      enum retro_sensor_action action, unsigned rate) \
{ \
   if (!runloop_console_port(k, &port)) \
      return false; \
   return input_core_set_sensor_state_inst(CORE_INSTANCE_CONSOLE_SLOT(k), \
         port, action, rate); \
}
CORE_INSTANCE_FOR_CONSOLES(INPUT_CORE_SET_SENSOR_STATE_CONSOLE)
#endif

const retro_set_sensor_state_t
input_core_set_sensor_state_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(input_core_set_sensor_state,
         input_core_set_sensor_state_shadow);

static float input_core_get_sensor_state_inst(unsigned slot,
      unsigned port, unsigned id)
{
   input_driver_state_t *input_st = &input_driver_st;
   unsigned idx                   = RETRO_SENSOR_INDEX(id);

   CORE_INSTANCE_PROBE("sensor_get", NULL, slot);

   if (idx)
   {
      unsigned base = RETRO_SENSOR_BASE(id);
      unsigned bit;
      if (idx > INPUT_SENSOR_SUBDEVICES)
         return 0.0f;
      if (base <= RETRO_SENSOR_ACCELEROMETER_Z)
         bit = 1u << (2 * (idx - 1));
      else if (base <= RETRO_SENSOR_GYROSCOPE_Z)
         bit = 2u << (2 * (idx - 1));
      else
         return 0.0f;
      if (!(input_st->core_sub_sensors & bit))
         return 0.0f;
      return input_get_sensor_state(port, id);
   }

   /* Only return data for sensor types the core has enabled */
   if (id <= RETRO_SENSOR_ACCELEROMETER_Z && !input_st->core_accel_rate)
      return 0.0f;
   if (  id >= RETRO_SENSOR_GYROSCOPE_X
      && id <= RETRO_SENSOR_GYROSCOPE_Z
      && !input_st->core_gyro_rate)
      return 0.0f;

   return input_get_sensor_state(port, id);
}

float input_core_get_sensor_state(unsigned port, unsigned id)
{
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (!runloop_console_port(0, &port))
      return 0.0f;
#endif
   return input_core_get_sensor_state_inst(CORE_INSTANCE_MAIN_SLOT, port,
         id);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static float input_core_get_sensor_state_shadow(unsigned port, unsigned id)
{
   return input_core_get_sensor_state_inst(CORE_INSTANCE_SHADOW_SLOT, port,
         id);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define INPUT_CORE_GET_SENSOR_STATE_CONSOLE(k) \
static float input_core_get_sensor_state_console##k(unsigned port, \
      unsigned id) \
{ \
   if (!runloop_console_port(k, &port)) \
      return 0.0f; \
   return input_core_get_sensor_state_inst(CORE_INSTANCE_CONSOLE_SLOT(k), \
         port, id); \
}
CORE_INSTANCE_FOR_CONSOLES(INPUT_CORE_GET_SENSOR_STATE_CONSOLE)
#endif

const retro_sensor_get_input_t
input_core_get_sensor_state_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(input_core_get_sensor_state,
         input_core_get_sensor_state_shadow);
/* ===== END input core sensor wrappers ===== */

const char *joypad_driver_name(unsigned i)
{
   const input_device_driver_t *joypad = input_driver_st.primary_joypad;
#ifdef HAVE_OPENXR
   joypad = input_openxr_joypad(joypad);
#endif
   if (!joypad || !joypad->name)
      return NULL;
   return joypad->name(i);
}

static void input_rumble_forget(void);
static uint32_t input_driver_detect_settings(const settings_t *settings);

/* The joypad driver, restarted because controllers came or went.
 *
 * On Windows that is asked for from the window procedure - a device
 * notification, then a timer - and with threaded video the window
 * procedure runs on the video thread. The restart destroys the joypad
 * driver and its pad tables, starts the registry over and has the
 * driver report every controller again: on that thread it did all of
 * that while the frontend's thread could be in the middle of a poll,
 * reading the tables being freed.
 *
 * Asked for on another thread, it is only noted, and the next
 * input_driver_poll() - the frontend's thread, before it polls
 * anything - does it. Asked for on the frontend's own thread it is
 * done at once, as before. */
#ifdef HAVE_THREADS
/* 0: none due. 1: due. 2: due, and the driver is given the input
 * driver's data, as the caller gave it. */
static retro_atomic_int_t input_joypad_reinit_due;
#endif

static void joypad_driver_reinit_now(void *data,
      const char *joypad_driver_name);

void joypad_driver_reinit(void *data, const char *joypad_driver_name)
{
#ifdef HAVE_THREADS
   if (!task_is_on_main_thread())
   {
      retro_atomic_store_release_int(&input_joypad_reinit_due,
            data ? 2 : 1);
      return;
   }
#endif
   joypad_driver_reinit_now(data, joypad_driver_name);
}

#ifdef HAVE_THREADS
/* The poll's: a restart another thread asked for. The driver is the
 * one the setting names - what the callers pass. True if one was
 * done, and the joypad drivers are not the ones they were. */
static bool joypad_driver_reinit_take(void)
{
   int due = retro_atomic_load_relaxed_int(&input_joypad_reinit_due);

   if (!due)
      return false;
   due = retro_atomic_exchange_int(&input_joypad_reinit_due, 0);
   if (!due)
      return false;
   RARCH_DBG("[Input] Controllers changed: the joypad driver is restarted"
         " by the poll.\n");
   joypad_driver_reinit_now(
         (due == 2) ? input_driver_st.current_data : NULL,
         config_get_ptr()->arrays.input_joypad_driver);
   return true;
}
#endif

static void joypad_driver_reinit_now(void *data,
      const char *joypad_driver_name)
{
   input_rumble_forget();

   if (input_driver_st.primary_joypad)
   {
      const input_device_driver_t *tmp  = input_driver_st.primary_joypad;
      input_driver_st.primary_joypad    = NULL;
      /* Run poll one last time in order to detect disconnections */
      tmp->poll();
      tmp->destroy();
#ifdef HAVE_HID
      input_beside_stop();
#endif
   }
   if (!input_driver_st.primary_joypad)
   {
      input_driver_registry_restart();
      strlcpy(input_driver_st.joypad_setting_at_init,
            joypad_driver_name ? joypad_driver_name : "",
            sizeof(input_driver_st.joypad_setting_at_init));
      input_driver_st.detect_settings_at_init =
            input_driver_detect_settings(config_get_ptr());
      input_driver_st.primary_joypad    = input_joypad_init_driver(joypad_driver_name, data);
   }
}

/**
 * Retrieves the sensor state associated with the provided port and ID.
 *
 * @param port
 * @param id    Sensor ID
 *
 * @return The current state associated with the port and ID as a float
 **/
/**
 * Internal version that accepts a pre-resolved settings pointer,
 * avoiding repeated config_get_ptr() calls when invoked in a batch
 * (e.g. the per-frame sensor cache update in input_driver_poll).
 */
static float input_get_sensor_state_internal(
      settings_t *settings, unsigned port, unsigned id)
{
   float raw_value;
   unsigned joy_idx;
   bool input_sensors_enable = false;
   float sensitivity         = 1.0f;
   /* a sub-device's sensor is turned and scaled as the controller's;
    * the profile's axis remap is the controller's own */
   unsigned idx              = RETRO_SENSOR_INDEX(id);
   unsigned fetch_id;
   float sign                = 1.0f;

   id                        = RETRO_SENSOR_BASE(id);
   fetch_id                  = id;

   /* Return 0 if settings unavailable (e.g., during driver transitions) */
   if (!settings)
      return 0.0f;

   if (port >= MAX_USERS)
      return 0.0f;

   input_sensors_enable = settings->bools.input_sensors_enable;
   joy_idx              = settings->uints.input_joypad_index[port];

   /* Return 0 when sensors disabled */
   if (!input_sensors_enable)
      return 0.0f;

   /* Apply sensor axis remap from autoconfig profile */
   if (!idx && id <= RETRO_SENSOR_GYROSCOPE_Z)
   {
      const input_sensor_map_t *map = input_config_get_sensor_map(joy_idx);
      if (map && map->axes[id].source >= 0)
      {
         fetch_id = (unsigned)map->axes[id].source;
         sign     = (float)map->axes[id].sign;
      }
   }

   /* Get sensitivity for sensor type */
   if (id >= RETRO_SENSOR_ACCELEROMETER_X && id <= RETRO_SENSOR_ACCELEROMETER_Z)
      sensitivity = settings->floats.input_sensor_accelerometer_sensitivity;
   else if (id >= RETRO_SENSOR_GYROSCOPE_X && id <= RETRO_SENSOR_GYROSCOPE_Z)
      sensitivity = settings->floats.input_sensor_gyroscope_sensitivity;

   /* Apply sensor orientation rotation for X and Y axes.
    * Skip on iOS/tvOS — cocoa_input handles rotation at the driver level.
    * Setting values: 0=Auto, 1=0°, 2=90°, 3=180°, 4=270°
    * Rotation transforms (clockwise):
    * 0°:   (x, y)   -> (x, y)
    * 90°:  (x, y)   -> (y, -x)
    * 180°: (x, y)   -> (-x, -y)
    * 270°: (x, y)   -> (-y, x)
    * Both accelerometer and gyroscope use the same orientation setting
    * since they share the same physical sensor orientation */
#ifndef HAVE_COCOATOUCH
   if (id == RETRO_SENSOR_ACCELEROMETER_X || id == RETRO_SENSOR_ACCELEROMETER_Y ||
       id == RETRO_SENSOR_GYROSCOPE_X || id == RETRO_SENSOR_GYROSCOPE_Y)
   {
      unsigned orientation_setting = settings->uints.input_sensor_orientation;
      unsigned rotation = 0;
      bool is_gyro = (id == RETRO_SENSOR_GYROSCOPE_X || id == RETRO_SENSOR_GYROSCOPE_Y);
      bool is_x_axis = (id == RETRO_SENSOR_ACCELEROMETER_X || id == RETRO_SENSOR_GYROSCOPE_X);

      if (orientation_setting == 0)
      {
         /* Auto: detect from platform */
#ifdef ANDROID
         if (g_android)
            rotation = g_android->detected_screen_rotation;
#endif
      }
      else
      {
         /* Manual: setting 1=0°, 2=90°, 3=180°, 4=270° */
         rotation = orientation_setting - 1;
      }

      switch (rotation)
      {
         case 1: /* 90° CW: X->Y, Y->-X */
            if (is_x_axis)
               fetch_id = is_gyro ? RETRO_SENSOR_GYROSCOPE_Y : RETRO_SENSOR_ACCELEROMETER_Y;
            else
            {
               fetch_id = is_gyro ? RETRO_SENSOR_GYROSCOPE_X : RETRO_SENSOR_ACCELEROMETER_X;
               sign    *= -1.0f;
            }
            break;
         case 2: /* 180°: X->-X, Y->-Y */
            sign *= -1.0f;
            break;
         case 3: /* 270° CW: X->-Y, Y->X */
            if (is_x_axis)
            {
               fetch_id = is_gyro ? RETRO_SENSOR_GYROSCOPE_Y : RETRO_SENSOR_ACCELEROMETER_Y;
               sign    *= -1.0f;
            }
            else
               fetch_id = is_gyro ? RETRO_SENSOR_GYROSCOPE_X : RETRO_SENSOR_ACCELEROMETER_X;
            break;
         default: /* 0°: no change */
            break;
      }
   }
#endif /* HAVE_COCOATOUCH */

   /* Get raw sensor value (use fetch_id for rotated axes) */
   raw_value = input_driver_get_sensor(joy_idx, true,
         RETRO_SENSOR_SUBDEVICE(idx, fetch_id));

   /* Apply sensitivity and rotation sign */
   return raw_value * sensitivity * sign;
}

float input_get_sensor_state(unsigned port, unsigned id)
{
   return input_get_sensor_state_internal(config_get_ptr(), port, id);
}

void input_sensor_start_rest_capture(void)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->rest_accum[0]       = 0.0f;
   input_st->rest_accum[1]       = 0.0f;
   input_st->rest_accum[2]       = 0.0f;
   input_st->rest_sample_count   = 0;
   input_st->rest_capturing      = true;
}

static void input_sensor_update_rest_capture(settings_t *settings)
{
   input_driver_state_t *input_st = &input_driver_st;

   if (!input_st->rest_capturing)
      return;

   input_st->rest_accum[0] += input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_ACCELEROMETER_X);
   input_st->rest_accum[1] += input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_ACCELEROMETER_Y);
   input_st->rest_accum[2] += input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_ACCELEROMETER_Z);
   input_st->rest_sample_count++;

   if (input_st->rest_sample_count >= 30)
   {
      input_st->sensor_accelerometer_rest[0] = input_st->rest_accum[0] / 30.0f;
      input_st->sensor_accelerometer_rest[1] = input_st->rest_accum[1] / 30.0f;
      input_st->sensor_accelerometer_rest[2] = input_st->rest_accum[2] / 30.0f;
      input_st->rest_capturing = false;
   }
}

/* The device registry, kept in step with what the joypad drivers
 * report. A mirror for now: it names each controller and recognises
 * one that comes back, and the log says which; ports are assigned as
 * before. */
static input_registry_t input_registry;

/* Which port reads each pad, as the joypad driver was last told: it is
 * told again only when the ports change, or it or a pad beside it
 * starts. Looked at every 32 polls. */
static unsigned input_player_lights_tick;
static unsigned input_player_lights_index[MAX_USERS];
static unsigned input_player_lights_users;
static bool     input_player_lights_told;

/* The device numbers, shared with the sources beside the joypad
 * driver (input_device_pool.h). */
static input_device_pool_t input_device_pool;
static bool input_device_pool_ready;

typedef char input_device_pool_fits[
   (MAX_USERS <= INPUT_POOL_DEVICES) ? 1 : -1];

static input_device_pool_t *input_driver_device_pool(void)
{
   if (!input_device_pool_ready)
   {
      input_device_pool_init(&input_device_pool);
      input_device_pool_ready = true;
   }
   return &input_device_pool;
}

int input_driver_device_claim(unsigned source, unsigned slot)
{
   return input_device_pool_claim(input_driver_device_pool(), source, slot);
}

void input_driver_device_release(unsigned source, unsigned slot)
{
   input_device_pool_release(input_driver_device_pool(), source, slot);
}

#ifdef HAVE_HID
/* A HID source beside the joypad driver: pads no joypad driver sees,
 * a DualShock 3 bound to WinUSB for one. Its pads take numbers from
 * the pool, and while it has any the joypad driver is reached through
 * input_beside_joypad, which hands each of their numbers to the
 * source and every other number to the driver. With none, the driver
 * is reached directly, as before. */
#define INPUT_BESIDE_SOURCE 0

typedef struct
{
   char     name[64];
   uint16_t vid;
   uint16_t pid;
   int8_t   number;  /* -1: not on one */
} input_beside_pad_t;

static struct
{
   const hid_driver_t *drv;
   void *data;
   const hid_driver_t *override; /* a test's, in place of the platform's */
   const input_device_driver_t *real; /* while input_beside_joypad stands in */
   input_beside_pad_t pads[INPUT_POOL_SLOTS];
   bool tried;
   bool starting; /* in its init, which may find pads before data is known */
} input_beside;

static input_device_driver_t input_beside_joypad;

static const hid_driver_t *input_beside_source(void)
{
   if (input_beside.override)
      return input_beside.override;
#if defined(HAVE_WINUSB) && defined(HAVE_THREADS)
   return &winusb_hid;
#else
   return NULL;
#endif
}

void input_driver_beside_override(const hid_driver_t *drv)
{
   if (!drv && input_beside.drv && input_beside.drv == input_beside.override)
      input_beside_stop();
   input_beside.override = drv;
   if (!input_beside.drv)
      input_beside.tried = false;
}

/* The source's slot behind device number @pad, if it is one of its. */
static INLINE bool input_beside_slot(unsigned pad, unsigned *slot)
{
   unsigned source;
   return input_device_pool_owner(&input_device_pool, pad, &source, slot);
}

static bool input_beside_query_pad(unsigned pad)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return true;
   return input_beside.real->query_pad && input_beside.real->query_pad(pad);
}

static int32_t input_beside_button(unsigned pad, uint16_t key)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->button(input_beside.data, slot, key);
   return input_beside.real->button(pad, key);
}

static int16_t input_beside_state(rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys, const uint32_t *joyaxes, unsigned port)
{
   unsigned slot;
   if (input_beside_slot(joypad_info->joy_idx, &slot))
   {
      rarch_joypad_info_t info = *joypad_info;
      info.joy_idx             = (uint16_t)slot;
      return input_beside.drv->state(input_beside.data, &info,
            joykeys, joyaxes, port);
   }
   return input_beside.real->state(joypad_info, joykeys, joyaxes, port);
}

static void input_beside_get_buttons(unsigned pad, input_bits_t *state)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      input_beside.drv->get_buttons(input_beside.data, slot, state);
   else
      input_beside.real->get_buttons(pad, state);
}

static int16_t input_beside_axis(unsigned pad, uint32_t joyaxis)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->axis(input_beside.data, slot, joyaxis);
   return input_beside.real->axis(pad, joyaxis);
}

static void input_beside_poll_real(void)
{
   if (input_beside.real->poll)
      input_beside.real->poll();
}

static bool input_beside_set_rumble(unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->set_rumble
         && input_beside.drv->set_rumble(input_beside.data, slot,
               effect, strength);
   return input_beside.real->set_rumble
      && input_beside.real->set_rumble(pad, effect, strength);
}

static bool input_beside_set_rumble_gain(unsigned pad, unsigned gain)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return false;
   return input_beside.real->set_rumble_gain
      && input_beside.real->set_rumble_gain(pad, gain);
}

static bool input_beside_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate)
{
   unsigned slot;
   if (input_beside_slot(port, &slot))
      return input_beside.drv->set_sensor_state
         && input_beside.drv->set_sensor_state(input_beside.data, slot,
               action, rate);
   return input_beside.real->set_sensor_state
      && input_beside.real->set_sensor_state(port, action, rate);
}

static bool input_beside_get_sensor_input(unsigned port, unsigned id,
      float *value)
{
   unsigned slot;
   if (input_beside_slot(port, &slot))
      return input_beside.drv->get_sensor_input
         && input_beside.drv->get_sensor_input(input_beside.data, slot,
               id, value);
   return input_beside.real->get_sensor_input
      && input_beside.real->get_sensor_input(port, id, value);
}

static const char *input_beside_name(unsigned pad)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->name
         ? input_beside.drv->name(input_beside.data, slot) : NULL;
   return input_beside.real->name ? input_beside.real->name(pad) : NULL;
}

static bool input_beside_get_bt_host(unsigned pad, uint8_t *addr)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->get_bt_host
         && input_beside.drv->get_bt_host(input_beside.data, slot, addr);
   return input_beside.real->get_bt_host
      && input_beside.real->get_bt_host(pad, addr);
}

static bool input_beside_set_bt_host(unsigned pad, const uint8_t *addr)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->set_bt_host
         && input_beside.drv->set_bt_host(input_beside.data, slot, addr);
   return input_beside.real->set_bt_host
      && input_beside.real->set_bt_host(pad, addr);
}

static void input_beside_set_player(unsigned pad, unsigned player)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
   {
      if (input_beside.drv->set_player)
         input_beside.drv->set_player(input_beside.data, slot, player);
   }
   else if (input_beside.real->set_player)
      input_beside.real->set_player(pad, player);
}

/* The source's pads lent as it lends them, the driver's as it does */
static const input_pad_view_t *input_beside_view(unsigned pad)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return input_beside.drv->view
         ? input_beside.drv->view(input_beside.data, slot) : NULL;
   return input_beside.real->view ? input_beside.real->view(pad) : NULL;
}

/* the source's pads lend theirs */
static bool input_beside_get_touchpad(unsigned pad, input_pad_view_t *view)
{
   unsigned slot;
   if (input_beside_slot(pad, &slot))
      return false;
   return input_beside.real->get_touchpad(pad, view);
}

/* Standing in for the driver, it goes when the driver goes. */
static void input_beside_destroy(void)
{
   const input_device_driver_t *real = input_beside.real;
   input_beside.real = NULL;
   if (real && real->destroy)
      real->destroy();
}

/* input_beside_joypad stands in for the driver while the source has a
 * pad, and the driver is reached directly again when it has none. */
static void input_beside_route(input_driver_state_t *st)
{
   bool want = input_device_pool.beside != 0;

   if (want && st->primary_joypad && !input_beside.real)
   {
      const input_device_driver_t *real = st->primary_joypad;
      input_beside_joypad.init             = NULL;
      input_beside_joypad.query_pad        = input_beside_query_pad;
      input_beside_joypad.destroy          = input_beside_destroy;
      input_beside_joypad.button           = input_beside_button;
      input_beside_joypad.state            = input_beside_state;
      input_beside_joypad.get_buttons      = input_beside_get_buttons;
      input_beside_joypad.axis             = input_beside_axis;
      input_beside_joypad.poll             = input_beside_poll_real;
      input_beside_joypad.set_rumble       = input_beside_set_rumble;
      input_beside_joypad.set_rumble_gain  = input_beside_set_rumble_gain;
      input_beside_joypad.set_sensor_state = input_beside_set_sensor_state;
      input_beside_joypad.get_sensor_input = input_beside_get_sensor_input;
      input_beside_joypad.name             = input_beside_name;
      input_beside_joypad.ident            = real->ident;
      input_beside_joypad.survives_video   = real->survives_video;
      input_beside_joypad.get_bt_host      = input_beside_get_bt_host;
      input_beside_joypad.set_bt_host      = input_beside_set_bt_host;
      input_beside_joypad.set_player       = input_beside_set_player;
      input_beside_joypad.view             = input_beside_view;
      input_beside_joypad.get_touchpad     = real->get_touchpad
         ? input_beside_get_touchpad : NULL;
      input_beside.real                    = real;
      st->primary_joypad                   = &input_beside_joypad;
   }
   else if (!want && input_beside.real
         && st->primary_joypad == &input_beside_joypad)
   {
      st->primary_joypad = input_beside.real;
      input_beside.real  = NULL;
   }
}

/* Started with the first poll a joypad driver other than "hid" is up
 * for; polled ahead of it every frame. */
static void input_beside_poll(input_driver_state_t *st)
{
   if (!input_beside.tried)
   {
      const hid_driver_t *drv = input_beside_source();
      if (!st->primary_joypad)
         return;
      /* once per joypad driver: none here, or the driver is HID's own */
      input_beside.tried = true;
      if (drv && !string_is_equal(st->primary_joypad->ident, "hid"))
      {
         input_beside.starting = true;
         if ((input_beside.data = drv->init()))
            input_beside.drv = drv;
         input_beside.starting = false;
      }
   }
   if (input_beside.drv)
   {
      input_beside.drv->poll(input_beside.data);
      input_beside_route(st);
   }
}

/* With the joypad driver: the source's pads leave, and it is looked
 * for again when the next driver is up. */
static void input_beside_stop(void)
{
   if (input_beside.drv)
      input_beside.drv->free(input_beside.data);
   input_beside.drv   = NULL;
   input_beside.data  = NULL;
   input_beside.tried = false;
}

static bool input_beside_owns(const void *hid_data)
{
   return hid_data
      && (input_beside.starting || hid_data == input_beside.data);
}

bool input_driver_hid_beside(const void *hid_data)
{
   return input_beside_owns(hid_data);
}

int input_driver_hid_claim(const void *hid_data, unsigned slot,
      const char *name, uint16_t vid, uint16_t pid)
{
   int number;
   input_beside_pad_t *pad;

   if (!input_beside_owns(hid_data))
      return (int)slot;
   if (slot >= INPUT_POOL_SLOTS)
      return -1;
   if ((number = input_device_pool_claim(input_driver_device_pool(),
               INPUT_BESIDE_SOURCE, slot)) < 0)
      return -1;
   /* its lights are told by the number it now has */
   input_player_lights_told = false;
   pad         = &input_beside.pads[slot];
   strlcpy(pad->name, name ? name : "", sizeof(pad->name));
   pad->vid    = vid;
   pad->pid    = pid;
   pad->number = (int8_t)number;
   return number;
}

int input_driver_hid_number(const void *hid_data, unsigned slot)
{
   if (!input_beside_owns(hid_data))
      return (int)slot;
   if (slot >= INPUT_POOL_SLOTS)
      return -1;
   return input_device_pool.index[INPUT_BESIDE_SOURCE][slot];
}

void input_driver_hid_release(const void *hid_data, unsigned slot)
{
   if (!input_beside_owns(hid_data) || slot >= INPUT_POOL_SLOTS)
      return;
   input_device_pool_release(input_driver_device_pool(),
         INPUT_BESIDE_SOURCE, slot);
   input_beside.pads[slot].number = -1;
}

/* The joypad driver's pad took @slot's number: it is given another and
 * announced there, or, with none free, it is let go. */
static void input_beside_move(unsigned slot)
{
   int number;
   input_beside_pad_t *pad = &input_beside.pads[slot];

   if (!input_beside.drv || slot >= INPUT_POOL_SLOTS || pad->number < 0)
      return;
   number = input_device_pool_claim(input_driver_device_pool(),
         INPUT_BESIDE_SOURCE, slot);
   pad->number = (int8_t)number;
   if (number < 0)
   {
      RARCH_WARN("[Input] \"%s\" has no device number left.\n", pad->name);
      return;
   }
   RARCH_LOG("[Input] \"%s\" moves to device %d.\n", pad->name, number + 1);
   input_autoconfigure_connect(pad->name, NULL, NULL, "hid",
         (unsigned)number, pad->vid, pad->pid);
}
#endif

const struct input_registry *input_driver_get_registry(void)
{
   return &input_registry;
}

static void input_plays_as_hold(void);
static void input_plays_as_let_go(unsigned slot);

/* Ports put back after a driver restart are a runtime matter. The
 * setting they are written to, input_joypad_index, is also what the
 * config file saves, and a saved exchange would outlive the session
 * that needed it: the next start enumerates afresh and the players
 * would come up exchanged. So what the user configured is kept beside
 * the setting, and the config file is given that.
 *
 * input_ports_runtime is the setting as the last restore left it. If
 * the setting no longer matches, something else has written it since -
 * the menu, a reserved device - and what it holds is the user's again;
 * but a reserved device placed over runtime moves is runtime too. */
static unsigned input_ports_configured[MAX_USERS];
static unsigned input_ports_runtime[MAX_USERS];
static bool     input_ports_runtime_active;

/* A driver reports its controllers again as it starts, or within a
 * moment of it. One that turns up long afterwards was plugged in or
 * woken by somebody, and moving players around then - perhaps an hour
 * into a game - is not putting things back, it is a surprise. */
#define INPUT_REGISTRY_RESTART_USEC 10000000
static retro_time_t input_registry_restart_time;

unsigned input_config_get_saved_joypad_index(unsigned port)
{
   settings_t *settings = config_get_ptr();

   if (port >= MAX_USERS)
      return 0;
   if (     input_ports_runtime_active
         && !memcmp(settings->uints.input_joypad_index,
               input_ports_runtime, sizeof(input_ports_runtime)))
      return input_ports_configured[port];
   return settings->uints.input_joypad_index[port];
}

void input_driver_registry_restart(void)
{
   unsigned i;
   uint8_t port_of_slot[MAX_USERS];
   settings_t *settings = config_get_ptr();

   /* the joypad driver reports its pads afresh */
   input_driver_device_pool()->driver = 0;
   input_player_lights_tick           = 0;
   input_player_lights_told           = false;
   /* pads can come back in other slots with no disconnect between:
    * each takes its entry afresh, not by the slot it had, but for one
    * known by where it is plugged in */
   input_plays_as_hold();
   for (i = 0; i < MAX_INPUT_DEVICES; i++)
      input_plays_as_let_go(i);
   /* runtime moves the setting no longer holds are over: the next
    * video restart need not start the driver again for them */
   if (     input_ports_runtime_active
         && memcmp(settings->uints.input_joypad_index,
               input_ports_runtime, sizeof(input_ports_runtime)))
      input_ports_runtime_active = false;

   /* the lowest port on a pad: the ports sharing it follow that one */
   memset(port_of_slot, INPUT_REGISTRY_NO_PORT, sizeof(port_of_slot));
   for (i = MAX_USERS; i-- > 0; )
      if (settings->uints.input_joypad_index[i] < MAX_USERS)
         port_of_slot[settings->uints.input_joypad_index[i]] = (uint8_t)i;

   input_registry_restart(&input_registry, port_of_slot, MAX_USERS);
   input_registry_restart_time = cpu_features_get_time_usec();
#ifdef HAVE_OPENXR
   /* no joypad driver reports the headset's controllers */
   input_openxr_reannounce();
#endif
}

/* Every controller the driver had before it restarted is back. */
static void input_driver_registry_restore_ports(void)
{
   unsigned i;
   unsigned moved;
   uint8_t leader[MAX_USERS];
   settings_t *settings = config_get_ptr();

   /* A reserved device is the user's own word on who goes where, and
    * it is applied on every connect. Leave ports to it. */
   for (i = 0; i < MAX_USERS; i++)
   {
      if (settings->uints.input_device_reservation_type[i]
            != INPUT_DEVICE_RESERVATION_NONE)
      {
         input_registry_restart_cancel(&input_registry);
         return;
      }
   }
   /* and so are the controllers' own players */
   if (input_config_plays_as_any_player())
   {
      input_registry_restart_cancel(&input_registry);
      return;
   }

   input_config_sanitize_joypad_indices();

   if (     !input_ports_runtime_active
         || memcmp(settings->uints.input_joypad_index,
               input_ports_runtime, sizeof(input_ports_runtime)))
      memcpy(input_ports_configured, settings->uints.input_joypad_index,
            sizeof(input_ports_configured));

   /* The exchanges move one port per pad. A port sharing a lower
    * port's pad is set aside on an index no pad has, then follows. */
   if (input_config_shared_ports(leader))
      for (i = 0; i < MAX_USERS; i++)
         if (leader[i] != i)
            settings->uints.input_joypad_index[i] = MAX_INPUT_DEVICES;

   moved = input_registry_restore_ports(&input_registry,
         settings->uints.input_joypad_index, MAX_USERS);
   input_config_follow_shared_ports(leader);
   /* a port the restart owed to a pad it no longer leads */
   input_config_sanitize_joypad_indices();

   memcpy(input_ports_runtime, settings->uints.input_joypad_index,
         sizeof(input_ports_runtime));
   input_ports_runtime_active = memcmp(input_ports_runtime,
         input_ports_configured, sizeof(input_ports_runtime)) != 0;

   if (moved)
      RARCH_LOG("[Input] The joypad driver restarted and reported its"
            " controllers in other slots: each is back on the port it"
            " had.\n");
}

/* For the headset's controllers, moved on by a pad that took their
 * slot, and for Plays As: a runtime matter, as a restart's is. */
void input_driver_exchange_ports(unsigned a, unsigned b)
{
   unsigned i;
   settings_t *settings = config_get_ptr();
   unsigned *index      = settings->uints.input_joypad_index;

   if (a >= MAX_USERS || b >= MAX_USERS || a == b)
      return;
   if (     !input_ports_runtime_active
         || memcmp(index, input_ports_runtime, sizeof(input_ports_runtime)))
      memcpy(input_ports_configured, index, sizeof(input_ports_configured));
   for (i = 0; i < MAX_USERS; i++)
   {
      if (index[i] == a)
         index[i] = b;
      else if (index[i] == b)
         index[i] = a;
   }
   memcpy(input_ports_runtime, index, sizeof(input_ports_runtime));
   input_ports_runtime_active = memcmp(input_ports_runtime,
         input_ports_configured, sizeof(input_ports_runtime)) != 0;
   input_driver_deadzones_refresh();
}

bool input_driver_ports_runtime(void)
{
   return input_ports_runtime_active
      && !memcmp(config_get_ptr()->uints.input_joypad_index,
            input_ports_runtime, sizeof(input_ports_runtime));
}

void input_driver_ports_runtime_moved(void)
{
   memcpy(input_ports_runtime, config_get_ptr()->uints.input_joypad_index,
         sizeof(input_ports_runtime));
   input_ports_runtime_active = memcmp(input_ports_runtime,
         input_ports_configured, sizeof(input_ports_runtime)) != 0;
}

void input_driver_ports_user_set(unsigned port)
{
   unsigned i;
   const unsigned *index = config_get_ptr()->uints.input_joypad_index;

   if (port >= MAX_USERS || !input_ports_runtime_active)
      return;
   /* a reload read over the moves: placing the controllers again is
    * still owed */
   for (i = 0; i < MAX_USERS; i++)
      if (i != port && index[i] != input_ports_runtime[i])
         return;
   input_ports_configured[port] = index[port];
   input_driver_ports_runtime_moved();
}

void input_driver_registry_connect(unsigned slot, const char *provider,
      const char *name, const char *phys, uint16_t vid, uint16_t pid)
{
   bool returned                    = false;
   input_device_handle_t handle;
   const input_device_record_t *rec;

   if (     input_registry.restarting
         && cpu_features_get_time_usec() - input_registry_restart_time
               > INPUT_REGISTRY_RESTART_USEC)
      input_registry_restart_cancel(&input_registry);

   /* the joypad driver's own pads keep their slot as their number */
   if (     input_driver_st.primary_joypad
         && string_is_equal(provider, input_driver_st.primary_joypad->ident))
   {
      unsigned source, beside_slot;
      if (input_device_pool_driver_connect(input_driver_device_pool(),
               slot, &source, &beside_slot))
      {
#ifdef HAVE_HID
         if (source == INPUT_BESIDE_SOURCE)
            input_beside_move(beside_slot);
#endif
      }
   }

   handle = input_registry_connect(
         &input_registry, provider, slot, name, phys, vid, pid, &returned);
   rec    = input_registry_get(&input_registry, handle);

   input_snapshot_forget_pad(slot);
#ifdef HAVE_OPENXR
   input_openxr_slot_connected(slot, provider);
#endif

   if (rec)
      RARCH_LOG("[Input] Device %u, \"%s\" (%04x:%04x, %s): %s slot %u.\n",
            (unsigned)rec->id, rec->name, rec->vid, rec->pid, rec->provider,
            returned ? "back, in" : "new, in", slot);

   if (input_registry_restart_complete(&input_registry))
      input_driver_registry_restore_ports();
}

void input_driver_registry_disconnect(unsigned slot)
{
   const input_device_record_t *rec = input_registry_at_slot(
         &input_registry, slot);

   if (     rec && input_driver_st.primary_joypad
         && string_is_equal(rec->provider, input_driver_st.primary_joypad->ident))
      input_device_pool_driver_disconnect(input_driver_device_pool(), slot);

   if (rec)
      RARCH_LOG("[Input] Device %u, \"%s\": left slot %u.\n",
            (unsigned)rec->id, rec->name, slot);
   input_registry_disconnect(&input_registry, slot);
}

/* A core's rumble calls, held until the frame has run (see
 * input_output_store.h). One slot per port and motor. */
#define INPUT_RUMBLE_SLOT(port, effect) ((port) * 2 + (unsigned)(effect))

static output_store_t     input_rumble_store;
/* What the driver answered the last time a slot was written: 0 not
 * written yet, 1 false, 2 true. */
static retro_atomic_int_t input_rumble_answer[MAX_USERS * 2];

static void input_rumble_write(unsigned slot, int value, void *userdata)
{
   settings_t *settings = (settings_t*)userdata;
   const unsigned *user = settings->uints.input_remap_port_map[slot / 2];
   uint32_t written     = 0;
   bool ok              = false;

   /* every pad the core port is fed by, once: users can share a pad */
   for (; *user < MAX_USERS; user++)
   {
      unsigned pad = settings->uints.input_joypad_index[*user];
      if (pad < 32)
      {
         if (written & (1u << pad))
            continue;
         written |= 1u << pad;
      }
      ok = input_driver_set_rumble(*user, pad,
            (enum retro_rumble_effect)(slot & 1), (uint16_t)value) || ok;
   }

   retro_atomic_store_release_int(&input_rumble_answer[slot], ok ? 2 : 1);
}

/**
 * Sets the rumble state. Used by RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE.
 *
 * The strength is stored, not written: a core calls this from inside
 * retro_run(), often every frame and sometimes several times in one,
 * and each call used to be a driver write on the core's own stack.
 * input_driver_flush_rumble() writes the frame's last value once the
 * core has run.
 *
 * @param port      Core port.
 * @param effect    Rumble effect.
 * @param strength  Strength of rumble effect.
 *
 * @return what the driver answered the last time this motor was
 * written; before the first write, whether a driver could take it.
 **/
static bool input_set_rumble_state_inst(unsigned inst_slot,
      unsigned port, enum retro_rumble_effect effect, uint16_t strength)
{
   const input_device_driver_t *primary_joypad;
   settings_t *settings     = config_get_ptr();
   uint16_t scaled_strength = strength;
   unsigned slot;
   int answer;

   CORE_INSTANCE_PROBE("rumble", NULL, inst_slot);

   /* Both come from the core. */
   if (     port >= MAX_USERS
         || (     effect != RETRO_RUMBLE_STRONG
               && effect != RETRO_RUMBLE_WEAK))
      return false;

   primary_joypad = input_driver_st.primary_joypad;

   /* If gain setting is not supported, do software gain control */
   if (primary_joypad)
   {
      if (!primary_joypad->set_rumble_gain)
      {
         unsigned rumble_gain = settings->uints.input_rumble_gain;
         scaled_strength      = (rumble_gain * strength) / 100.0;
      }
   }

   slot = INPUT_RUMBLE_SLOT(port, effect);
   output_store_post(&input_rumble_store, slot, scaled_strength);

   answer = retro_atomic_load_acquire_int(&input_rumble_answer[slot]);
   if (answer)
      return answer == 2;
#ifdef HAVE_OPENXR
   if (input_openxr_can_rumble())
      return true;
#endif
   return primary_joypad && primary_joypad->set_rumble;
}

bool input_set_rumble_state(unsigned port,
      enum retro_rumble_effect effect, uint16_t strength)
{
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (!runloop_console_port(0, &port))
      return false;
#endif
   return input_set_rumble_state_inst(CORE_INSTANCE_MAIN_SLOT, port, effect,
         strength);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static bool input_set_rumble_state_shadow(unsigned port,
      enum retro_rumble_effect effect, uint16_t strength)
{
   return input_set_rumble_state_inst(CORE_INSTANCE_SHADOW_SLOT, port,
         effect, strength);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define INPUT_SET_RUMBLE_STATE_CONSOLE(k) \
static bool input_set_rumble_state_console##k(unsigned port, \
      enum retro_rumble_effect effect, uint16_t strength) \
{ \
   if (!runloop_console_port(k, &port)) \
      return false; \
   return input_set_rumble_state_inst(CORE_INSTANCE_CONSOLE_SLOT(k), port, \
         effect, strength); \
}
CORE_INSTANCE_FOR_CONSOLES(INPUT_SET_RUMBLE_STATE_CONSOLE)
#endif

const retro_set_rumble_state_t input_set_rumble_state_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(input_set_rumble_state,
         input_set_rumble_state_shadow);

/* Write what the core's rumble calls left this frame: one driver call
 * for each motor it set, with the last strength. Main thread, with the
 * core off the stack. */
void input_driver_flush_rumble(void)
{
   if (output_store_pending(&input_rumble_store))
      output_store_take(&input_rumble_store, input_rumble_write,
            config_get_ptr());
}

/* Stop every motor now, and forget what was waiting to be written.
 * Used by CMD_EVENT_RUMBLE_STOP. */
void input_driver_stop_rumble(void)
{
   unsigned i;
   settings_t *settings = config_get_ptr();

   output_store_drop(&input_rumble_store);

   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned joy_idx = settings->uints.input_joypad_index[i];
      input_driver_set_rumble(i, joy_idx, RETRO_RUMBLE_STRONG, 0);
      input_driver_set_rumble(i, joy_idx, RETRO_RUMBLE_WEAK, 0);
   }
}

/* The joypad driver is going away: nothing stored is for the next
 * one, and its answers are not the next one's either. */
static void input_rumble_forget(void)
{
   unsigned i;

   output_store_drop(&input_rumble_store);
   for (i = 0; i < MAX_USERS * 2; i++)
      retro_atomic_store_release_int(&input_rumble_answer[i], 0);
}

/**
 * Sets the rumble gain. Used by MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN.
 *
 * @param gain  Rumble gain, 0-100 [%]
 *
 * @return true if the rumble gain has been successfully set
 **/
bool input_set_rumble_gain(unsigned gain)
{
   return (input_driver_set_rumble_gain(
            gain, config_get_ptr()->uints.input_max_users));
}

/* What each port reads is worked out again: after the list of
 * keyboards was made, and after a port's setting was changed. */
static void input_keyboard_pins_resolve(void)
{
   unsigned port;
   input_driver_state_t *input_st = &input_driver_st;
   settings_t *settings           = config_get_ptr();
   unsigned listed                = input_st->keyboard_identities;

   if (!settings)
      return;

   /* A number from before pins - or one typed into the configuration
    * - is taken at its word, and the port pinned to what it names. */
   for (port = 0; port < MAX_USERS; port++)
   {
      unsigned idx = settings->uints.input_keyboard_index[port];
      if (     !settings->arrays.input_keyboard_device[port][0]
            && idx >= 1 && idx <= listed
            && input_st->keyboard_identity[idx - 1][0])
         strlcpy(settings->arrays.input_keyboard_device[port],
               input_st->keyboard_identity[idx - 1],
               sizeof(settings->arrays.input_keyboard_device[port]));
   }

   input_pins_resolve(input_st->keyboard_choice,
         (const char (*)[INPUT_PIN_LEN])settings->arrays.input_keyboard_device,
         settings->uints.input_keyboard_index, MAX_USERS,
         (const char (*)[INPUT_PIN_LEN])input_st->keyboard_identity, listed);

   input_st->keyboard_absent = 0;
   for (port = 0; port < MAX_USERS; port++)
   {
      int8_t choice = input_st->keyboard_choice[port];
      if (choice >= 1)
      {
         /* the number shown follows the keyboard */
         if (settings->uints.input_keyboard_index[port] != (unsigned)choice)
         {
            RARCH_LOG("[Input] Port %u's keyboard \"%s\" is keyboard %d now.\n",
                  port + 1, settings->arrays.input_keyboard_device[port], choice);
            settings->uints.input_keyboard_index[port] = (unsigned)choice;
         }
      }
      else if (settings->arrays.input_keyboard_device[port][0])
      {
         if (!(input_st->keyboard_absent & (1 << port)))
            RARCH_LOG("[Input] Port %u's keyboard \"%s\" is not there: the port"
                  " reads %s.\n", port + 1,
                  settings->arrays.input_keyboard_device[port],
                  choice == INPUT_PIN_NONE
                  ? "no keyboard, as another port has its own"
                  : "every keyboard");
         input_st->keyboard_absent |= (uint16_t)(1 << port);
      }
   }
}

void input_keyboard_pins_set_devices(const char (*base)[64], unsigned n)
{
   input_driver_state_t *input_st = &input_driver_st;

   if (n > MAX_INPUT_DEVICES)
      n = MAX_INPUT_DEVICES;
   if (n)
      input_pins_identities(input_st->keyboard_identity, base, n);
   input_st->keyboard_identities = n;
   input_st->keyboard_absent     = 0;
   input_keyboard_pins_resolve();
}

int input_keyboard_port_choice(unsigned port)
{
   return (port < MAX_USERS) ? input_driver_st.keyboard_choice[port] : 0;
}

bool input_keyboard_pin_absent(unsigned port)
{
   return port < MAX_USERS
      && (input_driver_st.keyboard_absent & (1 << port));
}

void input_keyboard_pin_from_index(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   settings_t *settings           = config_get_ptr();
   unsigned idx;

   if (!settings || port >= MAX_USERS)
      return;
   idx = settings->uints.input_keyboard_index[port];
   /* every keyboard: no pin. A listed one: that one. A number past the
    * list, with nothing to name: no pin either, and the number stays
    * as the setting it always was. */
   settings->arrays.input_keyboard_device[port][0] = '\0';
   if (idx >= 1 && idx <= input_st->keyboard_identities)
      strlcpy(settings->arrays.input_keyboard_device[port],
            input_st->keyboard_identity[idx - 1],
            sizeof(settings->arrays.input_keyboard_device[port]));
   input_st->keyboard_absent &= (uint16_t)~(1 << port);
   input_keyboard_pins_resolve();
}

/* Which mouse each pinned port reads is worked out again: after the
 * list of mice was made, and after a port's setting was changed. */
static void input_mouse_pins_resolve(void)
{
   unsigned port;
   input_driver_state_t *input_st = &input_driver_st;
   int16_t *choice                = input_st->mouse_choice;
   settings_t *settings           = config_get_ptr();
   uint16_t was_absent            = input_st->mouse_absent;

   if (!settings)
      return;

   input_pins_resolve_mice(choice,
         (const char (*)[INPUT_PIN_LEN])settings->arrays.input_mouse_device,
         settings->uints.input_mouse_index, MAX_USERS,
         (const char (*)[INPUT_PIN_LEN])input_st->mouse_identity,
         input_st->mouse_identities);

   input_st->mouse_pinned = 0;
   input_st->mouse_absent = 0;
   for (port = 0; port < MAX_USERS; port++)
   {
      const char *pin = settings->arrays.input_mouse_device[port];
      unsigned k = (unsigned)choice[port];

      if (!pin[0])
         continue;
      input_st->mouse_pinned |= (uint16_t)(1 << port);

      /* A missing pin can resolve to its numeric fallback. */
      if (     k < input_st->mouse_identities
            && string_is_equal(input_st->mouse_identity[k], pin))
      {
         /* the number shown follows the mouse */
         if (settings->uints.input_mouse_index[port] != k)
         {
            RARCH_LOG("[Input] Port %u's mouse \"%s\" is mouse %u now.\n",
                  port + 1, pin, k + 1);
            settings->uints.input_mouse_index[port] = k;
         }
      }
      else
      {
         if (!(was_absent & (1 << port)))
            RARCH_LOG("[Input] Port %u's mouse \"%s\" is not there: the port"
                  " reads %s.\n", port + 1, pin,
                  choice[port] == INPUT_PIN_NO_MOUSE
                  ? "no mouse, as another port has its own"
                  : "the mouse its Mouse Index names");
         input_st->mouse_absent |= (uint16_t)(1 << port);
      }
   }
}

void input_mouse_pins_set_devices(const char (*base)[64], unsigned n)
{
   input_driver_state_t *input_st = &input_driver_st;

   if (n > MAX_INPUT_DEVICES)
      n = MAX_INPUT_DEVICES;
   if (n)
      input_pins_identities(input_st->mouse_identity, base, n);
   input_st->mouse_identities = n;
   input_st->mouse_absent     = 0;
   input_mouse_pins_resolve();
}

unsigned input_mouse_port_index(unsigned port)
{
   const input_driver_state_t *input_st = &input_driver_st;
   if (port >= MAX_USERS)
      return MAX_INPUT_DEVICES;
   /* a port with no pin reads by its setting, as it always did - and
    * so does every port under a driver that does not say what its
    * mice are */
   if (!(input_st->mouse_pinned & (1 << port)))
      return config_get_ptr()->uints.input_mouse_index[port];
   if (input_st->mouse_choice[port] < 0)
      return MAX_INPUT_DEVICES;
   return (unsigned)input_st->mouse_choice[port];
}

bool input_mouse_pin_absent(unsigned port)
{
   return port < MAX_USERS
      && (input_driver_st.mouse_absent & (1 << port));
}

void input_mouse_pin_from_index(unsigned port, bool pin)
{
   input_driver_state_t *input_st = &input_driver_st;
   settings_t *settings           = config_get_ptr();
   unsigned idx;

   if (!settings || port >= MAX_USERS)
      return;
   idx = settings->uints.input_mouse_index[port];
   settings->arrays.input_mouse_device[port][0] = '\0';
   if (     pin
         && idx < input_st->mouse_identities
         && input_st->mouse_identity[idx][0])
      strlcpy(settings->arrays.input_mouse_device[port],
            input_st->mouse_identity[idx],
            sizeof(settings->arrays.input_mouse_device[port]));
   input_st->mouse_absent &= (uint16_t)~(1 << port);
   input_mouse_pins_resolve();
}

const char *input_driver_get_ident(void)
{
   const input_driver_t *input = input_driver_st.current_driver;
   return (input && input->ident) ? input->ident : "";
}

/* Whether the input driver can make the device vibrate on a key
 * press. */
bool input_driver_has_keypress_vibrate(void)
{
   const input_driver_t *input = input_driver_st.current_driver;
   return input && input->keypress_vibrate;
}

void input_driver_keypress_vibrate(void)
{
   const input_driver_t *input = input_driver_st.current_driver;
   if (input && input->keypress_vibrate && config_get_ptr()->bools.vibrate_on_keypress)
      input->keypress_vibrate();
}

uint64_t input_driver_get_capabilities(void)
{
   const input_driver_t *input       = input_driver_st.current_driver;
   const input_device_driver_t *pad  = input_driver_st.primary_joypad;
   uint64_t caps                     = 0;
   if (!input || !input->get_capabilities)
      return 0;
   caps = input->get_capabilities(input_driver_st.current_data);
   if (pad && (pad->view || pad->get_touchpad))
      caps |= (1 << RETRO_DEVICE_TOUCHPAD);
   return caps;
}

static uint32_t input_plays_as_mix(uint32_t h);

/* The settings read when a controller is reported and given a port:
 * whether controllers are configured at all, where their profiles
 * are, how many ports there are, which controller each port is
 * reserved for, and the controllers' own players. A joypad driver
 * reports its controllers when it starts, so a change to any of these
 * is applied by starting it again. One number for the lot, to tell a
 * change by. */
static uint32_t input_driver_detect_settings(const settings_t *settings)
{
   unsigned i;
   const char *p;
   uint32_t h = 2166136261u;
#define DETECT_MIX(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
   DETECT_MIX(settings->bools.input_autodetect_enable ? 1 : 0);
   DETECT_MIX(settings->uints.input_max_users);
   for (p = settings->paths.directory_autoconfig; *p; p++)
      DETECT_MIX((unsigned char)*p);
   for (i = 0; i < MAX_USERS; i++)
   {
      DETECT_MIX(settings->uints.input_device_reservation_type[i]);
      for (p = settings->arrays.input_reserved_devices[i]; *p; p++)
         DETECT_MIX((unsigned char)*p);
      DETECT_MIX(0xff);
   }
#undef DETECT_MIX
   return input_plays_as_mix(h);
}

void input_driver_init_joypads(void)
{
   settings_t                   *settings    = config_get_ptr();
   if (!input_driver_st.primary_joypad)
   {
      /* the driver reports its controllers afresh from here */
      input_driver_registry_restart();
      input_driver_st.kept_not_next = false;
      strlcpy(input_driver_st.joypad_setting_at_init,
            settings->arrays.input_joypad_driver,
            sizeof(input_driver_st.joypad_setting_at_init));
      input_driver_st.detect_settings_at_init =
            input_driver_detect_settings(settings);
      input_driver_st.primary_joypad        = input_joypad_init_driver(
         settings->arrays.input_joypad_driver,
         input_driver_st.current_data);
   }
}

bool input_key_pressed(int key, bool keyboard_pressed)
{
   /* If a keyboard key is pressed then immediately return
    * true, otherwise call button_is_pressed to determine
    * if the input comes from another input device */
   if (!((key < RARCH_BIND_LIST_END) && keyboard_pressed))
   {
      const input_device_driver_t
         *joypad                     = (const input_device_driver_t*)
         INPUT_JOYPAD_FOR_READ(&input_driver_st,
               input_driver_st.primary_joypad);
      const uint64_t bind_joykey     = input_config_binds[0][key].joykey;
      const uint64_t bind_joyaxis    = input_config_binds[0][key].joyaxis;
      const uint64_t autobind_joykey = input_autoconf_binds[0][key].joykey;
      const uint64_t autobind_joyaxis= input_autoconf_binds[0][key].joyaxis;
      uint16_t port                  = 0;
      float axis_threshold           = config_get_ptr()->floats.input_player_axis_threshold[0];
      const uint64_t joykey          = (bind_joykey != NO_BTN)
         ? bind_joykey  : autobind_joykey;
      const uint64_t joyaxis         = (bind_joyaxis != AXIS_NONE)
         ? bind_joyaxis : autobind_joyaxis;

      if ((uint16_t)joykey != NO_BTN && joypad->button(
               port, (uint16_t)joykey))
         return true;
      if (joyaxis != AXIS_NONE &&
            ((float)abs(joypad->axis(port, (uint32_t)joyaxis))
             * INV_0x8000) > axis_threshold)
         return true;
      return false;
   }
   return true;
}

/* What the video driver needs of the input driver, as calls into here.
 * gfx/ used to take input_state_get_ptr() and work on the fields
 * itself: free the driver and the joypads from its own teardown, hand
 * out the addresses of current_driver and current_data, read and set
 * flags. It still starts the input driver - a video driver's init is
 * handed the two slots below and may fill them - but through these. */

retro_time_t input_driver_get_poll_time(void)
{
   return input_driver_st.poll_time_us;
}

uint32_t input_driver_get_flags(void)
{
   return input_driver_st.flags;
}

input_driver_t *input_driver_get_current(void)
{
   return input_driver_st.current_driver;
}

/* The kind of window the video driver being started says it put up
 * (input_driver_video_window()), for video_driver_init_input(). */
static enum input_window_kind input_window_for_video = INPUT_WINDOW_OTHER;
/* and the input state it holds for that window, if it holds any
 * (input_driver_video_window()) */
static void *input_window_data_for_video             = NULL;

/* Before the video driver's init: no window kind said yet, and no
 * input driver current - which every video driver used to arrange by
 * clearing the slots it was handed. Whatever is current now is the
 * driver the setting names (video_driver_init_input() gets it back as
 * tmp); a driver kept across a restart is held apart (kept_driver). */
void input_driver_video_init_begin(void)
{
   input_window_for_video        = INPUT_WINDOW_OTHER;
   input_window_data_for_video   = NULL;
   input_driver_st.current_driver = NULL;
   input_driver_st.current_data   = NULL;
}

void input_driver_video_window(enum input_window_kind window,
      void *window_data)
{
   input_window_for_video      = window;
   input_window_data_for_video = window_data;
}

#ifdef HAVE_SDL3
bool input_driver_is_sdl3(void)
{
   return input_driver_st.current_driver == &input_sdl3;
}
#endif


/* Leaving the input driver running across a video driver restart
 * ---------------------------------------------------------------
 * The input driver has always been freed by the video driver's
 * teardown and started again by its start-up, joypad drivers and all:
 * a content load, a fullscreen toggle that restarts, a video setting
 * changed, and every controller is found, named and configured again.
 * It was that way because the video driver made the input driver and
 * some input drivers held the video driver's window or lived on its
 * thread.
 *
 * A driver that holds nothing of the video driver's can say so
 * (input_driver_t::survives_video), and is then left alone when the
 * video driver is only being restarted:
 *
 *   driver_uninit()            asks here, before the video driver is
 *                              freed, whether to keep it
 *   input_driver_free_with_video()
 *                              frees nothing if it was kept
 *   the video driver's init    gets the kept driver back wherever it
 *                              would have started one
 *                              (input_driver_take_kept(), from the
 *                              functions in input_driver_choice.c and
 *                              from video_driver_init_input())
 *   drivers_init()             frees it after all if nothing took it
 *                              back (input_driver_drop_kept())
 *
 * A restart here is any teardown the video driver comes straight back
 * from: a reinit, and content loaded or closed
 * (DRIVER_LIFETIME_SESSION_SWITCH).
 *
 * It is not kept when the drivers are being shut down rather than
 * restarted; when the input or the joypad driver setting, or a
 * setting that decides which port a controller gets, has changed
 * since it started, since a restart is how such a change is applied;
 * when a config reload has undone the ports' runtime moves;
 * when its data is the video driver's own; once, after the
 * controllers' configuration has been reset while running
 * (input_driver_restart_with_next_video_restart()); or with
 * RETROARCH_INPUT_KEEP=0 in the environment.
 *
 * What the restart did for the driver besides: the mouse grab is let
 * go here, because it is the old window's, and taken again by the
 * video driver's start-up as it always is. */
void input_driver_keep_for_video_restart(bool restart,
      const void *video_data)
{
   input_driver_state_t *input_st = &input_driver_st;
   settings_t *settings           = config_get_ptr();
   input_driver_t *drv            = input_st->current_driver;
   void *data                     = input_st->current_data;

   input_st->kept_driver          = NULL;
   input_st->kept_data            = NULL;

   if (     !restart
         || !drv
         || !data
         || data == video_data
         || !drv->survives_video
         || !input_st->primary_joypad)
      return;
   if (input_st->kept_not_next)
      return;
   /* RETROARCH_INPUT_KEEP=0 in the environment: every restart
    * restarts the input driver, as it used to, should something need
    * telling apart from this. */
   {
      const char *env = getenv("RETROARCH_INPUT_KEEP");
      if (env && env[0] == '0')
         return;
   }
   if (     !string_is_equal(settings->arrays.input_driver, drv->ident)
         || !string_is_equal(settings->arrays.input_joypad_driver,
               input_st->joypad_setting_at_init))
      return;
   /* The settings that decide a controller's port are not what they
    * were when the controllers were given theirs - a config override
    * came or went with the content, or they were changed in the menu:
    * the joypad driver starts again and reports them afresh. */
   if (     input_driver_detect_settings(settings)
         != input_st->detect_settings_at_init)
   {
      RARCH_DBG("[Input] The settings that give controllers their ports"
            " have changed: the input driver restarts with the video"
            " driver.\n");
      return;
   }
   /* A config reload read the configured ports over runtime moves
    * (Plays As, the headset's, a restart's): only placing the
    * controllers again puts them back. */
   if (     input_ports_runtime_active
         && memcmp(settings->uints.input_joypad_index,
               input_ports_runtime, sizeof(input_ports_runtime)))
      return;
   if (     !drv->survives_video(data)
         || !input_st->primary_joypad->survives_video
         || !input_st->primary_joypad->survives_video())
      return;

   if (     (input_st->flags & INP_FLAG_GRAB_MOUSE_STATE)
         && drv->grab_mouse)
      drv->grab_mouse(data, false);

   input_st->kept_driver          = drv;
   input_st->kept_data            = data;
}

/* The controllers are configured when the joypad driver reports them,
 * which it does when it starts. Whatever throws that configuration
 * away while the drivers run - the menu's reset of the configuration
 * to its defaults - used to have it back at the next restart of the
 * drivers. So that it still does, the next restart is not one the
 * input driver is kept across. */
void input_driver_restart_with_next_video_restart(void)
{
   input_driver_st.kept_not_next = true;
}

/* The kept driver, for whoever would otherwise start one. False if
 * none was kept. */
bool input_driver_take_kept(input_driver_t **input, void **input_data)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!input_st->kept_driver)
      return false;
   *input                         = input_st->kept_driver;
   *input_data                    = input_st->kept_data;
   input_st->kept_driver          = NULL;
   input_st->kept_data            = NULL;
   return true;
}

/* Nothing took the kept driver back: it and the joypad drivers go, as
 * they would have with the video driver. */
static void input_keys_let_go(void);

void input_driver_drop_kept(void)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_driver_t *drv            = input_st->kept_driver;
   void *data                     = input_st->kept_data;

   if (!drv)
      return;
   input_st->kept_driver          = NULL;
   input_st->kept_data            = NULL;

   if (drv->free)
      drv->free(data);
   if (input_st->primary_joypad)
   {
      const input_device_driver_t *tmp   = input_st->primary_joypad;
      input_st->primary_joypad           = NULL;
      tmp->destroy();
#ifdef HAVE_HID
      input_beside_stop();
#endif
   }
   if (input_st->current_data == data)
      input_st->current_data = NULL;
   input_keys_let_go();
}

/* The video driver is going away. Unless the input driver's data is
 * the video driver's own (@video_data), or the driver is being kept
 * across a restart, the input driver and the joypad drivers go with
 * it. */
void input_driver_free_with_video(const void *video_data)
{
   input_driver_state_t *input_st = &input_driver_st;

   /* the video driver frees it with its own */
   if (input_st->current_data == video_data)
   {
      input_keys_let_go();
      return;
   }

   /* The driver goes, or is kept across the restart: whoever had the
    * keyboard has it no longer, as it always was here. Game Focus takes
    * it again when it is reapplied. */
   if (input_st->kept_driver)
   {
      input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_ALL);
      return;
   }

   /* the driver's contacts go with it */
   input_touch_contact_count = 0;
   if (input_st->current_driver)
      if (input_st->current_driver->free)
         input_st->current_driver->free(input_st->current_data);
   if (input_st->primary_joypad)
   {
      const input_device_driver_t *tmp   = input_st->primary_joypad;
      input_st->primary_joypad           = NULL;
      tmp->destroy();
#ifdef HAVE_HID
      input_beside_stop();
#endif
   }
   input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_ALL);
   input_st->current_data = NULL;
   input_keys_let_go();
}

void input_pointer_capture_apply(bool force)
{
   input_driver_state_t *input_st = &input_driver_st;
   bool want_grab = (input_st->capture_reasons
         & ~INPUT_CAPTURE_FULLSCREEN_CURSOR) != 0;
   bool want_hide = input_st->capture_reasons != 0;
   bool grabbed   = (input_st->flags & INP_FLAG_GRAB_MOUSE_STATE) != 0;

   /* a driver that has just started is told what is wanted of it, and
    * is not told to let go of what it never had */
   if (want_grab != grabbed || (force && want_grab))
   {
      if (want_grab && input_driver_grab_mouse())
         input_st->flags |=  INP_FLAG_GRAB_MOUSE_STATE;
      else
      {
         if (!want_grab)
            input_driver_ungrab_mouse();
         input_st->flags &= ~INP_FLAG_GRAB_MOUSE_STATE;
      }
      RARCH_DBG("[Input] %s => %s (reasons 0x%02x)\n",
            msg_hash_to_str(MSG_GRAB_MOUSE_STATE),
            (input_st->flags & INP_FLAG_GRAB_MOUSE_STATE) ? "ON" : "OFF",
            (unsigned)input_st->capture_reasons);
   }
   if (     want_hide != input_st->capture_cursor_hidden
         || (force && want_hide))
   {
      video_driver_show_mouse(!want_hide);
      input_st->capture_cursor_hidden = want_hide;
   }
}

void input_pointer_capture_hold(unsigned reasons)
{
   input_driver_st.capture_reasons |= (uint8_t)reasons;
   input_pointer_capture_apply(false);
}

void input_pointer_capture_release(unsigned reasons)
{
   input_driver_st.capture_reasons &= (uint8_t)~reasons;
   input_pointer_capture_apply(false);
}

void input_pointer_capture_set_fullscreen(bool fullscreen, bool exclusive)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->capture_reasons &= (uint8_t)~(INPUT_CAPTURE_FULLSCREEN
         | INPUT_CAPTURE_FULLSCREEN_CURSOR);
   if (fullscreen)
      input_st->capture_reasons |= INPUT_CAPTURE_FULLSCREEN_CURSOR
         | (exclusive ? INPUT_CAPTURE_FULLSCREEN : 0);
}

bool input_pointer_capture_toggle(void)
{
   input_driver_state_t *input_st = &input_driver_st;
   const input_driver_t *input    = (const input_driver_t*)
      input_st->current_driver;

   if (!input || !input->grab_mouse)
      return false;
   if (input_st->flags & INP_FLAG_GRAB_MOUSE_STATE)
      input_st->capture_reasons  = 0;
   else
      input_st->capture_reasons |= INPUT_CAPTURE_USER;
   input_pointer_capture_apply(false);
   return true;
}

unsigned input_pointer_capture_reasons(void)
{
   return input_driver_st.capture_reasons;
}

bool video_driver_init_input(
      input_driver_t *tmp,
      settings_t *settings,
      bool verbosity_enabled)
{
   enum input_window_kind window = input_window_for_video;
   void              *new_data = NULL;
   input_driver_t    **input   = &input_driver_st.current_driver;

   /* A driver kept across this restart that the video driver's init
    * did not take back itself. If the video driver started one of its
    * own all the same, that is the input driver and the kept one goes;
    * otherwise the kept one is it. */
   if (input_driver_st.kept_driver)
   {
      if (     *input
            && input_driver_st.current_data
            && input_driver_st.current_data != input_driver_st.kept_data)
      {
         input_driver_t *kept = input_driver_st.kept_driver;
         void *kept_data      = input_driver_st.kept_data;
         input_driver_st.kept_driver = NULL;
         input_driver_st.kept_data   = NULL;
         if (kept->free)
            kept->free(kept_data);
      }
      else
      {
         input_driver_take_kept(input,
               (void**)&input_driver_st.current_data);
         return true;
      }
   }

   if (*input)
#if HAVE_TEST_DRIVERS
      /* Test driver not in use, keep selected driver */
      if (strcmp(settings->arrays.input_driver, "test") != 0)
         return true;
      else if (!*settings->paths.test_input_file_general)
      {
         RARCH_LOG("[Input] Test input driver selected, but no input file provided - falling back.\n");
         return true;
      }
      else
         RARCH_LOG("[Video] Graphics driver initialized an input driver, but ignoring it as test input driver is in use.\n");
#else
      return true;
#endif
   else
   {
      /* The video drivers and contexts of the window systems used to
       * start the input driver for their window themselves, each from
       * its own start-up - on the video thread, with threaded video.
       * They say what kind of window it is
       * (input_driver_video_window()) and it is started here, by
       * the frontend, on its own thread. The test driver, when it is
       * the setting and has a file to play, is left to the setting
       * below as it was. */
      if (window != INPUT_WINDOW_OTHER
#if HAVE_TEST_DRIVERS
            && !(   strcmp(settings->arrays.input_driver, "test") == 0
                 && *settings->paths.test_input_file_general)
#endif
         )
      {
         input_driver_t *drv = NULL;
         void *drv_data      = NULL;
         const char *joypad  = settings->arrays.input_joypad_driver;

         switch (window)
         {
#if defined(_WIN32) || defined(_XBOX) || defined(__WINRT__)
            case INPUT_WINDOW_WINDOWS:
               input_driver_init_windows(joypad, &drv, &drv_data);
               break;
#endif
#ifdef HAVE_X11
            case INPUT_WINDOW_X11:
               input_driver_init_x11(joypad, &drv, &drv_data);
               break;
#endif
            case INPUT_WINDOW_KMS:
               /* starts one only when the setting is "x" or "udev";
                * any other is the setting's to name, below */
               input_driver_init_kms(joypad, &drv, &drv_data);
               break;
#ifdef HAVE_WAYLAND
            case INPUT_WINDOW_WAYLAND:
               input_driver_init_wayland(joypad,
                     input_window_data_for_video, &drv, &drv_data);
               break;
#endif
#ifdef HAVE_SDL3
            case INPUT_WINDOW_SDL3:
               input_driver_init_sdl3(joypad, &drv, &drv_data);
               break;
#endif
#if defined(HAVE_SDL) && !defined(HAVE_SDL2) && !defined(HAVE_SDL3)
            case INPUT_WINDOW_SDL1:
               input_driver_init_sdl1(joypad, &drv, &drv_data);
               break;
#endif
            case INPUT_WINDOW_PLATFORM:
               input_driver_init_platform(joypad, &drv, &drv_data);
               break;
            default:
               break;
         }
         if (drv && drv_data)
         {
            *input                       = drv;
            input_driver_st.current_data = drv_data;
            return true;
         }
      }
      /* Nothing for the window, or no such window: the configured one. */
      RARCH_LOG("[Video] Graphics driver did not initialize an input driver."
         " Attempting to pick a suitable driver.\n");
   }

   if (tmp)
      *input = tmp;
   else
   {
      if (!(input_driver_find_driver(
            settings, "input driver",
            verbosity_enabled)))
      {
         RARCH_ERR("[Video] Cannot find input driver. Exiting...\n");
         return false;
      }
   }

   /* This should never really happen as tmp (driver.input) is always
    * found before this in find_driver_input(), or we have aborted
    * in a similar fashion anyways. */
   if (     !input_driver_st.current_driver
         || !(new_data = input_driver_init_wrap(
               input_driver_st.current_driver,
               settings->arrays.input_joypad_driver)))
   {
      RARCH_ERR("[Video] Cannot initialize input driver. Exiting...\n");
      return false;
   }

   input_driver_st.current_data = new_data;

   return true;
}

bool input_driver_grab_mouse(void)
{
   const input_driver_t *input = (const input_driver_t*)input_driver_st.current_driver;
   if (!input || !input->grab_mouse)
      return false;
   input->grab_mouse(input_driver_st.current_data, true);
   return true;
}

bool input_driver_ungrab_mouse(void)
{
   const input_driver_t *input = (const input_driver_t*)
   input_driver_st.current_driver;
   if (!input || !input->grab_mouse)
      return false;
   input->grab_mouse(input_driver_st.current_data, false);
   return true;
}

/* The default tables (config.def.keybinds.h): what each bind starts
 * as, what it is called and its number. The first user's has every
 * bind at its own place. The other users' is shorter - it leaves three
 * hotkeys out - so from there on an entry is not at its number's
 * place: it is looked for by its number, and a bind the table does not
 * have starts as nothing. Copied in by place, as it was, those users
 * had each later hotkey three places early and the last three places
 * holding zeroes, which read as button 0 and axis 0. */
const struct retro_keybind_def *input_config_bind_def(
      unsigned user, unsigned id)
{
   static const struct retro_keybind_def nothing = {
      AXIS_NONE, AXIS_NONE,
      RETRO_KEYBIND_PACK(MSG_UNKNOWN, RETROK_UNKNOWN, true),
      0, NO_BTN, NO_BTN, 0
   };
   if (user == 0)
   {
      if (id < ARRAY_SIZE(retro_keybinds_1))
         return &retro_keybinds_1[id];
   }
   else
   {
      /* an entry is at its number's place or before it */
      unsigned i = id < ARRAY_SIZE(retro_keybinds_rest)
         ? id : (unsigned)ARRAY_SIZE(retro_keybinds_rest) - 1;
      for (;;)
      {
         if (retro_keybinds_rest[i].id == id)
            return &retro_keybinds_rest[i];
         if (retro_keybinds_rest[i].id < id || i == 0)
            break;
         i--;
      }
   }
   return &nothing;
}

/* What a bind is called. Its place's, the same for every user. */
enum msg_hash_enums input_config_bind_label(unsigned id)
{
   if (id < ARRAY_SIZE(retro_keybinds_1))
      return RETRO_KEYBIND_DEF_ENUM_IDX(&retro_keybinds_1[id]);
   return MSG_UNKNOWN;
}

void input_config_bind_from_def(struct retro_keybind *bind,
      const struct retro_keybind_def *def)
{
   bind->joyaxis = def->joyaxis;
   bind->joykey  = def->joykey;
   bind->attr    = RETRO_KEYBIND_ATTR(RETRO_KEYBIND_DEF_KEY(def),
         def->mbutton, RETRO_KEYBIND_DEF_VALID(def));
}

/* The configured binds, every user's, as their defaults: the two
 * shared rows are made, and a user who has a row of their own has the
 * defaults written into it. */
void input_config_reset_binds(void)
{
   unsigned i;

   input_config_binds_changed();
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      input_config_bind_from_def(&input_binds_first_user[i],
            input_config_bind_def(0, i));
      input_config_bind_from_def(&input_binds_other_users[i],
            input_config_bind_def(1, i));
   }
   for (i = 0; i < MAX_USERS; i++)
   {
      struct retro_keybind *row      = input_config_binds[i];
      const struct retro_keybind *as = i
         ? input_binds_other_users : input_binds_first_user;
      if (row != as)
         memcpy(row, as, INPUT_BINDS_ROW_BYTES);
   }
}

/* Nothing is behind any bind of the controller on @port: what a port
 * has before a profile is read for it, and after its controller goes.
 * Each bind loses its button and its axis and is not usable; the rest
 * of it is left, as it always was. */
void input_autoconf_binds_none(unsigned port)
{
   unsigned i;
   struct retro_keybind *row;

   if (port >= MAX_USERS)
      return;
   input_config_binds_changed();
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      input_binds_no_profile[i].joykey  = NO_BTN;
      input_binds_no_profile[i].joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_VALID(&input_binds_no_profile[i], false);
   }
   row = input_autoconf_binds[port];
   if (row == input_binds_no_profile)
      return;
   retro_atomic_fetch_add_int(&input_autoconf_label_lists[port].edits, 1);
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      row[i].joykey  = NO_BTN;
      row[i].joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_VALID(&row[i], false);
   }
}

/* Plays As: moves on whenever an entry's controller or player, or a
 * controller's name, may have */
static unsigned input_plays_as_gen;

/* Every connected controller is forgotten: its names and numbers, and
 * what its profile gave. They come back when the joypad driver next
 * starts and finds them again - so this is for a start, or for a reset
 * that is followed by one, and not for putting the settings back to
 * their defaults under a running driver. */
static void input_config_retag_devices(input_driver_state_t *input_st);

void input_config_forget_controllers(void)
{
   unsigned i;
   input_driver_state_t *input_st = &input_driver_st;

   input_plays_as_gen++;
   for (i = 0; i < MAX_USERS; i++)
   {
      /* Note: Don't use input_config_clear_device_name()
       * here, since this will re-index devices each time
       * (not required - we are setting all 'name indices'
       * to zero manually) */
      input_st->input_device_info[i].name[0]          = '\0';
      input_st->input_device_info[i].display_name[0]  = '\0';
      input_st->input_device_info[i].config_name[0]   = '\0';
      input_st->input_device_info[i].joypad_driver[0] = '\0';
      input_st->input_device_info[i].vid              = 0;
      input_st->input_device_info[i].pid              = 0;
      input_st->input_device_info[i].ident            = 0;
      input_st->input_device_info[i].tag[0]           = '\0';
      input_st->input_device_info[i].autoconfigured   = false;
      input_st->input_device_info[i].name_index       = 0;

      input_config_reset_autoconfig_binds(i);
   }
   input_config_retag_devices(input_st);
}

void input_config_set_device(unsigned port, unsigned id)
{
   settings_t        *settings = config_get_ptr();
   input_config_binds_changed();
   if (settings && (port < MAX_USERS))
      configuration_set_uint(settings,
            settings->uints.input_libretro_device[port], id);
}

unsigned input_config_get_device(unsigned port)
{
   settings_t *settings = config_get_ptr();
   if (settings && (port < MAX_USERS))
      return settings->uints.input_libretro_device[port];
   return RETRO_DEVICE_NONE;
}

const struct retro_keybind *input_config_get_bind_auto(
      unsigned port, unsigned id)
{
   settings_t *settings = config_get_ptr();
   unsigned  joy_idx    = settings->uints.input_joypad_index[port];
   if (joy_idx < MAX_USERS)
      return &input_autoconf_binds[joy_idx][id];
   return NULL;
}

unsigned *input_config_get_device_ptr(unsigned port)
{
   settings_t *settings = config_get_ptr();
   if (settings && (port < MAX_USERS))
      return &settings->uints.input_libretro_device[port];
   return NULL;
}

/* Several ports may read one controller - one pad as two N64 pads for
 * GoldenEye's two-stick styles, or twin-stick games that read two
 * ports - so a repeated index is the user's choice and is kept. An
 * index past the devices is not: reallocate_port_if_needed() indexes
 * an array with it. */
bool input_config_sanitize_joypad_indices(void)
{
   unsigned i;
   bool taken[MAX_USERS];
   unsigned next_free   = 0;
   bool corrected       = false;
   settings_t *settings = config_get_ptr();

   if (!settings)
      return false;

   for (i = 0; i < MAX_USERS; i++)
      taken[i] = false;
   for (i = 0; i < MAX_USERS; i++)
      if (settings->uints.input_joypad_index[i] < MAX_USERS)
         taken[settings->uints.input_joypad_index[i]] = true;

   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned joy_idx = settings->uints.input_joypad_index[i];

      if (joy_idx < MAX_USERS)
         continue;

      while (next_free < MAX_USERS && taken[next_free])
         next_free++;

      /* a port out of range holds no index, so one is free */
      if (next_free >= MAX_USERS)
         break;

      RARCH_WARN("[Input] Player %u had out of range pad index %u, "
            "reassigning to %u.\n", i + 1, joy_idx, next_free);

      settings->uints.input_joypad_index[i] = next_free;
      taken[next_free]                      = true;
      corrected                             = true;
   }

   return corrected;
}

unsigned input_config_shared_ports(uint8_t *leader)
{
   unsigned i, j;
   unsigned shared      = 0;
   settings_t *settings = config_get_ptr();
   const unsigned *idx  = settings->uints.input_joypad_index;

   for (i = 0; i < MAX_USERS; i++)
   {
      leader[i] = (uint8_t)i;
      for (j = 0; j < i; j++)
      {
         if (idx[j] == idx[i])
         {
            leader[i] = (uint8_t)j;
            shared++;
            break;
         }
      }
   }
   return shared;
}

void input_config_follow_shared_ports(const uint8_t *leader)
{
   unsigned i;
   settings_t *settings = config_get_ptr();
   unsigned *idx        = settings->uints.input_joypad_index;

   for (i = 0; i < MAX_USERS; i++)
      if (leader[i] != i)
         idx[i] = idx[leader[i]];
}

/* Plays As: a controller's own player, kept by the controller as a
 * reservation names one, "vid:pid name". A connected controller takes
 * the first entry naming it that no other connected controller has
 * taken; one with none plays Auto. */
#define INPUT_PLAYS_AS_HOTKEYS (RARCH_BIND_LIST_END - RARCH_FIRST_META_KEY)

typedef struct
{
   char device[NAME_MAX_LENGTH]; /* "" for a free entry */
   unsigned player;              /* 0 Auto, else 1 and up */
   /* its own hotkey buttons and axes: NO_BTN and AXIS_NONE for none */
   uint32_t hot_axis[INPUT_PLAYS_AS_HOTKEYS];
   uint16_t hot_key[INPUT_PLAYS_AS_HOTKEYS];
   bool own_hot;                 /* any of them */
} input_plays_as_entry_t;

static input_plays_as_entry_t input_plays_as[MAX_USERS];
/* by slot: the entry its controller took, and one; 0 for none */
static uint8_t input_plays_as_claim[MAX_INPUT_DEVICES];
/* by slot: the player Auto gives its controller, set as it connects:
 * 1 for the headset's that no reservation names, else 0 */
static uint8_t input_plays_as_auto[MAX_INPUT_DEVICES];
/* by slot: for an Auto controller placed to share with the user whose
 * reservation names it, that user and one, kept while it stays
 * connected; 0 for none */
static uint8_t input_plays_as_shares[MAX_INPUT_DEVICES];
/* the Max Users the controllers were last placed under */
static unsigned input_plays_as_placed_max_users;
/* by slot: its controller had a player in effect before the Player or
 * Max Users change it is placed again for */
static uint8_t input_plays_as_was[MAX_INPUT_DEVICES];
/* as the config's last reload began: by entry, the controller it
 * named ("" for none), and by slot, the claim */
static char input_plays_as_read_device[MAX_USERS][NAME_MAX_LENGTH];
static uint8_t input_plays_as_read_claim[MAX_INPUT_DEVICES];
/* by entry: the slot its controller was unplugged from, and one; 0 for
 * none. It stays that controller's for the session, as if it still held
 * it, until a connect takes it. */
static uint8_t input_plays_as_unplugged[MAX_USERS];

/* @h with each entry's controller and player mixed in, as
 * input_driver_detect_settings() mixes the reservations; an entry
 * with no player places no one */
static uint32_t input_plays_as_mix(uint32_t h)
{
   unsigned e;
   const char *p;
   /* summed: saving the main config lays the entries out anew */
   uint32_t sum = 0;
   uint32_t m   = 2166136261u;
   for (e = 0; e < MAX_USERS; e++)
   {
      if (!input_plays_as[e].player)
         continue;
      for (p = input_plays_as[e].device; *p; p++)
      {
         m ^= (unsigned char)*p;
         m *= 16777619u;
      }
      m   ^= input_plays_as[e].player;
      sum += m * 16777619u;
      m    = 2166136261u;
   }
   h ^= sum;
   return h * 16777619u;
}

bool input_config_parse_vid_pid(const char *s, unsigned long *vid,
      unsigned long *pid, const char **name)
{
   char *end;
   unsigned long p;
   const char *colon = strchr(s, ':');
   unsigned long v   = strtoul(s, &end, 16);

   if (!colon || end != colon)
      return false;
   p = strtoul(colon + 1, &end, 16);
   if (end == colon + 1 || (*end != ' ' && *end != '\0'))
      return false;
   *vid = v;
   *pid = p;
   if (name)
      *name = (*end == ' ') ? end + 1 : end;
   return true;
}

/* Whether @entry names the controller called @name or @display with
 * @vid and @pid: by vid:pid where it starts with one, by name where it
 * starts with none. @zero_by_name: a 0000:0000, which every unnumbered
 * controller has, names by the name after it (Plays As), not every
 * such controller (a reservation). */
static bool input_plays_as_names(const char *entry, bool zero_by_name,
      const char *name, const char *display, uint16_t vid, uint16_t pid)
{
   unsigned long v;
   unsigned long p;
   const char *n = entry;

   if (     input_config_parse_vid_pid(entry, &v, &p, &n)
         && (v || p || !zero_by_name))
      return v == vid && p == pid;
   return (name && *name && string_is_equal(name, n))
      || (display && *display && string_is_equal(display, n));
}

/* Whether entries @a and @b name one controller, as entries are matched
 * to controllers: by vid:pid where both have one other than 0000:0000,
 * by name where neither has. */
static bool input_plays_as_same(const char *a, const char *b)
{
   unsigned long va = 0;
   unsigned long pa = 0;
   unsigned long vb = 0;
   unsigned long pb = 0;
   const char *na   = a;
   const char *nb   = b;
   bool ida         = input_config_parse_vid_pid(a, &va, &pa, &na)
      && (va || pa);
   bool idb         = input_config_parse_vid_pid(b, &vb, &pb, &nb)
      && (vb || pb);

   if (ida || idb)
      return ida && idb && va == vb && pa == pb;
   return string_is_equal(na, nb);
}

/* Whether @name is one of the headset's controllers. */
static bool input_plays_as_headset(const char *name)
{
#ifdef HAVE_OPENXR
   if (     string_is_equal(name, INPUT_OPENXR_JOYPAD_COMBINED)
         || string_is_equal(name, INPUT_OPENXR_JOYPAD_LEFT)
         || string_is_equal(name, INPUT_OPENXR_JOYPAD_RIGHT))
      return true;
#endif
   (void)name;
   return false;
}

/* The player the connected controller in @slot plays as on Auto. */
static unsigned input_plays_as_auto_player(unsigned slot)
{
   return (     slot < MAX_INPUT_DEVICES
            && *input_driver_st.input_device_info[slot].name)
      ? input_plays_as_auto[slot] : 0;
}

int input_config_plays_as_entry(unsigned slot)
{
   if (     slot >= MAX_INPUT_DEVICES
         || !input_plays_as_claim[slot]
         || !*input_driver_st.input_device_info[slot].name)
      return -1;
   return input_plays_as_claim[slot] - 1;
}

/* by registry record: the entry its controller had when the joypad
 * driver last restarted, and one; 0 for none */
static uint8_t input_plays_as_held[INPUT_REGISTRY_RECORDS];

/* The joypad driver restarts: a controller known by where it is
 * plugged in keeps its entry for when it is reported there again. */
static void input_plays_as_hold(void)
{
   unsigned i;
   for (i = 0; i < INPUT_REGISTRY_RECORDS; i++)
   {
      const input_device_record_t *rec = &input_registry.records[i];
      if (rec->present)
         input_plays_as_held[i] = (*rec->phys
               && rec->slot < MAX_INPUT_DEVICES)
            ? input_plays_as_claim[rec->slot] : 0;
      else if (!rec->expected)
         input_plays_as_held[i] = 0;
   }
}

/* Whether a restarted joypad driver may still be reporting its
 * controllers again. */
static bool input_plays_as_reporting(void)
{
   return input_registry.restarting
         && cpu_features_get_time_usec() - input_registry_restart_time
               <= INPUT_REGISTRY_RESTART_USEC;
}

/* Whether entry @e names the controller in @slot. */
static bool input_plays_as_names_slot(unsigned e, unsigned slot)
{
   const input_device_info_t *d = &input_driver_st.input_device_info[slot];
   return *d->name
      && *input_plays_as[e].device
      && input_plays_as_names(input_plays_as[e].device, true,
            d->name, d->display_name, d->vid, d->pid);
}

/* The controller in @slot takes the first entry naming it that no
 * other connected controller has taken, and none in @skip. One
 * reported again while connected keeps the entry it holds. During a
 * joypad driver restart, one reported again where it was plugged in
 * takes back the entry it had, and those not reported yet keep
 * theirs. */
static void input_plays_as_take(unsigned slot, uint32_t skip)
{
   unsigned e, s;
   int held                      = -1;
   uint32_t taken                = 0;
   unsigned had                  = input_plays_as_claim[slot];
   bool reporting                = input_plays_as_reporting();
   const input_device_info_t *d  = &input_driver_st.input_device_info[slot];

   if (had && input_plays_as_names_slot(had - 1, slot))
      return;
   input_plays_as_gen++;
   input_plays_as_claim[slot]    = 0;
   if (!*d->name)
      return;
   for (s = 0; s < MAX_INPUT_DEVICES; s++)
   {
      int t = input_config_plays_as_entry(s);
      if (t >= 0)
         taken |= 1U << t;
   }
   /* a restart's report is no connect */
   for (e = 0; reporting && e < MAX_USERS; e++)
      if (input_plays_as_unplugged[e])
         taken |= 1U << e;
   if (reporting)
      for (s = 0; s < INPUT_REGISTRY_RECORDS; s++)
      {
         const input_device_record_t *rec = &input_registry.records[s];
         unsigned h                       = input_plays_as_held[s];
         if (!h || !rec->expected)
            continue;
         /* as the registry matches: by as much as it keeps */
         if (     *d->phys
               && !strncmp(rec->phys, d->phys, sizeof(rec->phys) - 1))
            held = (int)h - 1;
         else
            taken |= 1U << (h - 1);
      }
   if (     held >= 0
         && !(taken & (1U << held))
         && *input_plays_as[held].device
         && input_plays_as_names(input_plays_as[held].device, true,
               d->name, d->display_name, d->vid, d->pid))
   {
      input_plays_as_claim[slot] = (uint8_t)(held + 1);
      return;
   }
   for (e = 0; e < MAX_USERS; e++)
      if (     *input_plays_as[e].device
            && !((taken | skip) & (1U << e))
            && input_plays_as_names(input_plays_as[e].device, true,
                  d->name, d->display_name, d->vid, d->pid))
      {
         input_plays_as_claim[slot] = (uint8_t)(e + 1);
         input_plays_as_unplugged[e] = 0;
         return;
      }
}

/* Every connected controller keeps its entry, the entries having
 * changed under them, where that still names it, so two of a model
 * keep theirs. One left with none takes one once the whole reload is
 * in, from input_plays_as_hand_out(). */
static void input_plays_as_reclaim(void)
{
   unsigned s;
   uint8_t had[MAX_INPUT_DEVICES];
   memcpy(had, input_plays_as_claim, sizeof(had));
   input_plays_as_gen++;
   memset(input_plays_as_claim, 0, sizeof(input_plays_as_claim));
   for (s = 0; s < MAX_INPUT_DEVICES; s++)
      if (had[s] && input_plays_as_names_slot(had[s] - 1, s))
         input_plays_as_claim[s] = had[s];
}

/* Entry @e free, and no controller's. */
static void input_plays_as_drop(unsigned e)
{
   unsigned s;
   input_plays_as_gen++;
   input_plays_as[e].device[0] = '\0';
   input_plays_as[e].player    = 0;
   input_plays_as[e].own_hot   = false;
   for (s = 0; s < INPUT_PLAYS_AS_HOTKEYS; s++)
   {
      input_plays_as[e].hot_key[s]  = NO_BTN;
      input_plays_as[e].hot_axis[s] = AXIS_NONE;
   }
   for (s = 0; s < MAX_INPUT_DEVICES; s++)
      if (input_plays_as_claim[s] == e + 1)
         input_plays_as_claim[s] = 0;
   input_plays_as_unplugged[e] = 0;
}

/* Whether entry @t still has a hotkey of its own. */
static void input_plays_as_hot_count(input_plays_as_entry_t *t)
{
   unsigned h;
   t->own_hot = false;
   for (h = 0; h < INPUT_PLAYS_AS_HOTKEYS; h++)
      if (     t->hot_key[h]  != NO_BTN
            || t->hot_axis[h] != AXIS_NONE)
         t->own_hot = true;
}

/* Entry @e is let go once it holds nothing a controller would not
 * have without it. */
static void input_plays_as_tidy(unsigned e)
{
   /* the headset's cached players are looked up again */
   input_plays_as_gen++;
   if (!input_plays_as[e].own_hot && !input_plays_as[e].player)
      input_plays_as_drop(e);
}

bool input_config_plays_as_active(void)
{
   unsigned e;
   for (e = 0; e < MAX_USERS; e++)
      if (input_plays_as[e].player)
         return true;
   /* a headset on Auto plays as player 1 */
   for (e = 0; e < MAX_INPUT_DEVICES; e++)
      if (input_plays_as_auto_player(e))
         return true;
   return false;
}

bool input_config_plays_as_any_player(void)
{
   unsigned e;
   unsigned max_users = config_get_ptr()->uints.input_max_users;
   for (e = 0; e < MAX_USERS; e++)
      if (     input_plays_as[e].player
            && input_plays_as[e].player <= max_users)
         return true;
   /* a headset on Auto plays as player 1 */
   for (e = 0; e < MAX_INPUT_DEVICES; e++)
      if (input_plays_as_auto_player(e))
         return true;
   return false;
}

unsigned input_config_plays_as_player(unsigned slot)
{
   int e = input_config_plays_as_entry(slot);
   return (e >= 0) ? input_plays_as[e].player : 0;
}

unsigned input_config_plays_as_named(const char *name)
{
   unsigned e;
   for (e = 0; e < MAX_USERS; e++)
      if (     *input_plays_as[e].device
            && input_plays_as_names(input_plays_as[e].device, true, name,
               NULL, 0, 0))
         break;
   if (e < MAX_USERS && input_plays_as[e].player)
      return input_plays_as[e].player;
   /* Auto: the headset's play as player 1 */
   return input_plays_as_headset(name) ? 1 : 0;
}

unsigned input_config_plays_as_generation(void)
{
   return input_plays_as_gen;
}

/* A free entry naming the controller in @slot, at its player, which
 * the controller takes; -1 with none free. */
static int input_plays_as_new(unsigned slot)
{
   int e;
   unsigned player              = input_config_plays_as_player(slot);
   const input_device_info_t *d = &input_driver_st.input_device_info[slot];

   for (e = 0; e < MAX_USERS && *input_plays_as[e].device; e++) { }
   if (e >= MAX_USERS)
      return -1;
   /* no config read yet leaves it zeroed: button 0 for every hotkey */
   input_plays_as_drop((unsigned)e);
   /* the headset's by the name OpenXR looks it up by, should a profile
    * show another */
   snprintf(input_plays_as[e].device, sizeof(input_plays_as[e].device),
         "%04x:%04x %s", d->vid, d->pid,
         (*d->display_name && !input_plays_as_headset(d->name))
         ? d->display_name : d->name);
   input_plays_as[e].player   = player;
   input_plays_as_claim[slot] = (uint8_t)(e + 1);
   return e;
}

bool input_config_plays_as_set(unsigned slot, unsigned player)
{
   int e;
   unsigned was;

   if (     slot >= MAX_INPUT_DEVICES
         || !*input_driver_st.input_device_info[slot].name)
      return false;
   if ((e = input_config_plays_as_entry(slot)) < 0)
   {
      if (player == input_config_plays_as_player(slot))
         return true;
      if ((e = input_plays_as_new(slot)) < 0)
         return false;
   }
   was                      = input_plays_as[e].player;
   input_plays_as_was[slot] = (uint8_t)(was
         && was <= config_get_ptr()->uints.input_max_users);
   input_plays_as[e].player = player;
   input_plays_as_tidy((unsigned)e);
   return true;
}

void input_config_plays_as_hotkey(unsigned slot, unsigned id,
      uint16_t *joykey, uint32_t *joyaxis)
{
   int e     = input_config_plays_as_entry(slot);
   bool hot  = e >= 0 && id >= RARCH_FIRST_META_KEY
      && id < RARCH_BIND_LIST_END;
   *joykey   = hot ? input_plays_as[e].hot_key[id - RARCH_FIRST_META_KEY]
      : NO_BTN;
   *joyaxis  = hot ? input_plays_as[e].hot_axis[id - RARCH_FIRST_META_KEY]
      : AXIS_NONE;
}

bool input_config_plays_as_set_hotkey(unsigned slot, unsigned id,
      uint16_t joykey, uint32_t joyaxis)
{
   int e;

   if (     slot >= MAX_INPUT_DEVICES
         || id < RARCH_FIRST_META_KEY || id >= RARCH_BIND_LIST_END
         || !*input_driver_st.input_device_info[slot].name)
      return false;
   if (     (e = input_config_plays_as_entry(slot)) < 0
         && (e = input_plays_as_new(slot)) < 0)
      return false;
   input_plays_as[e].hot_key[id - RARCH_FIRST_META_KEY]  = joykey;
   input_plays_as[e].hot_axis[id - RARCH_FIRST_META_KEY] = joyaxis;
   input_plays_as_hot_count(&input_plays_as[e]);
   input_plays_as_tidy((unsigned)e);
   input_config_binds_changed();
   return true;
}

void input_config_plays_as_clear_hotkey(unsigned id)
{
   unsigned e;

   if (id < RARCH_FIRST_META_KEY || id >= RARCH_BIND_LIST_END)
      return;
   for (e = 0; e < MAX_USERS; e++)
   {
      if (!*input_plays_as[e].device)
         continue;
      input_plays_as[e].hot_key[id - RARCH_FIRST_META_KEY]  = NO_BTN;
      input_plays_as[e].hot_axis[id - RARCH_FIRST_META_KEY] = AXIS_NONE;
      input_plays_as_hot_count(&input_plays_as[e]);
      input_plays_as_tidy(e);
   }
   input_config_binds_changed();
}

size_t input_config_plays_as_hotkey_string(unsigned id, char *s,
      size_t len)
{
   unsigned slot, r;
   size_t _len = 0;
   bool show   = config_get_ptr()->bools.input_descriptor_label_show;

   if (len)
      *s = '\0';
   for (slot = 0; slot < MAX_INPUT_DEVICES && _len + 1 < len; slot++)
   {
      char bind[64];
      struct retro_keybind own;
      const struct input_bind_label *label = NULL;
      const char *name;

      input_config_plays_as_hotkey(slot, id, &own.joykey, &own.joyaxis);
      if (own.joykey == NO_BTN && own.joyaxis == AXIS_NONE)
         continue;
      if (!(name = input_config_get_device_display_name(slot)))
         name = input_config_get_device_name(slot);
      own.attr = RETRO_KEYBIND_ATTR(RETROK_UNKNOWN, NO_BTN, true);
      /* named as its profile names that button, if it does */
      for (r = 0; r < RARCH_FIRST_META_KEY && !label; r++)
         if (own.joykey != NO_BTN
               ? input_autoconf_binds[slot][r].joykey  == own.joykey
               : input_autoconf_binds[slot][r].joyaxis == own.joyaxis)
            label = input_autoconf_bind_names(slot, r);
      if (own.joykey != NO_BTN)
         input_config_get_bind_string_joykey(show, bind, "", &own, label,
               sizeof(bind));
      else
         input_config_get_bind_string_joyaxis(show, bind, "", &own, label,
               sizeof(bind));
      _len = BIND_STR_CLAMP(_len + snprintf(s + _len, len - _len,
            msg_hash_to_str(MSG_INPUT_PLAYS_AS_OWN_BIND), name, bind), len);
   }
   return _len;
}

/* The entry of the controller in @slot when it has a hotkey of its
 * own, else -1. */
static int input_plays_as_own(unsigned slot)
{
   int e = input_config_plays_as_entry(slot);
   return (e >= 0 && input_plays_as[e].own_hot) ? e : -1;
}

/* Hotkey @i on the hotkeys' port: the set's bind, with the port's
 * controller's own button and axis over it. Each hotkey has its own
 * place, so two can be held at once. */
static const struct retro_keybind *input_hotkey_bind_own(unsigned i)
{
   static struct retro_keybind own[INPUT_PLAYS_AS_HOTKEYS];
   const input_plays_as_entry_t *e = &input_plays_as[input_hotkey_port_own];
   struct retro_keybind *b         = &own[i - RARCH_FIRST_META_KEY];

   *b = input_config_binds[0][i];
   if (e->hot_key[i - RARCH_FIRST_META_KEY] != NO_BTN)
      b->joykey  = e->hot_key[i - RARCH_FIRST_META_KEY];
   if (e->hot_axis[i - RARCH_FIRST_META_KEY] != AXIS_NONE)
      b->joyaxis = e->hot_axis[i - RARCH_FIRST_META_KEY];
   return b;
}

const char *input_config_plays_as_entry_name(unsigned e)
{
   unsigned long vid, pid;
   const char *name;
   if (e >= MAX_USERS || !*input_plays_as[e].device)
      return NULL;
   /* "vid:pid name" shows its name */
   if (     input_config_parse_vid_pid(input_plays_as[e].device,
               &vid, &pid, &name)
         && *name)
      return name;
   return input_plays_as[e].device;
}

unsigned input_config_plays_as_entry_player(unsigned e)
{
   return (e < MAX_USERS) ? input_plays_as[e].player : 0;
}

bool input_config_plays_as_entry_taken(unsigned e)
{
   unsigned s;
   for (s = 0; s < MAX_INPUT_DEVICES; s++)
      if (input_config_plays_as_entry(s) == (int)e)
         return true;
   return false;
}

void input_config_plays_as_set_entry(unsigned e, unsigned player)
{
   if (e >= MAX_USERS || !*input_plays_as[e].device)
      return;
   input_plays_as[e].player = player;
   input_plays_as_tidy(e);
}

static void input_plays_as_let_go(unsigned slot)
{
   input_plays_as_gen++;
   input_plays_as_claim[slot]  = 0;
   input_plays_as_auto[slot]   = 0;
   input_plays_as_shares[slot] = 0;
   input_plays_as_was[slot]    = 0;
}

void input_config_plays_as_release(unsigned slot)
{
   if (slot < MAX_INPUT_DEVICES)
   {
      if (input_plays_as_claim[slot])
         input_plays_as_unplugged[input_plays_as_claim[slot] - 1] =
            (uint8_t)(slot + 1);
      input_plays_as_let_go(slot);
   }
}

/* A hat direction as the config file names it, or 0. */
static uint16_t input_config_parse_hat(const char *dir)
{
   if (     dir[0] == 'u'
         && dir[1] == 'p'
         && dir[2] == '\0'
      )
      return HAT_UP_MASK;
   else if (
            dir[0] == 'd'
         && dir[1] == 'o'
         && dir[2] == 'w'
         && dir[3] == 'n'
         && dir[4] == '\0'
         )
      return HAT_DOWN_MASK;
   else if (
            dir[0] == 'l'
         && dir[1] == 'e'
         && dir[2] == 'f'
         && dir[3] == 't'
         && dir[4] == '\0'
         )
      return HAT_LEFT_MASK;
   else if (
            dir[0] == 'r'
         && dir[1] == 'i'
         && dir[2] == 'g'
         && dir[3] == 'h'
         && dir[4] == 't'
         && dir[5] == '\0'
         )
      return HAT_RIGHT_MASK;

   return 0;
}

bool input_config_parse_joykey(const char *s, uint16_t *joykey)
{
   if (string_is_equal(s, "nul"))
      *joykey = NO_BTN;
   else if (*s == 'h')
   {
      char *dir;
      uint16_t hat;
      uint16_t way;
      if (s[1] < '0' || s[1] > '9')
         return false;
      hat = (uint16_t)strtoul(s + 1, &dir, 0);
      if (!(way = input_config_parse_hat(dir)))
         return false;
      *joykey = HAT_MAP(hat, way);
   }
   else
      *joykey = (uint16_t)strtoull(s, NULL, 0);
   return true;
}

bool input_config_parse_joyaxis(const char *s, uint32_t *joyaxis)
{
   if (string_is_equal(s, "nul"))
      *joyaxis = AXIS_NONE;
   else if ((*s == '+' || *s == '-') && s[1])
   {
      int axis = (int)strtol(s + 1, NULL, 0);
      if (*s == '+')
         *joyaxis = AXIS_POS(axis);
      else
         *joyaxis = AXIS_NEG(axis);
   }
   else
      return false;
   return true;
}

void input_config_format_joykey(char *s, size_t len, uint16_t joykey)
{
   size_t _len;
   if (len == 0)
      return;
   if (joykey == NO_BTN)
   {
      strlcpy(s, "nul", len);
      return;
   }
   if (!GET_HAT_DIR(joykey))
   {
      snprintf(s, len, "%u", (unsigned)joykey);
      return;
   }
   _len = BIND_STR_CLAMP((size_t)snprintf(s, len, "h%u",
            (unsigned)GET_HAT(joykey)), len);
   switch (GET_HAT_DIR(joykey))
   {
      case HAT_UP_MASK:
         strlcpy_lit(s + _len, "up", len - _len);
         break;
      case HAT_DOWN_MASK:
         strlcpy_lit(s + _len, "down", len - _len);
         break;
      case HAT_LEFT_MASK:
         strlcpy_lit(s + _len, "left", len - _len);
         break;
      case HAT_RIGHT_MASK:
         strlcpy_lit(s + _len, "right", len - _len);
         break;
      default:
         break;
   }
}

void input_config_format_joyaxis(char *s, size_t len, uint32_t joyaxis)
{
   if (joyaxis == AXIS_NONE)
      strlcpy(s, "nul", len);
   else if (AXIS_NEG_GET(joyaxis) != AXIS_DIR_NONE)
      snprintf(s, len, "-%lu", (unsigned long)AXIS_NEG_GET(joyaxis));
   else
      snprintf(s, len, "+%lu", (unsigned long)AXIS_POS_GET(joyaxis));
}

/* Entry @t's own hotkeys from a file's entry @n (from 1),
 * input_plays_as_<hotkey>_btn_N and _axis_N, in the hotkeys' own form:
 * "8", "h0up", "+1". */
static void input_plays_as_hot_read(config_file_t *conf,
      input_plays_as_entry_t *t, unsigned n)
{
   unsigned i;
   char key[96];
   char val[16];

   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      unsigned h       = i - RARCH_FIRST_META_KEY;
      const char *base = input_config_bind_map_get_base(i);
      if (!base || !input_config_bind_map_get_valid(i))
         continue;
      snprintf(key, sizeof(key), "input_plays_as_%s_btn_%u", base, n);
      if (config_get_array(conf, key, val, sizeof(val)))
         input_config_parse_joykey(val, &t->hot_key[h]);
      snprintf(key, sizeof(key), "input_plays_as_%s_axis_%u", base, n);
      if (config_get_array(conf, key, val, sizeof(val)))
         input_config_parse_joyaxis(val, &t->hot_axis[h]);
   }
   input_plays_as_hot_count(t);
}

/* Entry @t's own hotkeys written as a file's entry @n (from 1), each
 * only where it has one: a key it no longer has is taken out. */
static void input_plays_as_hot_write(config_file_t *conf,
      const input_plays_as_entry_t *t, unsigned n)
{
   unsigned i;
   char key[96];
   char val[16];
   /* an entry no config read has cleared is all zeroes: none */
   bool own = t->own_hot;

   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      uint16_t joykey  = own
         ? t->hot_key[i - RARCH_FIRST_META_KEY]  : NO_BTN;
      uint32_t joyaxis = own
         ? t->hot_axis[i - RARCH_FIRST_META_KEY] : AXIS_NONE;
      const char *base = input_config_bind_map_get_base(i);
      if (!base || !input_config_bind_map_get_valid(i))
         continue;
      snprintf(key, sizeof(key), "input_plays_as_%s_btn_%u", base, n);
      if (joykey == NO_BTN)
         config_unset(conf, key);
      else
      {
         input_config_format_joykey(val, sizeof(val), joykey);
         config_set_string(conf, key, val);
      }
      snprintf(key, sizeof(key), "input_plays_as_%s_axis_%u", base, n);
      if (joyaxis == AXIS_NONE)
         config_unset(conf, key);
      else
      {
         input_config_format_joyaxis(val, sizeof(val), joyaxis);
         config_set_string(conf, key, val);
      }
   }
}

void input_plays_as_read(void *data)
{
   unsigned e;
   char key[48];
   uint8_t had[MAX_INPUT_DEVICES];
   uint8_t gone[MAX_USERS];
   config_file_t *conf = (config_file_t*)data;

   memcpy(had, input_plays_as_claim, sizeof(had));
   memcpy(input_plays_as_read_claim, had, sizeof(had));
   memcpy(gone, input_plays_as_unplugged, sizeof(gone));
   for (e = 0; e < MAX_USERS; e++)
   {
      strlcpy(input_plays_as_read_device[e], input_plays_as[e].device,
            sizeof(input_plays_as_read_device[e]));
      input_plays_as_drop(e);
   }
   /* for input_plays_as_reclaim() to keep those still named */
   memcpy(input_plays_as_claim, had, sizeof(had));
   for (e = 0; conf && e < MAX_USERS; e++)
   {
      unsigned player = 0;
      snprintf(key, sizeof(key), "input_plays_as_device_%u", e + 1);
      if (!config_get_array(conf, key, input_plays_as[e].device,
               sizeof(input_plays_as[e].device)))
         continue;
      snprintf(key, sizeof(key), "input_plays_as_player_%u", e + 1);
      if (config_get_uint(conf, key, &player) && player <= MAX_USERS)
         input_plays_as[e].player = player;
      input_plays_as_hot_read(conf, &input_plays_as[e], e + 1);
   }
   /* an unplugged controller keeps its entry while it is of its model */
   for (e = 0; e < MAX_USERS; e++)
      if (     gone[e]
            && *input_plays_as[e].device
            && input_plays_as_same(input_plays_as_read_device[e],
                  input_plays_as[e].device))
         input_plays_as_unplugged[e] = gone[e];
   input_plays_as_reclaim();
   input_plays_as_gen++;
   /* the hotkeys read through these */
   input_config_binds_changed();
}

/* @device's model in @t as a start hands it out, lowest slot first.
 * @e: the holders' own entries in slot order at the held places, an
 * entry no pad holds in its own, -1 for an Auto pad before the next
 * holder (with none left, before the next unheld entry; else last).
 * An unplugged pad in @gone is a holder at its slot: its entry stays
 * its own. @slot: the pad, -1 for an unplugged one or an unheld entry.
 * @gone, by entry: the slot of the unplugged pad that holds it there
 * still, and one. @claim NULL: @t as read. Returns how many. */
static unsigned input_plays_as_order(const input_plays_as_entry_t *t,
      const uint8_t *claim, const uint8_t *gone, const char *device,
      int *e, int *slot)
{
   unsigned i, s;
   /* in slot order: each pad (-1 unplugged) and its entry (-1 none) */
   int v[MAX_INPUT_DEVICES + MAX_USERS];
   int h[MAX_INPUT_DEVICES + MAX_USERS];
   unsigned n      = 0;
   unsigned m      = 0;
   unsigned k      = 0;
   unsigned left   = 0;
   uint32_t held   = 0;
   /* one with no entry yet may still take its own back */
   bool reporting  = input_plays_as_reporting();

   for (s = 0; claim && s < MAX_INPUT_DEVICES; s++)
   {
      const input_device_info_t *d = &input_driver_st.input_device_info[s];
      for (i = 0; gone && i < MAX_USERS; i++)
         if (     gone[i] == s + 1
               && input_plays_as_same(t[i].device, device))
         {
            held  |= 1U << i;
            left++;
            v[m]   = -1;
            h[m++] = (int)i;
         }
      if (!*d->name)
         continue;
      if (claim[s])
      {
         if (!input_plays_as_same(t[claim[s] - 1].device, device))
            continue;
         held |= 1U << (claim[s] - 1);
         left++;
      }
      else if (reporting || !input_plays_as_names(device, true, d->name,
               d->display_name, d->vid, d->pid))
         continue;
      v[m]   = (int)s;
      h[m++] = (int)claim[s] - 1;
   }
   for (i = 0; i < MAX_USERS; i++)
   {
      if (!*t[i].device || !input_plays_as_same(t[i].device, device))
         continue;
      if (!(held & (1U << i)))
      {
         for (; !left && k < m; k++)
         {
            e[n]      = -1;
            slot[n++] = v[k];
         }
         e[n]      = (int)i;
         slot[n++] = -1;
         continue;
      }
      for (; h[k] < 0; k++)
      {
         e[n]      = -1;
         slot[n++] = v[k];
      }
      e[n]      = h[k];
      slot[n++] = v[k++];
      left--;
   }
   for (; k < m; k++)
   {
      e[n]      = -1;
      slot[n++] = v[k];
   }
   return n;
}

void input_plays_as_lay_out(void)
{
   unsigned i, j, k, n, r;
   int e[MAX_USERS + MAX_INPUT_DEVICES];
   int slot[MAX_USERS + MAX_INPUT_DEVICES];
   uint8_t had[MAX_INPUT_DEVICES];
   uint8_t claim[MAX_INPUT_DEVICES];
   uint8_t gone[MAX_USERS];
   /* by entry: where it went, and one */
   uint8_t moved[MAX_USERS];
   unsigned count            = 0;
   unsigned room             = MAX_USERS;
   /* sixteen entries are several KiB: off the stack */
   input_plays_as_entry_t *t = (input_plays_as_entry_t*)
      malloc(sizeof(input_plays_as));

   if (!t)
      return;
   memcpy(t, input_plays_as, sizeof(input_plays_as));
   memcpy(had, input_plays_as_claim, sizeof(had));
   memcpy(gone, input_plays_as_unplugged, sizeof(gone));
   memset(claim, 0, sizeof(claim));
   memset(moved, 0, sizeof(moved));
   for (i = 0; i < MAX_USERS; i++)
      if (*t[i].device)
         room--;
   for (i = 0; i < MAX_USERS; i++)
   {
      if (!*t[i].device)
         continue;
      /* entry i's place takes the r-th of its model's in start order,
       * after the Auto pads just before that one */
      r = 0;
      for (j = 0; j < i; j++)
         if (*t[j].device && input_plays_as_same(t[j].device, t[i].device))
            r++;
      n = input_plays_as_order(t, had, gone, t[i].device, e, slot);
      k = 0;
      for (j = 0; j < n; j++)
      {
         if (e[j] >= 0)
         {
            if (k++ != r)
               continue;
            moved[e[j]]           = (uint8_t)(count + 1);
            input_plays_as[count] = t[e[j]];
         }
         /* one another model's entries also name has one already */
         else if (k == r && room && !claim[slot[j]])
         {
            room--;
            input_plays_as_drop(count);
            strlcpy(input_plays_as[count].device, t[i].device,
                  sizeof(input_plays_as[count].device));
         }
         else
            continue;
         if (slot[j] >= 0)
            claim[slot[j]] = (uint8_t)(count + 1);
         count++;
      }
   }
   for (i = count; i < MAX_USERS; i++)
      input_plays_as_drop(i);
   memcpy(input_plays_as_claim, claim, sizeof(claim));
   /* and the unplugged controllers' */
   memset(input_plays_as_unplugged, 0, sizeof(input_plays_as_unplugged));
   for (i = 0; i < MAX_USERS; i++)
      if (gone[i] && moved[i])
         input_plays_as_unplugged[moved[i] - 1] = gone[i];
   /* and those kept over a joypad driver restart */
   for (i = 0; i < INPUT_REGISTRY_RECORDS; i++)
      if (input_plays_as_held[i])
         input_plays_as_held[i] = moved[input_plays_as_held[i] - 1];
   free(t);
   /* the headset's cached players are looked up again */
   input_plays_as_gen++;
}

void input_plays_as_write(void *data)
{
   unsigned e;
   char key[48];
   uint8_t held[INPUT_REGISTRY_RECORDS];
   input_plays_as_copy_t *was;
   config_file_t *conf = (config_file_t*)data;

   if (!conf)
      return;
   /* written laid out; the session's are put back, to be laid out only
    * once the main config is saved */
   memcpy(held, input_plays_as_held, sizeof(held));
   was = input_plays_as_copy_new();
   input_plays_as_lay_out();
   for (e = 0; e < MAX_USERS; e++)
   {
      bool used = *input_plays_as[e].device != '\0';
      snprintf(key, sizeof(key), "input_plays_as_device_%u", e + 1);
      if (used)
         config_set_string(conf, key, input_plays_as[e].device);
      else
         config_unset(conf, key);
      snprintf(key, sizeof(key), "input_plays_as_player_%u", e + 1);
      if (used)
         config_set_uint(conf, key, input_plays_as[e].player);
      else
         config_unset(conf, key);
      input_plays_as_hot_write(conf, &input_plays_as[e], e + 1);
   }
   if (was)
   {
      input_plays_as_copy_restore(was);
      input_plays_as_copy_free(was);
      memcpy(input_plays_as_held, held, sizeof(held));
   }
}

/* Whether entry @t gives its controller anything: a player or a hotkey
 * of its own. */
static bool input_plays_as_used(const input_plays_as_entry_t *t)
{
   return *t->device && (t->player || t->own_hot);
}

/* The @k-th entry of @t naming the controller @device names; -1 for
 * none. */
static int input_plays_as_nth(const input_plays_as_entry_t *t,
      const char *device, unsigned k)
{
   unsigned e;
   for (e = 0; e < MAX_USERS; e++)
      if (*t[e].device && input_plays_as_same(t[e].device, device) && !k--)
         return (int)e;
   return -1;
}

/* How many of the entries @e of @t, @n of them, are left up to the last
 * that gives a controller anything. */
static unsigned input_plays_as_cut(const input_plays_as_entry_t *t,
      const int *e, unsigned n)
{
   while (n && (e[n - 1] < 0 || !input_plays_as_used(&t[e[n - 1]])))
      n--;
   return n;
}

/* In @own, by slot, the model (its first entry in @t, plus one) whose
 * entries hold the Auto entry of an Auto pad two models name, with
 * @claim: as in input_plays_as_lay_out(), the one whose entry the pad
 * sits before comes first, but among the entries there are, where an
 * override's land. */
static void input_plays_as_owners(const input_plays_as_entry_t *t,
      const uint8_t *claim, const uint8_t *gone, uint8_t *own)
{
   unsigned e, j, k, n;
   int place[MAX_INPUT_DEVICES];

   memset(own, 0, MAX_INPUT_DEVICES);
   for (e = 0; e < MAX_USERS; e++)
   {
      int x[MAX_USERS + MAX_INPUT_DEVICES];
      int slot[MAX_USERS + MAX_INPUT_DEVICES];
      if (!*t[e].device || input_plays_as_nth(t, t[e].device, 0) != (int)e)
         continue;
      n = input_plays_as_cut(t, x,
            input_plays_as_order(t, claim, gone, t[e].device, x, slot));
      for (j = 0, k = 0; j < n; j++)
      {
         int i;
         if (x[j] >= 0)
         {
            k++;
            continue;
         }
         /* the model's k-th entry there is; else after them all */
         if ((i = input_plays_as_nth(input_plays_as, t[e].device, k)) < 0)
            i = MAX_USERS + input_plays_as_nth(t, t[e].device, k);
         if (!own[slot[j]] || i < place[slot[j]])
         {
            place[slot[j]] = i;
            own[slot[j]]   = (uint8_t)(e + 1);
         }
      }
   }
}

/* @e and @slot, @n of them, as input_plays_as_order() gives them for
 * the model whose first entry is @model - 1, without the Auto pads
 * @own puts with another; returns how many are left. */
static unsigned input_plays_as_unowned(int *e, int *slot, unsigned n,
      const uint8_t *own, int model)
{
   unsigned i;
   unsigned m = 0;
   for (i = 0; i < n; i++)
      if (e[i] >= 0 || !own[slot[i]] || own[slot[i]] == model)
      {
         e[m]      = e[i];
         slot[m++] = slot[i];
      }
   return m;
}

void input_plays_as_merge(void *data)
{
   unsigned i, j, h, pass;
   char key[48];
   uint8_t had[MAX_INPUT_DEVICES];
   uint8_t own[MAX_INPUT_DEVICES];
   uint8_t done[MAX_USERS];
   /* by file entry: the entry it goes in (-1 a new one, -2 none), and
    * the slot whose controller it is for (-1 none) */
   int at[MAX_USERS];
   int to[MAX_USERS];
   unsigned count               = 0;
   config_file_t *conf          = (config_file_t*)data;
   /* sixteen entries are several KiB: off the stack */
   input_plays_as_entry_t *file = NULL;

   if (!conf || !(file = (input_plays_as_entry_t*)
            malloc(MAX_USERS * sizeof(*file))))
      return;
   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned player           = 0;
      input_plays_as_entry_t *t = &file[count];
      snprintf(key, sizeof(key), "input_plays_as_device_%u", i + 1);
      if (     !config_get_array(conf, key, t->device, sizeof(t->device))
            || !*t->device)
         continue;
      snprintf(key, sizeof(key), "input_plays_as_player_%u", i + 1);
      t->player = (config_get_uint(conf, key, &player)
            && player <= MAX_USERS) ? player : 0;
      for (h = 0; h < INPUT_PLAYS_AS_HOTKEYS; h++)
      {
         t->hot_key[h]  = NO_BTN;
         t->hot_axis[h] = AXIS_NONE;
      }
      input_plays_as_hot_read(conf, t, i + 1);
      count++;
   }
   if (!count)
   {
      free(file);
      return;
   }
   memcpy(had, input_plays_as_claim, sizeof(had));
   memset(done, 0, sizeof(done));
   input_plays_as_owners(input_plays_as, had, input_plays_as_unplugged,
         own);
   /* the file's entries for a controller, in order, go one for one
    * with its entries in the order a fresh start hands them out */
   for (i = 0; i < count; i++)
   {
      unsigned n, k;
      unsigned last = 0;
      int e[MAX_USERS + MAX_INPUT_DEVICES];
      int slot[MAX_USERS + MAX_INPUT_DEVICES];

      if (done[i])
         continue;
      n = input_plays_as_order(input_plays_as, had,
            input_plays_as_unplugged, file[i].device, e, slot);
      /* an Auto pad two models name is saved with one only */
      n = input_plays_as_unowned(e, slot, n, own,
            input_plays_as_nth(input_plays_as, file[i].device, 0) + 1);
      /* an Auto one with no hotkeys of its own after the last other is
       * none */
      for (j = i, k = 0; j < count; j++)
      {
         if (!input_plays_as_same(file[j].device, file[i].device))
            continue;
         k++;
         if (file[j].player || file[j].own_hot)
            last = k;
      }
      for (j = i, k = 0; j < count; j++)
      {
         if (     done[j]
               || !input_plays_as_same(file[j].device, file[i].device))
            continue;
         done[j] = 1;
         at[j]   = -2;
         to[j]   = -1;
         if (k < last)
         {
            at[j] = (k < n) ? e[k]    : -1;
            to[j] = (k < n) ? slot[k] : -1;
            if (at[j] >= 0)
               input_plays_as[at[j]] = file[j];
         }
         k++;
      }
      for (k = last; k < n; k++)
      {
         if (e[k] >= 0)
            input_plays_as_drop((unsigned)e[k]);
         if (slot[k] >= 0)
            had[slot[k]] = 0;
      }
   }
   /* new ones once every controller has let its go, so what fits is
    * not down to the file's order: those giving a controller something
    * first, an Auto one only in the room they leave */
   for (pass = 0; pass < 2; pass++)
      for (j = 0; j < count; j++)
      {
         unsigned e;
         bool used = file[j].player || file[j].own_hot;
         if (at[j] != -1 || used == (pass != 0))
            continue;
         for (e = 0; e < MAX_USERS && *input_plays_as[e].device; e++) { }
         if (e >= MAX_USERS)
            break;
         input_plays_as[e] = file[j];
         at[j]             = (int)e;
         /* one another model's entries also name has one already */
         if (to[j] >= 0 && !had[to[j]])
            had[to[j]] = (uint8_t)(e + 1);
         else
            to[j] = -1;
      }
   /* those no controller holds, connected or unplugged, in the file's
    * order, as a start takes them */
   memset(done, 0, sizeof(done));
   for (i = 0; i < count; i++)
   {
      unsigned a, b;
      unsigned n = 0;
      int idx[MAX_USERS];
      unsigned src[MAX_USERS];

      if (done[i])
         continue;
      for (j = i; j < count; j++)
      {
         if (!input_plays_as_same(file[j].device, file[i].device))
            continue;
         done[j] = 1;
         if (     at[j] >= 0 && to[j] < 0
               && !input_plays_as_unplugged[at[j]])
         {
            idx[n]   = at[j];
            src[n++] = j;
         }
      }
      for (a = 1; a < n; a++)
         for (b = a; b && idx[b - 1] > idx[b]; b--)
         {
            int x      = idx[b];
            idx[b]     = idx[b - 1];
            idx[b - 1] = x;
         }
      for (a = 0; a < n; a++)
         input_plays_as[idx[a]] = file[src[a]];
   }
   free(file);
   /* for input_plays_as_reclaim() to keep those still named */
   memcpy(input_plays_as_claim, had, sizeof(had));
   input_plays_as_reclaim();
   input_plays_as_gen++;
   /* the hotkeys read through these */
   input_config_binds_changed();
}

void input_plays_as_hand_out(void)
{
   unsigned e, s;
   /* by entry: one of its model was there as the reload began, so it is
    * not new and may be an unplugged twin's */
   uint32_t old = 0;

   for (e = 0; e < MAX_USERS; e++)
      if (     *input_plays_as[e].device
            && *input_plays_as_read_device[e]
            && input_plays_as_same(input_plays_as_read_device[e],
                  input_plays_as[e].device))
         old |= 1U << e;
   /* the place an override gave a controller that held no entry, or
    * another, on one of those */
   for (s = 0; s < MAX_INPUT_DEVICES; s++)
      if (     input_plays_as_claim[s]
            && input_plays_as_claim[s] != input_plays_as_read_claim[s]
            && (old & (1U << (input_plays_as_claim[s] - 1))))
         input_plays_as_claim[s] = 0;
   for (s = 0; s < MAX_INPUT_DEVICES; s++)
      if (!input_plays_as_claim[s])
         input_plays_as_take(s, old);
   input_plays_as_gen++;
   /* the hotkeys read through these */
   input_config_binds_changed();
}

/* @slot's player, as it plays now: Auto past Max Users, and the
 * headset's Auto player 1. */
static unsigned input_plays_as_now(unsigned slot, unsigned max_users)
{
   unsigned player = input_config_plays_as_player(slot);
   return (player && player <= max_users)
      ? player : input_plays_as_auto_player(slot);
}

/* Whether user @u's reservation names the controller @d, as the
 * reservation reads its string. */
static bool input_plays_as_res_names(const settings_t *settings,
      unsigned u, const input_device_info_t *d)
{
   return settings->uints.input_device_reservation_type[u]
            != INPUT_DEVICE_RESERVATION_NONE
      && input_plays_as_names(settings->arrays.input_reserved_devices[u],
            false, d->name, d->display_name, d->vid, d->pid);
}

/* Whether the controller in @slot plays as user @user's player: by its
 * own player, which beats any reservation; playing Auto, by @user's
 * reservation naming it. */
static bool input_plays_as_plays(const settings_t *settings,
      unsigned slot, unsigned user, unsigned max_users)
{
   unsigned player = input_plays_as_now(slot, max_users);
   if (player)
      return player == user + 1;
   return input_plays_as_res_names(settings, user,
         &input_driver_st.input_device_info[slot]);
}

/* Whether a reservation names the controller in @slot. */
static bool input_plays_as_reserved(const settings_t *settings,
      unsigned slot)
{
   unsigned u;
   for (u = 0; u < MAX_USERS; u++)
      if (input_plays_as_res_names(settings, u,
               &input_driver_st.input_device_info[slot]))
         return true;
   return false;
}

/* The user whose reservation names the controller in @slot, chosen as
 * the reservation code chooses, if that user's controller plays as its
 * player by its own; else MAX_USERS. Placed second, either one shares. */
static unsigned input_plays_as_reserved_held(const settings_t *settings,
      unsigned slot, unsigned max_users)
{
   unsigned u;
   const input_device_info_t *d = &input_driver_st.input_device_info[slot];
   for (u = 0; u < MAX_USERS; u++)
   {
      unsigned held = settings->uints.input_joypad_index[u];
      const input_device_info_t *h;
      if (!input_plays_as_res_names(settings, u, d))
         continue;
      if (held == slot || held >= MAX_INPUT_DEVICES)
         break;
      h = &input_driver_st.input_device_info[held];
      if (!*h->name)
         break;
      /* a twin it also names has this port: the reservation code looks
       * further */
      if (input_plays_as_res_names(settings, u, h))
         continue;
      if (input_plays_as_now(held, max_users) == u + 1)
         return u;
      break;
   }
   return MAX_USERS;
}

/* Whether the controller in @slot is one of the headset's. */
static bool input_plays_as_headset_slot(unsigned slot)
{
#ifdef HAVE_OPENXR
   if (     slot < MAX_INPUT_DEVICES
         && string_is_equal(
            input_driver_st.input_device_info[slot].joypad_driver,
            INPUT_OPENXR_JOYPAD))
      return true;
#endif
   (void)slot;
   return false;
}

/* The lowest (@last: highest) user below @max_users, but @skip, whose
 * slot is @slot or has no controller, and that no reservation keeps
 * for another; MAX_USERS for none. */
static unsigned input_plays_as_free(const settings_t *settings,
      unsigned max_users, unsigned slot, unsigned skip, bool last)
{
   unsigned i;
   for (i = 0; i < max_users; i++)
   {
      unsigned u = last ? max_users - 1 - i : i;
      unsigned s = settings->uints.input_joypad_index[u];
      if (     u != skip
            && (s == slot || s >= MAX_INPUT_DEVICES
               || !*input_driver_st.input_device_info[s].name)
            && settings->uints.input_device_reservation_type[u]
               != INPUT_DEVICE_RESERVATION_RESERVED)
         return u;
   }
   return MAX_USERS;
}

/* User @user reads @slot, for this run. */
static void input_plays_as_move(const settings_t *settings,
      unsigned user, unsigned slot)
{
   if (user < MAX_USERS)
      input_driver_exchange_ports(
            settings->uints.input_joypad_index[user], slot);
}

bool input_config_plays_as_place(unsigned slot, bool connect)
{
   unsigned u, t, held, player;
   bool was;
   settings_t *settings = config_get_ptr();
   unsigned max_users   = settings->uints.input_max_users;

   if (slot >= MAX_INPUT_DEVICES)
      return false;
   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   input_plays_as_placed_max_users = max_users;
   if (connect)
      input_plays_as_take(slot, 0);
   input_plays_as_gen++;
   /* the headset's Auto is player 1's, unless a reservation names it */
   input_plays_as_auto[slot]   = (uint8_t)(input_plays_as_headset_slot(slot)
         && !input_plays_as_reserved(settings, slot));
   input_plays_as_shares[slot] = 0;
   was                         = input_plays_as_was[slot] != 0;
   input_plays_as_was[slot]    = 0;

   if (!(player = input_plays_as_now(slot, max_users)))
   {
      /* Auto: the first free port; the reservations' to give where
       * any is set, but beside the player a reservation names */
      if ((t = input_plays_as_reserved_held(settings, slot, max_users))
            < MAX_USERS)
      {
         input_plays_as_move(settings,
               input_plays_as_free(settings, max_users, slot, t, true),
               slot);
         input_plays_as_shares[slot] = (uint8_t)(t + 1);
         return true;
      }
      for (u = 0; u < MAX_USERS; u++)
         if (settings->uints.input_device_reservation_type[u]
               != INPUT_DEVICE_RESERVATION_NONE)
            return false;
      /* none in effect: its port is left be, unless the change that
       * ended Plays As was this one's */
      if (!was && !input_config_plays_as_any_player())
         return false;
      input_plays_as_move(settings,
            input_plays_as_free(settings, max_users, slot, MAX_USERS, false),
            slot);
      return true;
   }

   t    = player - 1;
   /* the headset's controllers share their player whoever is there, or
    * nobody, from the highest free port, and move no one */
   if (input_plays_as_headset_slot(slot))
   {
      input_plays_as_move(settings,
            input_plays_as_free(settings, max_users, slot, MAX_USERS, true),
            slot);
      return true;
   }
   held = settings->uints.input_joypad_index[t];
   if (held == slot)
      return true;
   if (     held < MAX_INPUT_DEVICES
         && *input_driver_st.input_device_info[held].name)
   {
      unsigned own = input_config_plays_as_player(held);
      /* another of the player's: this one shares, from the highest
       * free port; the headset's on Auto give way */
      if (     input_plays_as_plays(settings, held, t, max_users)
            && !(input_plays_as_auto_player(held)
               && (!own || own > max_users)))
      {
         input_plays_as_move(settings,
               input_plays_as_free(settings, max_users, slot, t, true),
               slot);
         return true;
      }
      /* one on Auto or another player: it moves to the first free
       * port, the headset's to the highest */
      input_plays_as_move(settings, t, slot);
      input_plays_as_move(settings,
            input_plays_as_free(settings, max_users, held, t,
               input_plays_as_headset_slot(held)),
            held);
      return true;
   }
   input_plays_as_move(settings, t, slot);
   return true;
}

void input_config_plays_as_max_users_changed(uint8_t *again)
{
   unsigned s;
   unsigned before    = input_plays_as_placed_max_users;
   unsigned max_users = config_get_ptr()->uints.input_max_users;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   input_plays_as_placed_max_users = max_users;
   for (s = 0; s < MAX_USERS; s++)
   {
      unsigned player = input_config_plays_as_player(s);
      /* the headset's take the highest free port at once */
      again[s] = *input_driver_st.input_device_info[s].name
         && (     input_config_slot_user(s) >= MAX_USERS
               || (player > before && player <= max_users)
               || input_plays_as_headset_slot(s));
      input_plays_as_was[s] = (uint8_t)(again[s] && player
            && player <= before);
   }
}

void input_config_plays_as_players(uint8_t *players)
{
   unsigned s;
   unsigned max_users = config_get_ptr()->uints.input_max_users;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   for (s = 0; s < MAX_USERS; s++)
      players[s] = (uint8_t)input_plays_as_now(s, max_users);
}

void input_config_plays_as_reread(const uint8_t *before, uint8_t *again)
{
   unsigned s;
   uint8_t now[MAX_USERS];
   settings_t *settings = config_get_ptr();
   unsigned max_users   = settings->uints.input_max_users;
   bool any             = input_config_plays_as_any_player();
   /* the reload read the configured ports over the moves: all of them
    * are placed again */
   bool undone          = input_ports_runtime_active
      && memcmp(settings->uints.input_joypad_index,
            input_ports_runtime, sizeof(input_ports_runtime)) != 0;
   bool users;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   /* Max Users changed with the reload: what an edit of it places too */
   users = max_users != input_plays_as_placed_max_users;
   input_config_plays_as_players(now);
   for (s = 0; s < MAX_USERS; s++)
      if (before[s] || now[s])
         any = true;
   /* the joypad driver reports them again: its connects place them */
   if (input_plays_as_reporting())
      any = false;
   for (s = 0; s < MAX_USERS; s++)
   {
      again[s] = (uint8_t)(any
            && *input_driver_st.input_device_info[s].name
            && (undone || before[s] != now[s]
               || (users && (input_config_slot_user(s) >= MAX_USERS
                  || input_plays_as_headset_slot(s)))));
      if (again[s])
         input_plays_as_was[s] = before[s] != 0;
   }
}

/* By user: for a controller playing as another user's player, that
 * user and one; 0 for none. Made by the port map's rebuild, and never
 * saved. */
static uint8_t input_join_to[MAX_USERS];

/* User @user's core port, through the controller it plays as: as
 * input_remapping_user_port(), for the poll's own loops. */
static INLINE unsigned input_user_port(const settings_t *settings,
      unsigned user)
{
   if (input_join_to[user])
      user = input_join_to[user] - 1u;
   return settings->uints.input_remap_ports[user];
}

/* The player user @u's controller plays as when it is not @u's own:
 * its player, or an Auto one's that it shares by a reservation; 0 for
 * its own or none. */
static unsigned input_join_of(const settings_t *settings, unsigned u,
      unsigned max_users)
{
   unsigned slot   = settings->uints.input_joypad_index[u];
   unsigned player = input_plays_as_now(slot, max_users);
   if (     !player
         && slot < MAX_INPUT_DEVICES
         && *input_driver_st.input_device_info[slot].name
         && input_plays_as_shares[slot] <= max_users)
      player = input_plays_as_shares[slot];
   return (player != u + 1) ? player : 0;
}

/* What the poll last made the join from. */
static struct
{
   unsigned gen;
   unsigned max_users;
   unsigned slot[MAX_USERS];
} input_join_from = { (unsigned)-1 };

/* Whether anything the join is made from moved since the poll last made
 * it: Plays As and the controllers' names (input_plays_as_gen), Max
 * Users or a user's Device Index. Notes it as made. */
static bool input_join_stale(const settings_t *settings)
{
   if (     input_join_from.gen       == input_plays_as_gen
         && input_join_from.max_users == settings->uints.input_max_users
         && !memcmp(input_join_from.slot,
            settings->uints.input_joypad_index,
            sizeof(input_join_from.slot)))
      return false;
   input_join_from.gen       = input_plays_as_gen;
   input_join_from.max_users = settings->uints.input_max_users;
   memcpy(input_join_from.slot, settings->uints.input_joypad_index,
         sizeof(input_join_from.slot));
   return true;
}

/* What input_join_to is to hold now, into @join. */
static void input_join_make(const settings_t *settings, uint8_t *join)
{
   unsigned u;
   unsigned max_users = settings->uints.input_max_users;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   memset(join, 0, MAX_USERS);
   for (u = 0; u < max_users; u++)
      join[u] = (uint8_t)input_join_of(settings, u, max_users);
}

unsigned input_config_slot_user(unsigned slot)
{
   unsigned u;
   const settings_t *settings = config_get_ptr();
   unsigned max_users         = settings->uints.input_max_users;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   for (u = 0; u < max_users; u++)
      if (settings->uints.input_joypad_index[u] == slot)
         return u;
   return MAX_USERS;
}

/* As the poll will make it, not as it last did: the menu shows a
 * change before any core runs. */
unsigned input_config_user_player(unsigned user)
{
   unsigned join;
   const settings_t *settings = config_get_ptr();
   unsigned max_users         = settings->uints.input_max_users;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   if (user >= max_users)
      return user;
   join = input_join_of(settings, user, max_users);
   return join ? join - 1 : user;
}

enum input_plays_as_where input_config_plays_as_where(unsigned slot,
      unsigned *player, unsigned *port)
{
   unsigned user;

   *player = 0;
   *port   = 0;
   if (     slot >= MAX_INPUT_DEVICES
         || !*input_driver_st.input_device_info[slot].name)
      return INPUT_PLAYS_AS_GONE;
   if ((user = input_config_slot_user(slot)) >= MAX_USERS)
      return INPUT_PLAYS_AS_NO_PORT;
   *port   = user + 1;
   *player = input_config_user_player(user) + 1;
   if (input_config_plays_as_player(slot)
         > config_get_ptr()->uints.input_max_users)
      return INPUT_PLAYS_AS_ABOVE_MAX_USERS;
   return (*player != *port) ? INPUT_PLAYS_AS_SHARING
      : INPUT_PLAYS_AS_OWN_PORT;
}

unsigned input_remapping_join_user(unsigned user)
{
   return (user < MAX_USERS && input_join_to[user])
      ? input_join_to[user] - 1u : MAX_USERS;
}

struct input_plays_as_copy
{
   input_plays_as_entry_t entries[MAX_USERS];
   uint8_t claim[MAX_INPUT_DEVICES];
   uint8_t unplugged[MAX_USERS];
};

input_plays_as_copy_t *input_plays_as_copy_new(void)
{
   input_plays_as_copy_t *copy =
      (input_plays_as_copy_t*)malloc(sizeof(*copy));
   if (copy)
   {
      memcpy(copy->entries, input_plays_as, sizeof(copy->entries));
      memcpy(copy->claim, input_plays_as_claim, sizeof(copy->claim));
      memcpy(copy->unplugged, input_plays_as_unplugged,
            sizeof(copy->unplugged));
   }
   return copy;
}

void input_plays_as_copy_restore(const input_plays_as_copy_t *copy)
{
   input_plays_as_gen++;
   memcpy(input_plays_as, copy->entries, sizeof(input_plays_as));
   memcpy(input_plays_as_claim, copy->claim, sizeof(input_plays_as_claim));
   memcpy(input_plays_as_unplugged, copy->unplugged,
         sizeof(input_plays_as_unplugged));
}

void input_plays_as_copy_free(input_plays_as_copy_t *copy)
{
   free(copy);
}

/* In @e, the entries of @t of the controller @device names, as
 * input_plays_as_order() gives them with @claim and @gone (NULL: as a
 * start reads them), but for Auto pads @own puts with another model, up
 * to the last that gives a controller anything; returns how many. */
static unsigned input_plays_as_given(const input_plays_as_entry_t *t,
      const uint8_t *claim, const uint8_t *gone, const uint8_t *own,
      const char *device, int *e)
{
   int slot[MAX_USERS + MAX_INPUT_DEVICES];
   unsigned n = input_plays_as_order(t, claim, gone, device, e, slot);
   if (own)
      n = input_plays_as_unowned(e, slot, n, own,
            input_plays_as_nth(t, device, 0) + 1);
   return input_plays_as_cut(t, e, n);
}

/* Whether the session's entries @live, with @claim, @gone and @own,
 * give the controller @device names the players and own hotkeys the
 * entries there are give it at a start, in the same order; an Auto one
 * with no hotkeys of its own is the same as none. */
static bool input_plays_as_unchanged(const input_plays_as_entry_t *live,
      const uint8_t *claim, const uint8_t *gone, const uint8_t *own,
      const char *device)
{
   unsigned k, h;
   int x[MAX_USERS + MAX_INPUT_DEVICES];
   int y[MAX_USERS + MAX_INPUT_DEVICES];
   unsigned n = input_plays_as_given(live, claim, gone, own, device, x);

   if (n != input_plays_as_given(input_plays_as, NULL, NULL, NULL, device,
            y))
      return false;
   for (k = 0; k < n; k++)
   {
      const input_plays_as_entry_t *a = (x[k] < 0) ? NULL : &live[x[k]];
      const input_plays_as_entry_t *b = (y[k] < 0) ? NULL
         : &input_plays_as[y[k]];
      bool used                       = a && input_plays_as_used(a);
      if (used != (b && input_plays_as_used(b)))
         return false;
      if (!used)
         continue;
      if (     a->player  != b->player
            || a->own_hot != b->own_hot)
         return false;
      if (a->own_hot)
         for (h = 0; h < INPUT_PLAYS_AS_HOTKEYS; h++)
            if (     a->hot_key[h]  != b->hot_key[h]
                  || a->hot_axis[h] != b->hot_axis[h])
               return false;
   }
   return true;
}

/* @device at @player as a file's entry after @n, with @t's own
 * hotkeys, or none where @t is NULL; only counted with @conf NULL.
 * Returns the number it took, or @n with all sixteen taken. */
static unsigned input_plays_as_put(config_file_t *conf, unsigned n,
      const char *device, unsigned player, const input_plays_as_entry_t *t)
{
   char key[48];
   if (n >= MAX_USERS)
      return n;
   if (!conf)
      return n + 1;
   snprintf(key, sizeof(key), "input_plays_as_device_%u", n + 1);
   config_set_string(conf, key, device);
   snprintf(key, sizeof(key), "input_plays_as_player_%u", n + 1);
   config_set_uint(conf, key, player);
   if (t)
      input_plays_as_hot_write(conf, t, n + 1);
   return n + 1;
}

/* Each controller whose entries changed, all of them, in the order a
 * start hands them out, so that a load gives each its own; Auto where
 * the entries there are give it something and the session's nothing.
 * One on Auto before another of its model only in @room. Written into
 * @conf, or with it NULL only counted; returns how many. */
static unsigned input_plays_as_changed(config_file_t *conf,
      const input_plays_as_copy_t *copy, unsigned room)
{
   unsigned e, k;
   uint8_t own[MAX_INPUT_DEVICES];
   unsigned n                         = 0;
   const input_plays_as_entry_t *live = copy->entries;

   input_plays_as_owners(copy->entries, copy->claim, copy->unplugged, own);
   for (e = 0; e < MAX_USERS; e++)
   {
      int x[MAX_USERS + MAX_INPUT_DEVICES];
      unsigned m;
      if (     !*live[e].device
            || input_plays_as_nth(live, live[e].device, 0) != (int)e
            || input_plays_as_unchanged(live, copy->claim,
               copy->unplugged, own, live[e].device))
         continue;
      if (!(m = input_plays_as_given(live, copy->claim, copy->unplugged,
                  own, live[e].device, x)))
         n = input_plays_as_put(conf, n, live[e].device, 0, NULL);
      for (k = 0; k < m; k++)
      {
         const input_plays_as_entry_t *t = (x[k] < 0) ? NULL : &live[x[k]];
         if (!t && !room)
            continue;
         if (!t)
            room--;
         n = input_plays_as_put(conf, n, t ? t->device : live[e].device,
               t ? t->player : 0, t);
      }
   }
   for (e = 0; e < MAX_USERS; e++)
      if (     *input_plays_as[e].device
            && input_plays_as_nth(input_plays_as,
               input_plays_as[e].device, 0) == (int)e
            && input_plays_as_nth(live, input_plays_as[e].device, 0) < 0
            && !input_plays_as_unchanged(live, copy->claim,
               copy->unplugged, own, input_plays_as[e].device))
         n = input_plays_as_put(conf, n, input_plays_as[e].device, 0, NULL);
   return n;
}

void input_plays_as_write_changed(void *data,
      const input_plays_as_copy_t *copy)
{
   config_file_t *conf = (config_file_t*)data;

   if (!conf || !copy)
      return;
   /* the room the others leave, counted first */
   input_plays_as_changed(conf, copy,
         MAX_USERS - input_plays_as_changed(NULL, copy, 0));
}

/* Adds an index to devices with the same name,
 * so they can be uniquely identified in the
 * frontend */
static void input_config_reindex_device_names(input_driver_state_t *input_st)
{
   unsigned i, j;
   unsigned name_index;

   /* Reset device name indices */
   for (i = 0; i < MAX_INPUT_DEVICES; i++)
      input_st->input_device_info[i].name_index       = 0;

   /* Scan device names */
   for (i = 0; i < MAX_INPUT_DEVICES; i++)
   {
      const char *device_name = input_config_get_device_name(i);

      /* If current device name is empty, or a non-zero
       * name index has already been assigned, continue
       * to the next device */
      if (
               (!device_name || !*device_name)
            || input_st->input_device_info[i].name_index != 0)
         continue;

      /* > Uniquely named devices have a name index
       *   of 0
       * > Devices with the same name have a name
       *   index starting from 1 */
      name_index = 1;

      /* Loop over all devices following the current
       * selection */
      for (j = i + 1; j < MAX_INPUT_DEVICES; j++)
      {
         const char *next_device_name = input_config_get_device_name(j);

         if (!next_device_name || !*next_device_name)
            continue;

         /* Check if names match */
         if (string_is_equal(device_name, next_device_name))
         {
            /* If this is the first match, set a starting
             * index for the current device selection */
            if (input_st->input_device_info[i].name_index == 0)
               input_st->input_device_info[i].name_index = name_index++;

            /* Set name index for the next device
             * (will keep incrementing as more matches
             *  are found) */
            input_st->input_device_info[j].name_index    = name_index++;
         }
      }
   }

   input_config_retag_devices(input_st);
}

const char *input_config_get_device_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!*input_st->input_device_info[port].name)
      return NULL;
   return input_st->input_device_info[port].name;
}

const char *input_config_get_device_display_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!*input_st->input_device_info[port].display_name)
      return NULL;
   return input_st->input_device_info[port].display_name;
}

const char *input_config_get_device_config_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!*input_st->input_device_info[port].config_name)
      return NULL;
   return input_st->input_device_info[port].config_name;
}

const char *input_config_get_device_joypad_driver(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!*input_st->input_device_info[port].joypad_driver)
      return NULL;
   return input_st->input_device_info[port].joypad_driver;
}

const char *input_config_get_device_phys(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!*input_st->input_device_info[port].phys)
      return NULL;
   return input_st->input_device_info[port].phys;
}

uint16_t input_config_get_device_vid(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].vid;
}

uint16_t input_config_get_device_pid(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].pid;
}

bool input_config_get_device_autoconfigured(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].autoconfigured;
}

unsigned input_config_get_device_name_index(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].name_index;
}

uint32_t input_config_get_device_ident(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].ident;
}

const char *input_config_get_device_ident_tag(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].tag;
}

/* Pads whose tags clash are numbered by identity, not connect order:
 * the hash, then the port path (a serial-less pad's identity), then
 * the slot. */
static bool input_device_ident_before(const input_device_info_t *a,
      unsigned slot_a, const input_device_info_t *b, unsigned slot_b)
{
   int cmp;
   if (a->ident != b->ident)
      return a->ident < b->ident;
   cmp = strcmp(a->phys, b->phys);
   if (cmp)
      return cmp < 0;
   return slot_a < slot_b;
}

uint32_t input_devices_tagged = 0;

/* The longest shown_tag, " [" + a full tag + " #16]", fits: the tag
 * is copied in unchecked by input_config_retag_devices. */
typedef char input_shown_tag_fits[
      (2 + sizeof(((input_device_info_t*)0)->tag) - 1 + sizeof(" #16]")
       <= sizeof(((input_device_info_t*)0)->shown_tag)) ? 1 : -1];

/* Each connected controller's shown_tag, from the names shown and the
 * tags: run as a name, display name, port path or identity changes,
 * never as a row is drawn. */
static void input_config_retag_devices(input_driver_state_t *input_st)
{
   unsigned port;
   uint32_t tagged = 0;

   for (port = 0; port < MAX_INPUT_DEVICES; port++)
   {
      unsigned i;
      const char *shown;
      input_device_info_t *d = &input_st->input_device_info[port];
      unsigned same          = 0;
      unsigned before        = 0;
      unsigned clash         = 0;
      unsigned clash_before  = 0;

      d->shown_tag[0] = '\0';
      if (!*d->name)
         continue;
      /* the name the menus show: a profile can give two names one */
      shown = *d->display_name ? d->display_name : d->name;
      for (i = 0; i < MAX_INPUT_DEVICES; i++)
      {
         const input_device_info_t *o = &input_st->input_device_info[i];
         if (     i == port
               || !*o->name
               || !string_is_equal(
                     *o->display_name ? o->display_name : o->name, shown))
            continue;
         same++;
         if (i < port)
            before++;
         if (*d->tag && string_is_equal(o->tag, d->tag))
         {
            clash++;
            if (input_device_ident_before(o, i, d, port))
               clash_before++;
         }
      }
      if (!same)
         continue;
      if (!*d->tag)
         snprintf(d->shown_tag, sizeof(d->shown_tag), " (#%u)", before + 1);
      else
      {
         /* The tag goes in by hand, not through snprintf()'s %s: GCC at
          * -O0 takes d->tag and d->shown_tag for overlapping (GCC bug
          * 114644). input_shown_tag_fits keeps it within shown_tag. */
         char  *s    = d->shown_tag;
         size_t _len = strlen(d->tag);
         s[0]        = ' ';
         s[1]        = '[';
         memcpy(s + 2, d->tag, _len);
         s          += 2 + _len;
         if (clash)
            snprintf(s, sizeof(d->shown_tag) - (size_t)(s - d->shown_tag),
                  " #%u]", clash_before + 1);
         else
         {
            s[0] = ']';
            s[1] = '\0';
         }
      }
      tagged |= 1u << port;
   }
#ifdef HAVE_MENU
   /* the menu's rows and frame look for presses only while names are
    * shared: told as that starts or ends */
   if (!input_devices_tagged != !tagged)
   {
      input_devices_tagged = tagged;
      menu_driver_pads_alike_changed();
      return;
   }
#endif
   input_devices_tagged = tagged;
}

size_t input_config_get_device_tag(unsigned port, bool slot_shown,
      char *s, size_t len)
{
   const char *tag;
   if (len)
      *s = '\0';
   if (port >= MAX_INPUT_DEVICES)
      return 0;
   tag = input_driver_st.input_device_info[port].shown_tag;
   /* " (#2)": a place among those of the name, the slot's number aside */
   if (!*tag || (slot_shown && tag[1] == '('))
      return 0;
   return strlcpy(s, tag, len);
}

/* TODO/FIXME: This is required by linuxraw_joypad.c
 * and parport_joypad.c. These input drivers should
 * be refactored such that this dubious low-level
 * access is not required */
char *input_config_get_device_name_ptr(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return input_st->input_device_info[port].name;
}

size_t input_config_get_device_name_size(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   return sizeof(input_st->input_device_info[port].name);
}

void input_config_set_device_name(unsigned port, const char *name)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!name || !*name)
      return;

   strlcpy(input_st->input_device_info[port].name, name,
         sizeof(input_st->input_device_info[port].name));
   input_plays_as_gen++;
   /* another controller: what its triggers rest at is learned anew */
   if (port < MAX_USERS)
   {
      input_st->trigger_rest[port]    = 0;
      input_st->trigger_two_way[port] = 0;
   }

   input_config_reindex_device_names(input_st);
}

static uint8_t input_device_deadzone_code(float v)
{
   if (!(v >= 0.0f))
      return 0;
   if (v > 0.95f)
      v = 0.95f;
   return (uint8_t)(v * 100.0f + 0.5f) + 1;
}

void input_config_set_device_deadzones(unsigned port, float stick, float trigger)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (port >= MAX_INPUT_DEVICES)
      return;
   input_st->input_device_info[port].deadzone[0] = input_device_deadzone_code(stick);
   input_st->input_device_info[port].deadzone[1] = input_device_deadzone_code(trigger);
   /* and where the reads look: two bytes a controller, side by side */
   input_st->device_deadzone[port][0] = input_st->input_device_info[port].deadzone[0];
   input_st->device_deadzone[port][1] = input_st->input_device_info[port].deadzone[1];
   input_driver_deadzones_refresh();
}

/* Each user port's deadzones as its reads take them: its controller's
 * own, from that controller's profile, or else the port's. Worked
 * out here, when one of those changes - a controller connected or
 * gone, a port given another controller, a deadzone setting changed, a
 * configuration or an override loaded - so that a read takes one
 * value, as it took the setting, and tests nothing. */
void input_driver_deadzones_refresh(void)
{
   unsigned p;
   input_driver_state_t *input_st = &input_driver_st;
   settings_t *settings           = config_get_ptr();

   if (!settings)
      return;
   for (p = 0; p < MAX_USERS; p++)
   {
      unsigned dev = settings->uints.input_joypad_index[p];
      unsigned k;
      /* the outer deadzone and the anti-deadzone, for the sticks: read
       * only where a stick is shaped at all */
      input_st->stick_outer[p] = settings->floats.input_player_analog_outer_deadzone[p];
      input_st->stick_anti[p]  = settings->floats.input_player_analog_anti_deadzone[p];
      if (!(input_st->stick_outer[p] >= 0.0f && input_st->stick_outer[p] <= 0.5f))
         input_st->stick_outer[p] = 0.0f;
      if (!(input_st->stick_anti[p] >= 0.0f && input_st->stick_anti[p] <= 0.9f))
         input_st->stick_anti[p] = 0.0f;
      input_st->stick_curve[p] = settings->floats.input_player_analog_response_curve[p];
      if (!(input_st->stick_curve[p] >= 0.5f && input_st->stick_curve[p] <= 3.0f))
         input_st->stick_curve[p] = 1.0f;
      for (k = 0; k < 2; k++)
      {
         uint8_t code = (dev < MAX_INPUT_DEVICES) ? input_st->device_deadzone[dev][k] : 0;
         input_st->port_deadzone[p][k] = code ? (float)(code - 1) * 0.01f
               : (k ? settings->floats.input_player_analog_trigger_deadzone[p]
                    : settings->floats.input_player_analog_deadzone[p]);
         /* a stick shaped only by the outer or the anti deadzone: a
          * deadzone of a millionth, to take it through the shaping */
         if (     k == 0 && !input_st->port_deadzone[p][0]
               && (     input_st->stick_outer[p] || input_st->stick_anti[p]
                     || input_st->stick_curve[p] != 1.0f))
            input_st->port_deadzone[p][0] = 0.000001f;
      }
   }
}

float input_config_get_device_deadzone(unsigned port, unsigned which)
{
   uint8_t code;
   if (port >= MAX_INPUT_DEVICES || which > 1)
      return -1.0f;
   code = input_driver_st.input_device_info[port].deadzone[which];
   return code ? (float)(code - 1) * 0.01f : -1.0f;
}

void input_config_set_device_display_name(unsigned port, const char *name)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (name && *name)
   {
      input_device_info_t *device = &input_st->input_device_info[port];
      if (!string_is_equal(device->display_name, name))
      {
         strlcpy(device->display_name, name, sizeof(device->display_name));
         input_plays_as_gen++;
      }
      input_config_retag_devices(input_st);
   }
}

void input_config_set_device_config_name(unsigned port, const char *name)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (name && *name)
      strlcpy(input_st->input_device_info[port].config_name, name,
            sizeof(input_st->input_device_info[port].config_name));
}

void input_config_set_device_joypad_driver(unsigned port, const char *driver)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (driver && *driver)
      strlcpy(input_st->input_device_info[port].joypad_driver, driver,
            sizeof(input_st->input_device_info[port].joypad_driver));
}

void input_config_set_device_phys(unsigned port, const char *phys)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (phys && *phys)
      strlcpy(input_st->input_device_info[port].phys, phys,
            sizeof(input_st->input_device_info[port].phys));
   else
      input_st->input_device_info[port].phys[0] = '\0';
   input_config_retag_devices(input_st);
}

void input_config_set_device_ident(unsigned port, uint32_t ident,
      const char *tag)
{
   input_driver_state_t *input_st          = &input_driver_st;
   input_st->input_device_info[port].ident = ident;
   strlcpy(input_st->input_device_info[port].tag, tag ? tag : "",
         sizeof(input_st->input_device_info[port].tag));
   input_config_retag_devices(input_st);
}

void input_config_set_device_vid(unsigned port, uint16_t vid)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (input_st->input_device_info[port].vid != vid)
   {
      input_st->input_device_info[port].vid = vid;
      input_plays_as_gen++;
   }
}

void input_config_set_device_pid(unsigned port, uint16_t pid)
{
   input_driver_state_t *input_st        = &input_driver_st;
   input_st->input_device_info[port].pid = pid;
}

void input_config_set_device_autoconfigured(unsigned port, bool autoconfigured)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->input_device_info[port].autoconfigured = autoconfigured;
}

void input_config_set_device_name_index(unsigned port, unsigned name_index)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->input_device_info[port].name_index = name_index;
}

void input_config_clear_device_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->input_device_info[port].name[0] = '\0';
   input_plays_as_gen++;
   input_config_reindex_device_names(input_st);
}

void input_config_clear_device_display_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (*input_st->input_device_info[port].display_name)
   {
      input_st->input_device_info[port].display_name[0] = '\0';
      input_plays_as_gen++;
   }
   input_config_retag_devices(input_st);
}

void input_config_clear_device_config_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->input_device_info[port].config_name[0] = '\0';
}

void input_config_clear_device_joypad_driver(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_st->input_device_info[port].joypad_driver[0] = '\0';
}

const char *input_config_get_mouse_display_name(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (!*input_st->input_mouse_info[port].display_name)
      return NULL;
   return input_st->input_mouse_info[port].display_name;
}

/* Filter into the driver's record. Leave it alone for an empty name. */
static bool input_device_display_name_ascii(char *dst, size_t size,
      const char *name)
{
   size_t len = 0;
   if (!name)
      return false;
   for (; *name && len + 1 < size; name++)
   {
      unsigned char c = (unsigned char)*name;
      if (c >= 0x20 && c < 0x7f && (len || c != ' '))
         dst[len++] = (char)c;
   }
   if (!len)
      return false;
   while (len && dst[len - 1] == ' ')
      len--;
   dst[len] = '\0';
   return true;
}

void input_config_set_mouse_display_name(unsigned port, const char *name)
{
   if (port < MAX_INPUT_DEVICES)
   {
      input_mouse_info_t *info = &input_driver_st.input_mouse_info[port];
      input_device_display_name_ascii(info->display_name,
            sizeof(info->display_name), name);
   }
}

void input_config_clear_mouse_info(void)
{
   unsigned i;
   for (i = 0; i < MAX_INPUT_DEVICES; i++)
   {
      input_mouse_info_t *info = &input_driver_st.input_mouse_info[i];
      info->display_name[0] = '\0';
      info->device[0]       = '\0';
      info->vid             = 0;
      info->pid             = 0;
      info->hidden          = false;
   }
}

void input_config_set_mouse_device(unsigned idx, const char *device,
      uint16_t vid, uint16_t pid, bool hidden)
{
   input_mouse_info_t *info;
   if (idx >= MAX_INPUT_DEVICES)
      return;
   info         = &input_driver_st.input_mouse_info[idx];
   strlcpy(info->device, device ? device : "", sizeof(info->device));
   info->vid    = vid;
   info->pid    = pid;
   info->hidden = hidden;
}

const input_mouse_info_t *input_config_get_mouse_info(void)
{
   return input_driver_st.input_mouse_info;
}

bool input_config_mouse_offered(unsigned idx)
{
   unsigned i;
   const input_mouse_info_t *info = input_driver_st.input_mouse_info;

   if (idx >= MAX_INPUT_DEVICES)
      return false;
   if (*info[idx].display_name && !info[idx].hidden)
      return true;
   for (i = 0; i < MAX_INPUT_DEVICES; i++)
      if (*info[i].display_name && !info[i].hidden)
         return false; /* there are mice listed, and this is not one */
   return true;
}

uint16_t input_config_get_mouse_vid(unsigned idx)
{
   return (idx < MAX_INPUT_DEVICES)
      ? input_driver_st.input_mouse_info[idx].vid : 0;
}

uint16_t input_config_get_mouse_pid(unsigned idx)
{
   return (idx < MAX_INPUT_DEVICES)
      ? input_driver_st.input_mouse_info[idx].pid : 0;
}

void input_config_clear_keyboard_display_names(void)
{
   unsigned i;
   input_driver_state_t *input_st = &input_driver_st;
   for (i = 0; i < MAX_INPUT_DEVICES; i++)
   {
      input_st->input_keyboard_info[i].display_name[0] = '\0';
      input_st->input_keyboard_info[i].vid             = 0;
      input_st->input_keyboard_info[i].pid             = 0;
   }
}

void input_config_set_keyboard_ids(unsigned idx, uint16_t vid, uint16_t pid)
{
   if (idx >= MAX_INPUT_DEVICES)
      return;
   input_driver_st.input_keyboard_info[idx].vid = vid;
   input_driver_st.input_keyboard_info[idx].pid = pid;
}

uint16_t input_config_get_keyboard_vid(unsigned idx)
{
   return (idx < MAX_INPUT_DEVICES)
      ? input_driver_st.input_keyboard_info[idx].vid : 0;
}

uint16_t input_config_get_keyboard_pid(unsigned idx)
{
   return (idx < MAX_INPUT_DEVICES)
      ? input_driver_st.input_keyboard_info[idx].pid : 0;
}

void input_config_set_keyboard_display_name(unsigned idx, const char *name)
{
   input_keyboard_info_t *info;
   if (idx >= MAX_INPUT_DEVICES)
      return;

   info = &input_driver_st.input_keyboard_info[idx];
   /* a keyboard with no name is still a keyboard */
   if (!input_device_display_name_ascii(info->display_name,
            sizeof(info->display_name), name))
      strlcpy(info->display_name, "N/A", sizeof(info->display_name));
}

const char *input_config_get_keyboard_display_name(unsigned idx)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (     idx >= MAX_INPUT_DEVICES
         || !*input_st->input_keyboard_info[idx].display_name)
      return NULL;
   return input_st->input_keyboard_info[idx].display_name;
}

void input_keyboard_mapping_bits(unsigned mode, unsigned key)
{
   input_driver_state_t *input_st = &input_driver_st;
   switch (mode)
   {
      case 0:
         BIT512_CLEAR_PTR(&input_st->keyboard_mapping_bits, key);
         break;
      case 1:
         BIT512_SET_PTR(&input_st->keyboard_mapping_bits, key);
         break;
      default:
         break;
   }
}

void config_read_keybinds_conf(void *data)
{
   unsigned i;
   uint32_t named;
   bool names                  = false;
   config_file_t *conf         = (config_file_t*)data;
   bool key_store[RETROK_LAST] = {0};

   if (!conf)
      return;

   named = input_config_users_named(conf, &names);

   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned j;

      for (j = 0; input_config_bind_map_get_valid(j); j++)
      {
         char key[64];
         size_t _len = 0;
         const struct input_bind_map *map = INPUT_CONFIG_BIND_MAP_GET(j);
         /* worked on aside, and written if the file changes it: a
          * user the file says nothing about keeps the shared row */
         struct retro_keybind now = input_config_binds[i][j];

         /* The hotkeys are the first user's */
         if (!RETRO_KEYBIND_VALID(&now) || !map->base || (map->meta && i))
            continue;

         /* Clear old mapping bit unless just recently set */
         if (!key_store[RETRO_KEYBIND_KEY(&now)])
            input_keyboard_mapping_bits(0, RETRO_KEYBIND_KEY(&now));

         if (     (named & ((uint32_t)1 << i))
               && (_len = input_config_bind_key(key, sizeof(key), i, j)))
         {
            struct input_bind_label got = { NULL, NULL };
            input_config_read_bind(conf, key, _len, sizeof(key), &now,
                  names ? &got : NULL);
            if (got.joykey || got.joyaxis)
               input_config_bind_names_take(i, j, &got);
            if (memcmp(&now, &input_config_binds[i][j], sizeof(now)))
               *input_config_bind_edit(i, j) = now;
         }

         /* Store new mapping bit and remember it for a while
          * so that next clear leaves the new key alone */
         input_keyboard_mapping_bits(1, RETRO_KEYBIND_KEY(&now));
         key_store[RETRO_KEYBIND_KEY(&now)] = true;
      }
   }
   /* binds read from a file are binds changed */
   input_config_binds_changed();
}

#ifdef HAVE_COMMAND
static void input_driver_command_config(settings_t *settings,
      char *s, size_t len)
{
   snprintf(s, len, "%d|%d|%u|%s|%d|%u|%s|%s",
         settings->bools.stdin_cmd_enable,
         settings->bools.network_cmd_enable,
         settings->uints.network_cmd_port,
         settings->arrays.network_cmd_bind_address,
         settings->bools.mcp_server_enable,
         settings->uints.mcp_server_port,
         settings->arrays.mcp_server_bind_address,
         settings->arrays.mcp_server_token);
}

void input_driver_refresh_command(input_driver_state_t *input_st,
      settings_t *settings)
{
   char config[sizeof(input_st->command_config)];
   input_driver_command_config(settings, config, sizeof(config));
   if (*input_st->command_config
         && string_is_equal(config, input_st->command_config))
      return;
   input_driver_deinit_command(input_st);
   input_driver_init_command(input_st, settings);
}

void input_driver_init_command(input_driver_state_t *input_st,
      settings_t *settings)
{
   bool started                      = true;
#ifdef HAVE_STDIN_CMD
   bool input_stdin_cmd_enable       = settings->bools.stdin_cmd_enable;

#ifdef HAVE_MCP
   /* --mcp-stdio has stdin */
   if (command_mcp_stdio_claimed())
      input_stdin_cmd_enable = false;
#endif
   if (input_stdin_cmd_enable)
   {
      input_driver_state_t *input_st = &input_driver_st;
      const input_driver_t *input    = (const input_driver_t*)
	      input_st->current_driver;
      bool grab_stdin                = input->grab_stdin
         && input->grab_stdin(input_st->current_data);
      if (grab_stdin)
      {
         RARCH_WARN("stdin command interface is desired, "
               "but input driver has already claimed stdin.\n"
               "Cannot use this command interface.\n");
      }
      else
      {
         input_st->command[0] = command_stdin_new();
         if (!input_st->command[0])
         {
            RARCH_ERR("Failed to initialize the stdin command interface.\n");
            started = false;
         }
      }
   }
#endif

#ifdef HAVE_MCP
   /* in the slot the stdin interface, which it replaces, would take */
   if (     command_mcp_stdio_claimed()
         && !(input_st->command[0] = command_mcp_stdio_new()))
   {
      RARCH_ERR("[MCP] Failed to start the MCP server on stdio.\n");
      started = false;
   }
#endif

   /* Initialize the network command interface */
#ifdef HAVE_NETWORK_CMD
   {
      bool input_network_cmd_enable = settings->bools.network_cmd_enable;
      if (input_network_cmd_enable)
      {
         unsigned network_cmd_port  = settings->uints.network_cmd_port;
         if (!(input_st->command[1] = command_network_new(network_cmd_port,
                     settings->arrays.network_cmd_bind_address)))
         {
            RARCH_ERR("Failed to initialize the network command interface.\n");
            started = false;
         }
      }
   }
#endif

#ifdef HAVE_MCP
   /* The MCP server. A token is required; the first start makes one,
    * kept in the configuration (sealed by the keychain) for the user
    * to give the client. Without a random source it must be set by
    * hand. */
   if (settings->bools.mcp_server_enable)
   {
      char *token = settings->arrays.mcp_server_token;
#ifdef HAVE_CRYPTO
      if (!*token)
      {
         uint8_t  raw[24];
         unsigned i;
         if (crypto_random_bytes(raw, sizeof(raw)) == 0)
         {
            for (i = 0; i < sizeof(raw); i++)
               snprintf(token + 2 * i, 3, "%02x", raw[i]);
            /* still owed on exit where the save below is refused
             * (overrides active, no config path) */
            settings->flags |= SETTINGS_FLG_MODIFIED;
#ifdef HAVE_CONFIGFILE
            /* now, or a later launch makes another */
            if (!path_is_empty(RARCH_PATH_CONFIG))
               config_save_file(path_get(RARCH_PATH_CONFIG));
#endif
         }
         crypto_memzero(raw, sizeof(raw));
      }
#endif
      if (!*token)
         RARCH_ERR("[MCP] Set mcp_server_token to start the MCP server.\n");
      else if (!(input_st->command[3] = command_mcp_new(
                  (uint16_t)settings->uints.mcp_server_port,
                  settings->arrays.mcp_server_bind_address, token)))
      {
         /* on screen too: a client talking to another RetroArch on
          * that port would otherwise never know */
         char msg[256];
         const char *addr = settings->arrays.mcp_server_bind_address;
         size_t _len      = (size_t)snprintf(msg, sizeof(msg),
               msg_hash_to_str(MSG_MCP_SERVER_NOT_LISTENING),
               *addr ? addr : "127.0.0.1",
               settings->uints.mcp_server_port);
         RARCH_ERR("[MCP] Failed to start the MCP server.\n");
         if (_len >= sizeof(msg))
            _len = sizeof(msg) - 1;
         runloop_msg_queue_push(msg, _len, 1, 300, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         started = false;
      }
   }
#endif

#if defined(HAVE_LAKKA)
   if (!(input_st->command[2] = command_uds_new()))
   {
      RARCH_ERR("Failed to initialize the UDS command interface.\n");
      started = false;
   }
#elif defined(__EMSCRIPTEN__)
   if (!(input_st->command[2] = command_emscripten_new()))
   {
      RARCH_ERR("Failed to initialize the emscripten command interface.\n");
      started = false;
   }
#endif

   /* after the MCP token is made, if it was; an interface that failed
    * (its port taken, say) is tried again at the next content load */
   if (started)
      input_driver_command_config(settings, input_st->command_config,
            sizeof(input_st->command_config));

}

unsigned input_driver_command_generation(void)
{
   return input_driver_st.command_generation;
}

void input_driver_deinit_command(input_driver_state_t *input_st)
{
   int i;
   for (i = 0; i < (int)ARRAY_SIZE(input_st->command); i++)
   {
      if (input_st->command[i])
         input_st->command[i]->destroy(
            input_st->command[i]);
      input_st->command_generation++;

      input_st->command[i] = NULL;
    }
   input_st->command_config[0] = '\0';
   input_driver_command_release(MAX_USERS);
}
#endif

void input_game_focus_free(void)
{
   input_game_focus_state_t *game_focus_st = &input_driver_st.game_focus_state;

   /* Ensure that game focus mode is disabled */
   if (game_focus_st->enabled)
   {
      enum input_game_focus_cmd_type game_focus_cmd = GAME_FOCUS_CMD_OFF;
      command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &game_focus_cmd);
   }

   game_focus_st->enabled        = false;
   game_focus_st->core_requested = false;
}

#ifdef HAVE_OVERLAY
static bool overlay_editor_suspended;

static void input_overlay_enable_(bool enable)
{
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t *ol            = input_st->overlay_ptr;
   float opacity                  = (ol && (ol->flags & INPUT_OVERLAY_IS_OSK))
      ? settings->floats.input_osk_overlay_opacity
      : settings->floats.input_overlay_opacity;
   bool auto_rotate               = settings->bools.input_overlay_auto_rotate;
   bool hide_mouse_cursor         = !input_remote_pad_active()
         && !settings->bools.input_overlay_show_mouse_cursor
         && settings->bools.video_fullscreen;

   if (!ol)
      return;

   if (enable && !overlay_editor_suspended)
   {
      /* Set video interface */
      if (     !video_driver_get_overlay_interface(&ol->iface, &ol->iface_data)
            || !ol->iface)
      {
         RARCH_ERR("[Input] Overlay interface is not present in video driver.\n");
         ol->flags &= ~INPUT_OVERLAY_ALIVE;
         return;
      }

      /* Load last-active overlay */
      ol->flags &= ~INPUT_OVERLAY_TEXTURES_DECLINED;
      input_overlay_load_active(ol, opacity);

      /* Adjust to current settings */
      command_event(CMD_EVENT_OVERLAY_SET_SCALE_FACTOR, NULL);

      if (auto_rotate)
      {
         input_overlay_auto_rotate_(
               video_driver_get_output_dims(), true, ol);
      }

      /* Enable */
      if (ol->iface->enable)
         ol->iface->enable(ol->iface_data, true);

      ol->flags |= (INPUT_OVERLAY_ENABLE | INPUT_OVERLAY_BLOCKED);

      if (hide_mouse_cursor)
         video_driver_show_mouse(false);
   }
   else
   {
      /* Disable and clear input state */
      ol->flags       &= ~INPUT_OVERLAY_ENABLE;
      input_st->flags &= ~INP_FLAG_BLOCK_POINTER_INPUT;

      if (ol->iface && ol->iface->enable)
         ol->iface->enable(ol->iface_data, false);
      /* The pack's textures stay: the driver they were made on is
       * still here, and a pack that comes back from the cache shows
       * its pages without an upload. Only the video teardown unloads
       * them (input_overlay_video_teardown), the driver still there. */
      ol->iface = NULL;

      input_overlay_reset_travel(ol->active);
      memset(ol->overlay_states, 0, sizeof(ol->overlay_states));
      if (ol->builtin_keyboard)
         ol->keyboard_locks = RETROKMOD_NUMLOCK;
      ol->edit_repeat_key = 0;
      memset(&ol->chord, 0, sizeof(ol->chord));
      memset(&ol->pointer_state, 0, sizeof(input_overlay_pointer_state_t));
   }
}

/* The video side reads the active overlay's viewport override from a
 * copy (video_driver_update_viewport() may run on the threaded video
 * worker, and the overlay is freed and replaced here); refreshed
 * whenever overlay_ptr or the overlay it shows changes. */
static void input_overlay_viewport_publish(void)
{
   input_overlay_t *ol = input_driver_st.overlay_ptr;
   video_driver_set_overlay_viewport(ol ? ol->active : NULL);
}

static void input_overlay_deinit(void)
{
   input_overlay_free(input_driver_st.overlay_ptr);
   input_driver_st.overlay_ptr = NULL;
   input_overlay_viewport_publish();

   input_overlay_free(input_driver_st.overlay_cache_ptr);
   input_driver_st.overlay_cache_ptr = NULL;

   input_driver_st.flags &= ~INP_FLAG_BLOCK_POINTER_INPUT;
}

static void input_overlay_move_to_cache(void)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t      *ol       = input_st->overlay_ptr;

   if (!ol)
      return;

   /* Free existing cache */
   input_overlay_free(input_driver_st.overlay_cache_ptr);

   /* Disable current overlay */
   input_overlay_enable_(false);

   /* Move to cache */
   input_st->overlay_cache_ptr = ol;
   input_st->overlay_ptr       = NULL;
   input_overlay_viewport_publish();
}

static void input_overlay_swap_with_cached(void)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t      *ol;

   /* Disable current overlay */
   input_overlay_enable_(false);

   /* Swap with cached */
   ol                          = input_st->overlay_cache_ptr;
   input_st->overlay_cache_ptr = input_st->overlay_ptr;
   input_st->overlay_ptr       = ol;
   input_overlay_viewport_publish();

   /* Enable and update to current settings */
   input_overlay_enable_(true);
}

void input_overlay_unload(void)
{
   bool input_overlay_enable   = config_get_ptr()->bools.input_overlay_enable;
   runloop_state_t *runloop_st = runloop_state_get_ptr();

   /* Free if overlays disabled or initing/deiniting core */
   if (     !input_overlay_enable
         || !runloop_is_inited()
         ||  (runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED))
      input_overlay_deinit();
   else
      input_overlay_move_to_cache();
}

void input_overlay_leds_enable(bool enable)
{
   input_driver_state_t *input_st = &input_driver_st;

   input_st->overlay_leds_lit = 0;
   if (enable)
      input_st->flags |=  INP_FLAG_OVERLAY_LEDS;
   else
      input_st->flags &= ~INP_FLAG_OVERLAY_LEDS;

   if (input_st->overlay_ptr && input_st->overlay_ptr->active)
   {
      settings_t *settings = config_get_ptr();
      input_overlay_set_alpha_mod(input_st->overlay_ptr,
            (input_st->overlay_ptr->flags & INPUT_OVERLAY_IS_OSK)
            ? settings->floats.input_osk_overlay_opacity
            : settings->floats.input_overlay_opacity);
   }
}

void input_overlay_set_led(int led, bool lit)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t      *ol       = input_st->overlay_ptr;
   uint32_t              was      = input_st->overlay_leds_lit;

   /* The LED number is the core's (retro_led_interface), with no range
    * of its own. */
   if (led < 0 || led >= MAX_LEDS)
      return;

   if (lit)
      input_st->overlay_leds_lit |=  (1u << led);
   else
      input_st->overlay_leds_lit &= ~(1u << led);

   /* A light going out is shown at once; one coming on shows at the
    * next poll's alpha pass, as every other image does. */
   if (     ol && ol->active
         && input_st->overlay_leds_lit != was)
      input_overlay_hide_leds(ol, input_st->overlay_leds_lit,
            input_overlay_led_map(ol));
}

static bool input_overlay_want_hidden(void)
{
   settings_t *settings = config_get_ptr();
   bool hide            = false;
   if (overlay_editor_suspended)
      return true;
   if (input_remote_pad_active())
      return false;

#ifdef HAVE_MENU
   if (settings->bools.input_overlay_hide_in_menu)
      hide = (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
#endif
   if (settings->bools.input_overlay_hide_when_gamepad_connected
         && !settings->bools.input_overlay_pointer_enable)
      hide = hide || (input_config_get_device_name(0) != NULL);

   return hide;
}

void input_overlay_editor_suspend(bool suspend)
{
   if (suspend == overlay_editor_suspended)
      return;
   overlay_editor_suspended = suspend;
   if (suspend)
   {
      /* Polling and viewport publication both consume overlay_ptr.
       * Park the pack with its textures kept, as for hiding in the menu. */
      if (input_driver_st.overlay_ptr)
         input_overlay_move_to_cache();
   }
   else if (!(runloop_state_get_ptr()->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
         && config_get_ptr()->bools.input_overlay_enable && !input_overlay_want_hidden())
      input_overlay_init();
}

/* The RetroPad buttons of @bits that only the overlay holds, when the
 * overlay has a menu button of its own: those do not count towards the
 * menu's combination. Read in place, a word at a time. */
uint16_t input_overlay_menu_combo_only(const input_bits_t *bits)
{
   size_t d;
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t *ol            = input_st->overlay_ptr;
   uint16_t only;

   if (!ol || !ol->active)
      return 0;
   /* the buttons the overlay alone holds */
   only = (uint16_t)(bits->data[0]
         & INPUT_OVERLAY_ST(ol)->buttons.data[0]
         & ~(uint32_t)input_st->system_buttons_not_overlay);
   if (!only)
      return 0;
   /* (looked for only now, with such a button held) */
   for (d = 0; d < ol->active->size; d++)
      if (BIT256_GET(ol->active->descs[d].button_mask, RARCH_MENU_TOGGLE))
         return only;
   return 0;
}

void input_driver_menu_combo_source_gate(input_bits_t *bits)
{
   bits->data[0] &= ~(uint32_t)input_overlay_menu_combo_only(bits);
}

void input_overlay_check_mouse_cursor(void)
{
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t *ol            = input_st->overlay_ptr;

   if (ol && (ol->flags & INPUT_OVERLAY_ENABLE))
   {
      if (config_get_ptr()->bools.input_overlay_show_mouse_cursor)
         video_driver_show_mouse(true);
      else if (input_st->flags & INP_FLAG_GRAB_MOUSE_STATE)
         video_driver_show_mouse(false);
   }
}

static void input_overlay_loaded_move_images(input_overlay_t *ol,
      struct overlay_loaded_image *image_list)
{
   size_t i;
#ifdef HAVE_RPNG
   size_t image_count = ol->num_images;
   bool animated = false;
#endif

   ol->images = (struct texture_image**)malloc(ol->num_images * sizeof(struct texture_image *));

   if (!ol->images)
   {
      for (i = 0; i < ol->num_images; i++)
         image_texture_free(image_list[i].image);
      ol->num_images = 0;
      RARCH_ERR("[Overlay] Couldn't allocate images array.\n");
   }

   for (i = 0; i < ol->num_images; i++)
   {
      ol->images[i] = image_list[i].image;
#ifdef HAVE_RPNG
      if (image_list[i].anim.data)
         animated = true;
#endif
   }

#ifdef HAVE_RPNG
   /* The animated images' file bytes, and a stream over each: the
    * pack owns both from here, and frees them with the images. A
    * pack with no animation allocates nothing. */
   {
      if (ol->images && !animated)
         return;
      if (     ol->images
            && (ol->anim_data = (void**)calloc(ol->num_images,
                  3 * sizeof(void*) + sizeof(uint32_t*) + 4 * sizeof(uint8_t))))
      {
         /* Keep the pointer arrays together before the byte arrays. */
         size_t n = ol->num_images;
         ol->anim_stream         = ol->anim_data + n;
         ol->anim_player         = ol->anim_stream + n;
         ol->anim_2frame_pix     = (uint32_t**)(ol->anim_player + n);
         ol->anim_resend         = (uint8_t*)(ol->anim_2frame_pix + n);
         ol->anim_2frame         = ol->anim_resend + n;
         ol->anim_2frame_pressed = ol->anim_2frame + n;
         ol->anim_2frame_cur     = ol->anim_2frame_pressed + n;

         for (i = 0; i < ol->num_images; i++)
         {
            overlay_anim_src_t *src =
               &image_list[i].anim;
            if (!src->data)
               continue;
            ol->anim_data[i]   = src->data;
            src->data          = NULL;
            ol->anim_stream[i] = rpng_apng_stream_open(
                  (const uint8_t*)ol->anim_data[i], src->len);
            if (ol->anim_stream[i])
            {
               rpng_apng_stream_t *st = (rpng_apng_stream_t*)ol->anim_stream[i];
               unsigned w             = 0;
               unsigned h             = 0;
               int num_frames         = 0;
               rpng_apng_stream_set_argb(st,
                     ol->images[i]->supports_rgba ? 0 : 1);
               rpng_apng_stream_get_info(st, &w, &h, &num_frames, NULL);
               /* A two-frame APNG is an unpressed/pressed pair. Both
                * frames are composed here, once: the second depends
                * on the first, so composing on demand would decode
                * both on every press. Where every frame replaces the
                * canvas the stream decodes each straight into its
                * place in the stack. A pair needs neither the stream
                * nor the file again; anything that goes wrong leaves
                * it an ordinary looping animation. */
               if (     num_frames == 2
                     && w == ol->images[i]->width
                     && h == ol->images[i]->height)
               {
                  size_t frame_len = (size_t)w * h;
                  uint32_t *pix    = (uint32_t*)malloc((size_t)w
                        * INPUT_OVERLAY_2FRAME_ROWS(h) * sizeof(uint32_t));
                  /* stacked: the frame, its last row, the next
                   * frame's first row, the next frame */
                  uint32_t *next   = pix ? pix + frame_len + 2 * w : NULL;
                  const uint32_t *frame;
                  int duration_ms  = 0;

                  if (pix)
                     rpng_apng_stream_set_output_stride(st, pix, w);
                  if (     pix
                        && (frame = rpng_apng_stream_next(st, &duration_ms)))
                  {
                     if (frame != pix)
                        memcpy(pix, frame, frame_len * sizeof(uint32_t));
                     rpng_apng_stream_set_output_stride(st, next, w);
                     if ((frame = rpng_apng_stream_next(st, &duration_ms)))
                     {
                        if (frame != next)
                           memcpy(next, frame, frame_len * sizeof(uint32_t));
                        /* the shared rows, from within the stack */
                        memmove(pix + frame_len, pix + frame_len - w,
                              w * sizeof(uint32_t));
                        memmove(pix + frame_len + w, next,
                              w * sizeof(uint32_t));
                        ol->anim_2frame_pix[i] = pix;
                        ol->anim_2frame[i]     = INPUT_OVERLAY_2FRAME_PAIR;
                        pix                    = NULL;
                     }
                  }
                  free(pix);
                  if (ol->anim_2frame[i])
                  {
                     rpng_apng_stream_close(st);
                     free(ol->anim_data[i]);
                     ol->anim_stream[i] = NULL;
                     ol->anim_data[i]   = NULL;
                  }
                  else
                  {
                     rpng_apng_stream_set_output_stride(st, NULL, 0);
                     rpng_apng_stream_rewind(st);
                  }
               }
               ol->flags |= ol->anim_2frame[i]
                     ? INPUT_OVERLAY_HAS_PAIRS : INPUT_OVERLAY_HAS_LOOPS;
            }
         }
         return;
      }
   }

   /* Allocation failed before the file bytes could transfer. */
   for (i = 0; i < image_count; i++)
   {
      free(image_list[i].anim.data);
   }
#endif
}

/* A second save or reset can supersede an in-flight load of the same
 * path. A load started before that reload cannot install its textures. */
static uintptr_t input_overlay_load_generation;

static void input_overlay_discard_load(overlay_task_data_t *data)
{
   size_t i;
   if (data->image_list)
   {
      for (i = 0; i < data->image_count; i++)
      {
         image_texture_free(data->image_list[i].image);
         free(data->image_list[i].anim.data);
      }
      free(data->image_list);
      data->image_list = NULL;
   }
   for (i = 0; i < data->size; i++)
      input_overlay_free_overlay(&data->overlays[i]);
   free(data->overlays);
   free(data->overlay_path);
   config_file_free(data->editable_conf);
   free(data);
}

/* task_data = overlay_task_data_t* */
static void input_overlay_loaded(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
#ifdef HAVE_MENU
   uint16_t overlay_types;
   bool is_osk;
#endif
   overlay_task_data_t  *data     = (overlay_task_data_t*)task_data;
   input_overlay_t      *ol       = NULL;
   input_driver_state_t *input_st = &input_driver_st;
   bool enable_overlay            = !input_overlay_want_hidden()
         && (input_remote_pad_active() || config_get_ptr()->bools.input_overlay_enable);

   if (!data)
      return;
   if (err || (uintptr_t)user_data != input_overlay_load_generation
         || !(ol = (input_overlay_t*)calloc(1, sizeof(*ol))))
   {
      input_overlay_discard_load(data);
      return;
   }
   ol->overlays    = data->overlays;
   ol->size        = data->size;
   ol->active      = data->active;
   ol->path        = data->overlay_path;
   ol->builtin_keyboard = overlay_builtin_keyboard_find(ol->path) != NULL;
   if (ol->builtin_keyboard)
   {
      ol->button_style = data->button_style;
      ol->keyboard_theme = (data->flags & OVERLAY_LOADER_THEME_MASK)
            >> OVERLAY_LOADER_THEME_SHIFT;
      ol->one_handed = string_is_equal(ol->path, OVERLAY_V2_OSK_ONE_HANDED);
      ol->keyboard_locks = RETROKMOD_NUMLOCK;
   }
   ol->editable_conf = data->editable_conf;
   ol->num_images  = data->image_count;
   ol->next_index  = (unsigned)((ol->index + 1) % ol->size);
   ol->flags      |= INPUT_OVERLAY_ALIVE;
   if (data->flags & OVERLAY_LOADER_IS_OSK)
      ol->flags   |= INPUT_OVERLAY_IS_OSK;
   if (data->flags & OVERLAY_LOADER_HAS_LEDS)
      ol->flags   |= INPUT_OVERLAY_HAS_LEDS;
   if (data->flags & OVERLAY_LOADER_NO_ANIM)
      ol->flags   |= INPUT_OVERLAY_NO_ANIM;

   /* One block for the sent alphas and the pass's scratch, sized for
    * the page with the most images. Without it every alpha is set
    * every pass, as before. */
   {
      size_t i, cap = 0;
      for (i = 0; i < ol->size; i++)
         if (ol->overlays[i].load_images_size > cap)
            cap = ol->overlays[i].load_images_size;
      if (cap && (ol->alpha_sent = (float*)malloc(2 * cap * sizeof(float))))
      {
         ol->alpha_want = ol->alpha_sent + cap;
         ol->alpha_cap  = cap;
         input_overlay_alpha_forget(ol);
      }
   }
#ifdef HAVE_MENU
   overlay_types   = data->overlay_types;
   is_osk          = (ol->flags & INPUT_OVERLAY_IS_OSK) != 0;
#endif

   if (ol->num_images > 0)
      input_overlay_loaded_move_images(ol, data->image_list);
   free(data->image_list);
   data->image_list = NULL;

   free(data);

   /* Due to the asynchronous nature of overlay loading
    * it is possible for overlay_ptr to be non-NULL here
    * > Ensure it is free()'d before assigning new pointer */
   if (input_st->overlay_ptr)
      input_overlay_free(input_st->overlay_ptr);
   input_st->overlay_ptr = ol;
   input_overlay_viewport_publish();

   /* Enable or disable the overlay */
   input_overlay_enable_(enable_overlay);

   /* Abort if enable failed */
   if (!(ol->flags & INPUT_OVERLAY_ALIVE))
   {
      input_st->overlay_ptr = NULL;
      input_overlay_viewport_publish();
      input_overlay_free(ol);
      return;
   }

   /* Cache or free if hidden */
   if (!enable_overlay)
      input_overlay_unload();

   /* Soft-hide when gamepad connected but pointer input enabled */
   {
      settings_t *settings = config_get_ptr();
      if (enable_overlay && !input_remote_pad_active()
            && settings->bools.input_overlay_hide_when_gamepad_connected
            && settings->bools.input_overlay_pointer_enable
            && input_config_get_device_name(0) != NULL)
         ol->flags |= INPUT_OVERLAY_GAMEPAD_HIDDEN;
   }

   input_overlay_set_eightway_diagonal_sensitivity();

   /* Trigger viewport recalculation - overlay may have viewport override */
   command_event(CMD_EVENT_VIDEO_SET_ASPECT_RATIO, NULL);

#ifdef HAVE_MENU
   /* Update menu entries if this is the main overlay */
   if (!is_osk)
   {
      struct menu_state *menu_st = menu_state_get_ptr();

      if (menu_st->overlay_types != overlay_types)
      {
         menu_st->overlay_types = overlay_types;
         menu_st->flags        |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
   }
#endif
}

#define SYSTEM_OVERLAY_DIR "gamepads/Named_Overlays"

#include "overlay_assignment.h"

struct overlay_assignment_context
{
   const char *id[OVERLAY_ASSIGN_COUNT];
   char system[NAME_MAX_LENGTH];
   const char *core_label;
};

static bool input_overlay_context(struct overlay_assignment_context *ctx)
{
   core_info_t *core = NULL;
   const struct playlist_entry *entry = NULL;
   const char *game = path_get(RARCH_PATH_CONTENT);
   const char *path = path_get(RARCH_PATH_CORE);
   playlist_t *playlist = playlist_get_cached();
   memset(ctx, 0, sizeof(*ctx));
   if (string_is_empty(path))
      return false;
   core_info_get_current_core(&core);
   ctx->id[OVERLAY_ASSIGN_CORE] = core && !string_is_empty(core->core_file_id.str)
         ? core->core_file_id.str : path_basename(path);
   ctx->core_label = core && !string_is_empty(core->display_name)
         ? core->display_name : ctx->id[OVERLAY_ASSIGN_CORE];
   if (!string_is_empty(game))
   {
      ctx->id[OVERLAY_ASSIGN_GAME] = game;
      if (playlist)
         playlist_get_index_by_path(playlist, game, &entry);
   }
   if (entry && !string_is_empty(entry->db_name))
   {
      if (strlcpy(ctx->system, path_basename(entry->db_name), sizeof(ctx->system))
            >= sizeof(ctx->system))
         ctx->system[0] = 0;
      else if (string_is_equal_noncase(path_get_extension(ctx->system), "lpl"))
         path_remove_extension(ctx->system);
   }
   else if (core)
   {
      size_t len;
      const char *name = core_info_first_database(core, true, &len);
      if (name && len < sizeof(ctx->system))
         core_info_copy_token(ctx->system, sizeof(ctx->system), name, len);
   }
   if (*ctx->system)
      ctx->id[OVERLAY_ASSIGN_SYSTEM] = ctx->system;
   return true;
}

/* Called on overlay initialization or when opening the assignment menu,
 * never from the input polling or network discovery loop. */
static const char *input_overlay_rules(struct overlay_assignment_info *info, const char *preset)
{
   static char active[PATH_MAX_LENGTH];
   struct overlay_assignment_context ctx;
   config_file_t *conf = NULL;
   char file[PATH_MAX_LENGTH];
   unsigned i;
   *active = 0;
#ifdef HAVE_REMOTE_RETROPAD
   remote_pad_assignment = NULL;
#endif
   if (info)
      memset(info, 0, sizeof(*info));
   if (path_is_empty(RARCH_PATH_CORE))
      return NULL;
   if (overlay_assignment_file(file) && path_is_valid(file))
      conf = config_file_new(file);
   if ((!conf && !info) || !input_overlay_context(&ctx))
   {
      if (conf)
         config_file_free(conf);
      return NULL;
   }
   for (i = 0; i < OVERLAY_ASSIGN_COUNT; i++)
   {
      const char *id = ctx.id[i];
      char *key;
      struct config_entry_list *entry;
      if (!id)
         continue;
      if (info)
         strlcpy(info->target[i], i == OVERLAY_ASSIGN_GAME ? path_basename(id) :
               i == OVERLAY_ASSIGN_CORE ? ctx.core_label : id,
               sizeof(info->target[i]));
      if (conf && (key = overlay_assignment_key(i, id)))
      {
         entry = config_get_entry(conf, key);
         free(key);
         if (entry && !string_is_empty(entry->value))
         {
            const char *value = entry->value;
            const struct overlay_builtin_pad *pad = overlay_builtin_find(value);
            if (info)
            {
               strlcpy(info->layout[i], pad ? pad->name : path_basename(value),
                     sizeof(info->layout[i]));
               if (preset && overlay_editor_path_equal(value, preset))
                  info->matching_scopes |= 1u << i;
            }
            if (!*active && strlen(value) < sizeof(active) && (pad || path_is_valid(value)))
            {
               strlcpy(active, value, sizeof(active));
#ifdef HAVE_REMOTE_RETROPAD
               remote_pad_assignment = pad;
#endif
               if (!info)
                  break;
            }
         }
      }
   }
   if (conf)
      config_file_free(conf);
   return *active ? active : NULL;
}

const char *input_overlay_assigned(void)
{
   return input_overlay_rules(NULL, NULL);
}

bool input_overlay_assignments(struct overlay_assignment_info *info, const char *preset)
{
   input_overlay_rules(info, preset);
   return *info->target[OVERLAY_ASSIGN_CORE] != 0;
}

bool input_overlay_assign(unsigned scope, const char *preset)
{
   struct overlay_assignment_context ctx;
   if (scope >= OVERLAY_ASSIGN_COUNT || !input_overlay_context(&ctx)
         || (preset && !overlay_builtin_find(preset) && !path_is_valid(preset))
         || !overlay_assignment_set(scope, ctx.id[scope], preset))
      return false;
   input_overlay_assigned();
   input_overlay_reload_preset();
   return true;
}

const char *input_overlay_gameplay_path(void)
{
   const struct playlist_entry *entry = NULL;
   const char *preferred;
   const char *preset;
   static char   system_overlay_path[PATH_MAX_LENGTH] = {0};
   char          overlay_directory[PATH_MAX_LENGTH];
   const char *a = NULL;
   settings_t   *settings                             = config_get_ptr();
   playlist_t   *playlist                             = playlist_get_cached();
   core_info_t  *core_info                            = NULL;
   const char   *content_path                         = path_get(RARCH_PATH_CONTENT);

   /* Explicit assignments outrank the global preset and heuristic matching. */
   preset = input_overlay_assigned();
   if (preset)
      return preset;
   preset = overlay_builtin_resolve(settings->paths.path_overlay, false);
   /* If the option is set to turn this off, just return default */
   if (!settings->bools.input_overlay_enable_autopreferred)
       return preset;
   /* If there's an override, use it */
   if (retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_OVERLAY_PRESET, NULL))
       return preset;
   /* If there's no core, just return the default */
   a = path_get(RARCH_PATH_CORE);
   if (!a || !*a)
      return preset;
   if (playlist && content_path && *content_path)
      playlist_get_index_by_path(playlist, content_path, &entry);
   core_info_get_current_core(&core_info);
   preferred = overlay_builtin_preferred(preset,
         entry ? entry->db_name : NULL, core_info ? core_info->databases : NULL,
         content_path ? path_get_extension(content_path) : NULL);
   if (preferred)
      return preferred;

   /* File presets retain the existing Named_Overlays lookup. */
   fill_pathname_expand_special(overlay_directory,
         settings->paths.directory_overlay,
         sizeof(overlay_directory));
   if (entry && entry->db_name)
   {
      size_t _len = fill_pathname_join_special_ext(system_overlay_path,
            overlay_directory, SYSTEM_OVERLAY_DIR, entry->db_name, "",
            sizeof(system_overlay_path));
      char *ext = path_get_extension_mutable(system_overlay_path);
      if (!ext)
         ext = system_overlay_path + _len;
      strlcpy_lit(ext, ".cfg", 5);
      if (path_is_valid(system_overlay_path))
         return system_overlay_path;
   }

   if (core_info)
   {
      size_t name_len;
      const char *name = core_info_first_database(core_info, true, &name_len);
      if (name)
      {
         size_t used = fill_pathname_join_special_ext(system_overlay_path,
               overlay_directory, SYSTEM_OVERLAY_DIR, "", "",
               sizeof(system_overlay_path));
         core_info_copy_token(system_overlay_path + used,
               sizeof(system_overlay_path) - used, name, name_len);
         strlcat(system_overlay_path, ".cfg", sizeof(system_overlay_path));
         if (path_is_valid(system_overlay_path))
            return system_overlay_path;
      }

      if (core_info->display_name)
      {
         fill_pathname_join_special_ext(system_overlay_path,
               overlay_directory, SYSTEM_OVERLAY_DIR, core_info->display_name, ".cfg",
               sizeof(system_overlay_path));
         if (path_is_valid(system_overlay_path))
            return system_overlay_path;
      }
   }

   /* Maybe based on the content's directory name... */
   if (content_path && *content_path)
   {
      char dirname[DIR_MAX_LENGTH];
      fill_pathname_parent_dir_name(dirname, content_path, sizeof(dirname));
      fill_pathname_join_special_ext(system_overlay_path,
            overlay_directory, SYSTEM_OVERLAY_DIR, dirname, ".cfg",
            sizeof(system_overlay_path));
      if (path_is_valid(system_overlay_path))
         return system_overlay_path;
   }

   /* I give up */
   return preset;
}

static const char *input_overlay_path(bool want_osk)
{
   settings_t *settings = config_get_ptr();
#ifdef HAVE_REMOTE_RETROPAD
   if (input_remote_pad_active())
      return *settings->paths.remote_pad_overlay
         ? settings->paths.remote_pad_overlay : remote_pad_auto_path;
#endif
   if (want_osk)
      return overlay_builtin_resolve(settings->paths.path_osk_overlay, true);
   return input_overlay_gameplay_path();
}

/* Zero preserves preset artwork. Resolve Auto on the main thread before
 * handing the immutable style to the overlay task. */
static unsigned input_overlay_requested_style;

static unsigned input_overlay_game_style(settings_t *settings)
{
   unsigned style = settings->uints.input_overlay_editor_button_style;
   if (!settings->bools.input_overlay_use_editor_button_style)
      return 0;
#ifdef HAVE_MENU
   if (style == OVERLAY_BUTTONS_AUTO)
   {
      const struct menu_state *menu = menu_state_get_ptr();
      unsigned pad = menu->legend_pad;
      if (pad >= MAX_USERS || menu->legend_profile != pad + 1)
         pad = settings->uints.input_joypad_index[0];
      switch (pad < MAX_USERS ? menu_button_pad_family(pad) : MENU_BUTTONS_AUTO)
      {
         case MENU_BUTTONS_XBOX:        return OVERLAY_BUTTONS_XBOX + 1;
         case MENU_BUTTONS_NINTENDO:    return OVERLAY_BUTTONS_NINTENDO + 1;
         case MENU_BUTTONS_PLAYSTATION: return OVERLAY_BUTTONS_PLAYSTATION + 1;
      }
   }
#endif
   return style < OVERLAY_BUTTONS_AUTO ? style + 1 : OVERLAY_BUTTONS_RETROPAD + 1;
}

bool input_overlay_button_style_changed(void)
{
   return input_overlay_requested_style != input_overlay_game_style(config_get_ptr());
}

void input_overlay_init(void)
{
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = &input_driver_st;
   input_overlay_t *ol            = input_st->overlay_ptr;
   input_overlay_t *ol_cache      = input_st->overlay_cache_ptr;
   bool want_osk                  = !input_remote_pad_active()
         && (input_st->flags & INP_FLAG_KB_LINEFEED_ENABLE)
         && *settings->paths.path_osk_overlay;
   const char *path_overlay       = input_overlay_path(want_osk);
   bool want_hidden               = input_overlay_want_hidden();
   bool builtin_keyboard          = overlay_builtin_keyboard_find(path_overlay) != NULL;
   unsigned button_style          = want_osk || builtin_keyboard || input_remote_pad_active()
         ? 0 : input_overlay_game_style(settings);
   unsigned theme                 = builtin_keyboard
         && settings->uints.input_osk_overlay_theme < OVERLAY_KEYBOARD_THEME_COUNT
         ? settings->uints.input_osk_overlay_theme : OVERLAY_KEYBOARD_CLASSIC;
   /* A pack loaded under the other animation setting is reloaded */
   uint16_t no_anim               =
         settings->bools.input_overlay_allow_animated_images
         ? 0 : INPUT_OVERLAY_NO_ANIM;
   bool overlay_shown             = ol
         && (ol->flags & INPUT_OVERLAY_ENABLE)
         && (ol->flags & INPUT_OVERLAY_NO_ANIM) == no_anim
         && ol->keyboard_theme == theme
         && ol->button_style == button_style
         && string_is_equal(path_overlay, ol->path);
   /* A cached pack is reusable only while it still has something to
    * upload from: the pixels are released once they are on the GPU,
    * so a pack whose textures went with a video reinit is reloaded
    * from its path instead. */
   bool overlay_cached            = ol_cache
         && (ol_cache->flags & INPUT_OVERLAY_ALIVE)
         && (ol_cache->flags & INPUT_OVERLAY_NO_ANIM) == no_anim
         && ol_cache->keyboard_theme == theme
         && ol_cache->button_style == button_style
         && string_is_equal(path_overlay, ol_cache->path)
         && input_overlay_has_source(ol_cache);
   bool overlay_hidden            = !ol && overlay_cached;

#if defined(GEKKO)
   /* Avoid a crash at startup or even when toggling overlay in rgui */
   if (mem_stats_free() < (3 * 1024 * 1024))
      return;
#endif

#ifdef HAVE_MENU
   /* Closing the canvas can also request a reload before menu exit. */
   if (!want_osk && !input_remote_pad_active()
         && menu_state_get_ptr()->overlay_reload_pending
         && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      return;
#endif

   if (input_overlay_requested_style != button_style)
   {
      input_overlay_requested_style = button_style;
      input_overlay_load_generation++;
   }

   /* Cancel if overlays disabled or task already done */
   if (     (!settings->bools.input_overlay_enable && !input_remote_pad_active())
         || ( want_hidden && overlay_hidden)
         || (!want_hidden && overlay_shown))
      return;

   /* Restore if cached */
   if (!want_hidden && overlay_cached)
   {
      input_overlay_swap_with_cached();
      return;
   }

   /* Cache current overlay when loading a different type */
   if (want_osk != (ol && (ol->flags & INPUT_OVERLAY_IS_OSK)))
      input_overlay_unload();
   else
      input_overlay_deinit();

   {
      const video_overlay_interface_t *iface = NULL;
      void *iface_data = NULL;
      bool legends = builtin_keyboard
            && video_driver_get_overlay_interface(&iface, &iface_data)
            && iface && iface->tex_geom;
      task_push_overlay_load_default(input_overlay_loaded, path_overlay,
            (want_osk ? OVERLAY_LOADER_IS_OSK : 0)
          | (theme << OVERLAY_LOADER_THEME_SHIFT)
          | (button_style << OVERLAY_LOADER_BUTTON_SHIFT)
          | (legends ? OVERLAY_LOADER_KEY_LEGENDS : 0)
          | (no_anim  ? OVERLAY_LOADER_NO_ANIM : 0),
            (void*)input_overlay_load_generation);
   }
}

void input_overlay_reload_preset(void)
{
   input_overlay_deinit();
   input_overlay_load_generation++;
#ifdef HAVE_MENU
   /* Save and restore select a gameplay preset. Loading it here would
    * put its controls over the editor and capture menu touches. */
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
   {
      menu_state_get_ptr()->overlay_reload_pending = true;
      return;
   }
#endif
   input_overlay_init();
}

#endif

#if defined(HAVE_MENU) || defined(HAVE_REMOTE_RETROPAD)
static void input_preview_triggers(input_driver_state_t *st,
      const settings_t *settings, const input_device_driver_t *joypad,
      rarch_joypad_info_t *info, unsigned port, uint16_t triggers[2])
{
   unsigned i;
   /* Read pressure independently of the digital activation threshold. */
   for (i = 0; i < 2; i++)
   {
      unsigned id = RETRO_DEVICE_ID_JOYPAD_L2 + i;
      int16_t pull = input_state_wrap(st->current_driver, st->current_data,
            joypad, info, (const retro_keybind_set *)input_config_binds, false,
            port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, id);
      if (!pull && joypad)
         pull = input_joypad_analog_button(port, st->port_deadzone[port][1],
               settings->floats.input_player_analog_sensitivity[port], joypad,
               info, id, &input_config_binds[port][id]);
      triggers[i] = pull > 0 ? pull : 0;
   }
}
#endif

#ifdef HAVE_REMOTE_RETROPAD
static void remote_pad_notice(enum msg_hash_enums id, const char *address)
{
   char text[256];
   if (address)
      snprintf(text, sizeof(text), msg_hash_to_str(id), address);
   else
      strlcpy(text, msg_hash_to_str(id), sizeof(text));
   RARCH_LOG("[Remote RetroPad] %s\n", text);
   runloop_msg_queue_push(text, strlen(text), 1, 150, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static void remote_pad_address(char *out, size_t size, uint32_t ip, unsigned port)
{
   snprintf(out, size, "%u.%u.%u.%u:%u",
         (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 255,
         (unsigned)(ip >> 8) & 255, (unsigned)ip & 255, port);
}

void input_remote_pad_find_close(void)
{
   if (remote_pad_search.fd >= 0)
      socket_close(remote_pad_search.fd);
   remote_pad_search.fd = -1;
   remote_pad_resume.sin_port = 0;
   remote_pad_found_count = 0;
}

/* Probe only the explicitly pinned endpoint. Do not send controller
 * state until that host acknowledges the selected player port. */
void input_remote_pad_reconnect(void)
{
   const char *target = config_get_ptr()->arrays.remote_pad_auto;
   retro_time_t now;
   input_remote_pad_find_close();
   if (!*target || !remote_pad_parse(&remote_pad_resume, target))
      return;
   now = cpu_features_get_time_usec();
   if (remote_pad_resume.sin_port == htons(REMOTE_PAD_LAN_PORT)
         || (remote_pad_search.fd = remote_pad_lan_socket(false)) < 0
         || !remote_pad_query(&remote_pad_search, remote_pad_resume.sin_addr.s_addr, now))
   {
      input_remote_pad_find_close();
      return;
   }
   remote_pad_search.next = now + 1000000;
}

bool input_remote_pad_find(void)
{
#ifdef SO_BROADCAST
   int broadcast = 1;
   retro_time_t now = cpu_features_get_time_usec();
   input_remote_pad_find_close();
   menu_driver_request_entries_refresh();
   if (!network_init() || (remote_pad_search.fd = remote_pad_lan_socket(false)) < 0)
      return false;
   if (setsockopt(remote_pad_search.fd, SOL_SOCKET, SO_BROADCAST,
            (const char*)&broadcast, sizeof(broadcast)) < 0
         || !remote_pad_query(&remote_pad_search, htonl(0xffffffffu), now))
   {
      input_remote_pad_find_close();
      return false;
   }
   remote_pad_search.next = now + 1000000;
   remote_pad_notice(MSG_REMOTE_PAD_SEARCHING, NULL);
   return true;
#else
   return false;
#endif
}

const char *input_remote_pad_found(unsigned index, unsigned *player)
{
   if (remote_pad_search.fd >= 0 || index >= remote_pad_found_count)
      return NULL;
   *player = remote_pad_results[index].player;
   return remote_pad_results[index].address;
}

const char *input_remote_pad_found_name(unsigned index)
{
   return index < remote_pad_found_count ? remote_pad_results[index].name : "";
}

void input_remote_pad_find_poll(retro_time_t now, bool idle)
{
   unsigned n, i;
   int fd = remote_pad_search.fd;
   struct sockaddr_in from;
   struct remote_pad_packet packet;
   const char *label = NULL;
   if (fd < 0)
      return;
   if (remote_pad_resume.sin_port && (!idle || now >= remote_pad_search.next))
   {
      input_remote_pad_find_close();
      return;
   }
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   if (!label || !string_is_equal(label, msg_hash_to_str(MSG_REMOTE_PAD_MENU)))
   {
      input_remote_pad_find_close();
      return;
   }
   for (n = 0; n < 8 && remote_pad_read(fd, &from, &packet); n++)
   {
      char name[REMOTE_PAD_NAME_SIZE] = {0};
      if (!remote_pad_resume.sin_port && packet.magic == htonl(REMOTE_PAD_LAN_NAMED)
            && !remote_pad_unpack_name(&packet, name))
         continue;
      if (!remote_pad_reply_matches(&remote_pad_search, &from, &packet))
         continue;
      if (remote_pad_resume.sin_port)
      {
         if (from.sin_addr.s_addr != remote_pad_resume.sin_addr.s_addr)
            continue;
         for (i = 0; i < REMOTE_PAD_LAN_PLAYERS; i++)
            if (packet.port[i] == remote_pad_resume.sin_port)
            {
               char endpoint[32];
               remote_pad_address(endpoint, sizeof(endpoint),
                     ntohl(from.sin_addr.s_addr), ntohs(packet.port[i]));
               input_remote_pad_find_close();
               input_remote_pad_start(endpoint);
               return;
            }
         continue;
      }
      for (i = 0; i < REMOTE_PAD_LAN_PLAYERS; i++)
      {
         unsigned j;
         char address[32];
         if (!packet.port[i] || remote_pad_found_count == ARRAY_SIZE(remote_pad_results))
            continue;
         remote_pad_address(address, sizeof(address),
               ntohl(from.sin_addr.s_addr), ntohs(packet.port[i]));
         for (j = 0; j < remote_pad_found_count; j++)
            if (string_is_equal(address, remote_pad_results[j].address))
               break;
         if (j != remote_pad_found_count)
            continue;
         strlcpy(remote_pad_results[j].address, address, sizeof(remote_pad_results[j].address));
         remote_pad_results[j].player = i + 1;
         strlcpy(remote_pad_results[j].name, name, sizeof(remote_pad_results[j].name));
         remote_pad_found_count++;
      }
   }

   /* Publish the batch once so new rows never move under a tap. */
   if (now >= remote_pad_search.next)
   {
      socket_close(fd);
      remote_pad_search.fd = -1;
      if (!remote_pad_found_count)
         remote_pad_notice(MSG_REMOTE_PAD_NONE, NULL);
      menu_driver_request_entries_refresh();
   }
}

bool input_remote_pad_start(const char *target)
{
   if (remote_pad_active || !remote_pad_open(&remote_pad, target))
      return false;
   {
      settings_t *settings = config_get_ptr();
      char (*recent)[32]   = settings->arrays.remote_pad_recent;
      char (*names)[REMOTE_PAD_NAME_SIZE] = settings->arrays.remote_pad_names;
      char name[REMOTE_PAD_NAME_SIZE] = {0};
      char address[32];
      unsigned i;
      remote_pad_address(address, sizeof(address),
            ntohl(remote_pad.target.sin_addr.s_addr), ntohs(remote_pad.target.sin_port));
      for (i = 0; i < ARRAY_SIZE(settings->arrays.remote_pad_recent) - 1; i++)
         if (string_is_equal(address, recent[i]))
            break;
      if (string_is_equal(address, recent[i]))
         strlcpy(name, names[i], sizeof(name));
      if (i)
      {
         memmove(recent + 1, recent, i * sizeof(*recent));
         memmove(names + 1, names, i * sizeof(*names));
      }
      for (i = 0; i < remote_pad_found_count; i++)
         if (string_is_equal(address, remote_pad_results[i].address))
         {
            strlcpy(name, remote_pad_results[i].name, sizeof(name));
            break;
         }
      configuration_set_string(settings, names[0], name);
      configuration_set_string(settings, recent[0], address);
      menu_driver_request_entries_refresh();
   }
   input_remote_pad_find_close();
   memset(&remote_pad_status, 0, sizeof(remote_pad_status));
#ifdef HAVE_OVERLAY
#ifdef HAVE_GFX_WIDGETS
   memset(&remote_toolbar, 0, sizeof(remote_toolbar));
#endif
   memset(&remote_pad_exit, 0, sizeof(remote_pad_exit));
   remote_pad_auto_path = OVERLAY_V2_BUILTIN_PATH;
   if (!*config_get_ptr()->paths.remote_pad_overlay)
      remote_pad_status.layout_port = remote_pad.target.sin_port;
#endif
   remote_pad_status.fd = remote_pad.target.sin_port == htons(REMOTE_PAD_LAN_PORT)
      ? -1 : remote_pad_lan_socket(false);
   remote_pad_notice(MSG_REMOTE_PAD_SENDING, config_get_ptr()->arrays.remote_pad_recent[0]);
   remote_pad_active   = true;
   remote_pad_entering = true;
   return true;
}

#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
static void remote_bar_apply(settings_t *settings, retro_time_t now)
{
   unsigned action = remote_toolbar.action;
   const char *path = settings->paths.remote_pad_overlay;
   unsigned count = ARRAY_SIZE(overlay_builtin_pads);
   const char *name;
   unsigned i;
   remote_toolbar.action = 0;
   remote_toolbar.until = now + 4000000;
   if (action == REMOTE_BAR_HANDLE)
      return;
   if (action == REMOTE_BAR_EXIT || action == REMOTE_BAR_EDIT)
   {
      input_remote_pad_stop(true);
      if (action == REMOTE_BAR_EDIT)
         generic_action_ok_displaylist_push(remote_pad_auto_path, NULL, "remote_pad_toolbar",
               MENU_SETTING_ACTION, menu_state_get_ptr()->selection_ptr, 0,
               ACTION_OK_DL_OVERLAY_EDITOR_LIST);
      return;
   }
   if (action == REMOTE_BAR_AUTO)
   {
      configuration_set_string(settings, settings->paths.remote_pad_overlay, "");
      remote_pad_status.layout_port = remote_pad.target.sin_port;
      remote_pad_status.next = now;
      name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO);
   }
   else
   {
      if (!*path)
         path = remote_pad_auto_path;
      for (i = 0; i < count; i++)
         if (!strcmp(path, overlay_builtin_pads[i].path))
            break;
      if (i == count)
         i = action == REMOTE_BAR_NEXT ? count - 1 : 0;
      i = (i + (action == REMOTE_BAR_NEXT ? 1 : count - 1)) % count;
      configuration_set_string(settings, settings->paths.remote_pad_overlay,
            overlay_builtin_pads[i].path);
      remote_pad_status.layout_port = 0;
      remote_pad_status.layout_pending = false;
      name = overlay_builtin_pads[i].name;
   }
   menu_driver_request_entries_refresh();
   input_overlay_load_generation++;
   input_overlay_deinit();
   input_overlay_init();
   runloop_msg_queue_push(name, strlen(name), 1, 90, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}
#endif

/* Native Switch Pro HID reports put Home, Capture and (on Switch 2)
 * C immediately after the 16 RetroPad buttons. Other drivers can use
 * these indices for unrelated controls. */
unsigned input_switch_preview(unsigned pad)
{
   input_driver_state_t *st = &input_driver_st;
   const input_device_driver_t *drv = st->primary_joypad;
   if (pad >= MAX_USERS || !drv || !string_is_equal(drv->ident, "hid"))
      return 0;
   drv = INPUT_JOYPAD_FOR_READ(st, drv);
   if (!drv->button)
      return 0;
   return (drv->button(pad, 16) ? INPUT_SWITCH_HOME : 0)
        | (drv->button(pad, 17) ? INPUT_SWITCH_CAPTURE : 0)
        | (drv->button(pad, 18) ? INPUT_SWITCH_CHAT : 0);
}

/* Read the port bindings before core remaps and menu action swapping. */
uint16_t input_pad_preview(unsigned port, int16_t axes[4], uint16_t triggers[2], unsigned *ps_buttons)
{
   input_driver_state_t *st = &input_driver_st;
   settings_t *settings = config_get_ptr();
   const input_device_driver_t *joypad = INPUT_JOYPAD_FOR_READ(st, st->primary_joypad);
   rarch_joypad_info_t info;
   unsigned i;
   const input_pad_view_t *view;
   *ps_buttons = 0;
   triggers[0] = triggers[1] = 0;
   memset(axes, 0, 4 * sizeof(*axes));
   if (port >= MAX_USERS || port >= settings->uints.input_max_users
         || settings->uints.input_joypad_index[port] >= MAX_USERS)
      return 0;
   info.joy_idx = settings->uints.input_joypad_index[port];
   info.auto_binds = input_autoconf_binds[info.joy_idx];
   info.axis_threshold = settings->floats.input_player_axis_threshold[port];
   view = input_pad_touchpad(joypad, info.joy_idx);
   /* Both Sony HID handlers mirror PS to the menu bit. SDL's
    * standardized gamepad layout exposes Guide at button 5. */
   if (view && BIT256_GET(view->buttons, RARCH_MENU_TOGGLE))
      *ps_buttons |= INPUT_PREVIEW_PS;
   if (view && joypad->button && st->primary_joypad
         && (string_is_equal(st->primary_joypad->ident, "sdl2")
          || string_is_equal(st->primary_joypad->ident, "sdl3"))
         && joypad->button(info.joy_idx, 5))
      *ps_buttons |= INPUT_PREVIEW_PS;
   if (view && (view->touch_down & INPUT_PAD_TOUCH_PRESS))
      for (i = 0; i < INPUT_PAD_VIEW_TOUCHES; i++)
         if (view->touch_down & (1u << i))
         {
            unsigned quadrant = (input_touchpad_x(view, i) >= 0 ? 1 : 0)
                              + (input_touchpad_y(view, i) >= 0 ? 2 : 0);
            *ps_buttons |= 1u << quadrant;
         }
   input_preview_triggers(st, settings, joypad, &info, port, triggers);
   for (i = 0; i < 4; i++)
   {
      axes[i] = input_state_wrap(st->current_driver, st->current_data, joypad,
            &info, (const retro_keybind_set *)input_config_binds, false,
            port, RETRO_DEVICE_ANALOG, i / 2, i & 1);
      if (!axes[i] && joypad)
         axes[i] = input_joypad_analog_axis(ANALOG_DPAD_NONE,
               st->port_deadzone[port][0],
               settings->floats.input_player_analog_sensitivity[port], joypad, &info,
               port, i / 2, i & 1, input_config_binds[port]);
   }
   return (uint16_t)input_state_wrap(st->current_driver, st->current_data,
         joypad, &info, (const retro_keybind_set *)input_config_binds,
         false, port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
}

/* Once per menu frame, after polling. Never send input from speculative
 * core reads or from a receiving Network RetroPad. */
void input_remote_pad_frame(void)
{
   input_driver_state_t *st = &input_driver_st;
   settings_t *settings     = config_get_ptr();
   int16_t axes[4];
   uint16_t buttons;
   unsigned i;

   if (remote_pad_entering)
   {
      /* The keyboard that accepted the destination has now closed. */
#ifdef HAVE_OVERLAY
      input_overlay_load_generation++;
      input_overlay_deinit();
      input_overlay_init();
#endif
      remote_pad_entering = false;
      return;
   }

#ifdef HAVE_OVERLAY
   if (remote_pad_exit.leave)
   {
      input_remote_pad_stop(true);
      return;
   }
   if (remote_pad_exit.notify)
   {
      remote_pad_exit.notify = false;
      remote_pad_notice(MSG_REMOTE_PAD_RELEASE, NULL);
   }
#endif

   buttons = (uint16_t)input_state_internal(st, settings, 0,
         RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
   buttons &= ~st->core_hold_mask[0];
   for (i = 0; i < 4; i++)
      axes[i] = input_state_internal(st, settings, 0,
            RETRO_DEVICE_ANALOG, i / 2, i & 1);
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (gfx_widgets_ready())
   {
      retro_time_t now = runloop_state_get_ptr()->iter_time;
      remote_bar_keys(&remote_toolbar, buttons,
            settings->bools.input_menu_swap_ok_cancel_buttons, now);
      if (remote_toolbar.navigating || remote_toolbar.drain)
      {
         buttons = 0;
         memset(axes, 0, sizeof(axes));
      }
      if (remote_toolbar.action)
      {
         remote_bar_apply(settings, now);
         if (!remote_pad_active)
            return;
      }
   }
#endif
   if (!remote_pad_send(&remote_pad, buttons, axes))
   {
      const char *msg = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETWORK_ERROR);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      RARCH_ERR("[Remote RetroPad] UDP send failed.\n");
      input_remote_pad_stop(true);
   }
   else
   {
      bool previously_heard = remote_pad_status.last != 0;
      int change = remote_pad_heartbeat(&remote_pad_status, &remote_pad.target,
            runloop_state_get_ptr()->iter_time);
#ifdef HAVE_OVERLAY
      /* Switch only at rest. Never pass a peer-supplied path to the loader. */
      if (remote_pad_status.layout_pending && !remote_pad_exit.down && !buttons
#ifdef HAVE_GFX_WIDGETS
            && !remote_toolbar.captured
#endif
            && !axes[0] && !axes[1] && !axes[2] && !axes[3])
      {
         const struct overlay_builtin_pad *pad =
               overlay_builtin_find(remote_pad_status.layout);
         const char *path = pad ? pad->path : OVERLAY_V2_BUILTIN_PATH;
         remote_pad_status.layout_pending = false;
         if (strcmp(path, remote_pad_auto_path))
         {
            RARCH_LOG("[Remote RetroPad] Automatic layout: %s.\n", path);
            remote_pad_auto_path = path;
            input_overlay_load_generation++;
            input_overlay_deinit();
            input_overlay_init();
         }
      }
#endif
      /* On recovery, repeat every current value at the next poll.
       * This also repairs a release lost while the link was down. */
      if (change > 0 && previously_heard)
         memset(remote_pad.age, 4, sizeof(remote_pad.age));
      if (change)
         remote_pad_notice(change > 0 ? MSG_REMOTE_PAD_CONNECTED : MSG_REMOTE_PAD_LOST,
               settings->arrays.remote_pad_recent[0]);
   }
}

void input_remote_pad_stop(bool restore)
{
   if (!remote_pad_active)
      return;
   if (remote_pad_status.fd >= 0)
      socket_close(remote_pad_status.fd);
   remote_pad_close(&remote_pad);
   remote_pad_active = false;
#ifdef HAVE_OVERLAY
   if (!remote_pad_entering)
   {
      input_overlay_load_generation++;
      input_overlay_deinit();
      if (restore && !input_overlay_want_hidden())
         input_overlay_init();
   }
#endif
   if (restore)
      input_driver_hold_held_input_late();
}
#endif

void input_pad_connect(unsigned port, input_device_driver_t *driver)
{
   if (port >= MAX_USERS || !driver)
   {
      RARCH_ERR("[Input] input_pad_connect: Bad parameters.\n");
      return;
   }

   input_autoconfigure_connect(driver->name(port), NULL, NULL, driver->ident,
          port, 0, 0);
}

#ifdef HAVE_COMMAND
/* The presses the command interfaces hold have been collected: the next
 * poll may drop them. A core can poll more than once a frame, and one
 * dropped by the second poll was never seen. Frontend thread only. */
static bool input_command_state_collected;

/* Whether a command interface has @i pressed. A command is a press of
 * one poll and no control anyone has down: what waits for controls to
 * be let go does not wait for it, and holding it back would lose it. */
static bool input_command_presses(const input_driver_state_t *input_st,
      unsigned i)
{
   unsigned j;
   for (j = 0; j < ARRAY_SIZE(input_st->command); j++)
      if (input_st->command[j] && input_st->command[j]->state[i])
         return true;
   return false;
}
#else
#define input_command_presses(input_st, i) false
#endif

static bool input_keys_pressed_other_sources(
      input_driver_state_t *input_st,
      unsigned i,
      input_bits_t *p_new_state)
{
#ifdef HAVE_COMMAND
   int j;
   for (j = 0; j < (int)ARRAY_SIZE(input_st->command); j++)
      if ((i < RARCH_BIND_LIST_END) && input_st->command[j]
         && input_st->command[j]->state[i])
      {
         if (i < 16)
            input_st->system_buttons_not_overlay |= (uint16_t)(1u << i);
         return true;
      }
#endif

#ifdef HAVE_NETWORKGAMEPAD
   /* Only process key presses related to game input if using Remote RetroPad */
   if (i < RARCH_CUSTOM_BIND_LIST_END
         && input_st->remote
         && INPUT_REMOTE_KEY_PRESSED(input_st, i, 0))
   {
      if (i < 16)
         input_st->system_buttons_not_overlay |= (uint16_t)(1u << i);
      return true;
   }
#endif

#ifdef HAVE_OPENXR
   if (input_openxr_hotkey(i))
      return true;
#endif

#ifdef HAVE_OVERLAY
   if (               input_st->overlay_ptr &&
         ((BIT256_GET(INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons, i))))
      return true;
#endif

   return false;
}

/* The RetroPad's sixteen buttons as the other sources hold them, in
 * one word: a command interface and the remote pad - whose buttons are
 * not the overlay's alone, which is noted - and then the overlay. */
static unsigned input_pad_buttons_other_sources(
      input_driver_state_t *input_st)
{
   unsigned held = 0;
#ifdef HAVE_COMMAND
   int j;
   for (j = 0; j < (int)ARRAY_SIZE(input_st->command); j++)
      if (input_st->command[j])
      {
         unsigned i;
         for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
            if (input_st->command[j]->state[i])
               held |= (1u << i);
      }
#endif

#ifdef HAVE_NETWORKGAMEPAD
   /* Only process key presses related to game input if using Remote RetroPad */
   if (input_st->remote)
      held |= (unsigned)(input_st->remote_st_ptr.buttons[0] & 0xffff);
#endif

#if defined(HAVE_MENU) && defined(HAVE_CORE_SIGNATURES)
   if (held && menu_core_warning_user_only())
      held = 0;
#endif

   input_st->system_buttons_not_overlay |= (uint16_t)held;

#ifdef HAVE_OVERLAY
   if (input_st->overlay_ptr)
      held |= INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons.data[0] & 0xffff;
#endif

   return held;
}

/* User @user's controller, read with another user's binds. */
static void input_user_joypad_info(rarch_joypad_info_t *info,
      unsigned user)
{
   info->axis_threshold = config_get_ptr()->floats.input_player_axis_threshold[user];
   info->joy_idx        = config_get_ptr()->uints.input_joypad_index[user];
   if (info->joy_idx >= MAX_USERS)
      info->joy_idx     = 0;
   info->auto_binds     = input_autoconf_binds[info->joy_idx];
}

/* A hotkey's button and axis on a controller sharing the hotkeys' core
 * port, by user: its own, then its profile's, never the set's. Made
 * when a bind changes. */
typedef struct
{
   unsigned gen;                      /* the change count + 1 it was made at */
   const struct retro_keybind *autob; /* the sharer's profile it was made for */
   uint32_t has_pad[(RARCH_BIND_LIST_END + 31) / 32];
   uint32_t axis[RARCH_BIND_LIST_END - RARCH_FIRST_META_KEY];
   uint16_t key[RARCH_BIND_LIST_END - RARCH_FIRST_META_KEY];
} input_share_hot_t;

static input_share_hot_t input_share_hot[MAX_USERS];

INPUT_NOINLINE static void input_share_hot_make(unsigned user,
      const struct retro_keybind *autob, unsigned gen)
{
   unsigned i;
   input_share_hot_t *t = &input_share_hot[user];
   unsigned idx         = config_get_ptr()->uints.input_joypad_index[user];

   if (idx >= MAX_USERS)
      idx = 0;
   memset(t->has_pad, 0, sizeof(t->has_pad));
   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      uint16_t key  = NO_BTN;
      uint32_t axis = AXIS_NONE;
      uint16_t own_key;
      uint32_t own_axis;
      if (RETRO_KEYBIND_VALID(&input_config_binds[0][i]))
      {
         key  = autob[i].joykey;
         axis = autob[i].joyaxis;
      }
      /* the sharer's own first */
      input_config_plays_as_hotkey(idx, i, &own_key, &own_axis);
      if (own_key != NO_BTN)
         key  = own_key;
      if (own_axis != AXIS_NONE)
         axis = own_axis;
      t->key[i - RARCH_FIRST_META_KEY]  = key;
      t->axis[i - RARCH_FIRST_META_KEY] = axis;
      if (key != NO_BTN || axis != AXIS_NONE)
         t->has_pad[i >> 5] |= (1u << (i & 31));
   }
   t->autob = autob;
   t->gen   = gen;
}

/* User @user's, read by its profile @autob. */
static INLINE const input_share_hot_t *input_share_hot_get(unsigned user,
      const struct retro_keybind *autob)
{
   input_share_hot_t *t = &input_share_hot[user];
   if (!t->gen || t->autob != autob)
   {
      unsigned gen = input_config_binds_generation() + 1;
      input_share_hot_make(user, autob, gen);
      if (input_config_binds_generation() + 1 != gen)
         t->gen = 0;
   }
   return t;
}

/* Hotkey @id on user @user's controller (@info): its button or axis. */
static bool input_hotkey_share_pad(const input_device_driver_t *joypad,
      rarch_joypad_info_t *info, unsigned user, unsigned id)
{
   const input_share_hot_t *t = input_share_hot_get(user,
         info->auto_binds);
   uint16_t key               = t->key[id - RARCH_FIRST_META_KEY];
   uint32_t axis              = t->axis[id - RARCH_FIRST_META_KEY];

   if (!joypad)
      return false;
   if (key != NO_BTN && joypad->button(info->joy_idx, key))
      return true;
   return axis != AXIS_NONE
      && ((float)abs(joypad->axis(info->joy_idx, axis)) * INV_0x8000)
         > info->axis_threshold;
}

/* Hotkey @id on user @user's controller (@info): its button and axis
 * there; Hotkey Enable also on hotkey port @port's keys and mouse. The
 * other keys and mouse buttons are the hotkey port's alone. */
static bool input_hotkey_share_read(input_driver_state_t *input_st,
      const input_device_driver_t *joypad, rarch_joypad_info_t *info,
      const retro_keybind_set *binds, bool kb_blocked, unsigned port,
      unsigned user, unsigned id)
{
   return input_hotkey_share_pad(joypad, info, user, id)
      || (id == RARCH_ENABLE_HOTKEY
         && input_state_wrap(input_st->current_driver,
            input_st->current_data, NULL, info, binds, kb_blocked,
            port, RETRO_DEVICE_JOYPAD, 0, id) != 0);
}

/* By bind: what something could be holding this frame. A bind is in it
 * if its key is down, if a mouse button or a pad may be behind it, or
 * if the overlay holds it; a bind that is not is held by nothing, and
 * the hotkeys - some sixty, gone through one at a time each frame - are
 * nearly all that. Every bind is in it where the keys are not the
 * frontend's to know (a driver that does not give it its keys) or a
 * command interface is open, whose presses are not kept as bits. */
static void input_hotkeys_maybe_held(input_driver_state_t *input_st,
      unsigned port, const rarch_joypad_info_t *joypad_info, uint32_t share,
      uint32_t *maybe)
{
   unsigned w;
   const unsigned words          = (RARCH_BIND_LIST_END + 31) / 32;
   input_driver_t *input         = input_st->current_driver;
   const input_port_keys_t *k    = NULL;
   const input_port_pads_t *pads = NULL;
   const uint32_t *pad_behind    = NULL;
   bool all                      = (!input || !input->keys_down || port >= MAX_USERS);
#ifdef HAVE_COMMAND
   int j;
   for (j = 0; j < (int)ARRAY_SIZE(input_st->command); j++)
      if (input_st->command[j])
         all = true;
#endif

   if (all)
   {
      for (w = 0; w < words; w++)
         maybe[w] = ~(uint32_t)0;
      return;
   }

   /* any controller's pads, unless one has some and the read is by
    * the port's own: then that one's */
   k          = input_port_keys_get(input, input_st->current_data, port);
   pad_behind = k->has_pad;
   for (w = 0; w < words; w++)
      if (pad_behind[w])
      {
         pads = input_port_pads_for(port, joypad_info);
         if (pads)
            pad_behind = pads->has_pad;
         break;
      }

   for (w = 0; w < words; w++)
   {
      maybe[w] = k->key_down[w] | k->has_mbutton[w] | pad_behind[w];
#ifdef HAVE_OVERLAY
      if (input_st->overlay_ptr)
         maybe[w] |= INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons.data[w];
#endif
   }
   /* what the controllers sharing the port have behind them */
   for (; share; share &= share - 1)
   {
      rarch_joypad_info_t info;
      const input_share_hot_t *t;
      unsigned user = (unsigned)compat_ctz(share);
      input_user_joypad_info(&info, user);
      t             = input_share_hot_get(user, info.auto_binds);
      for (w = 0; w < words; w++)
         maybe[w] |= t->has_pad[w];
   }
   maybe[RARCH_MENU_TOGGLE >> 5] |= (1u << (RARCH_MENU_TOGGLE & 31));
#ifdef HAVE_OPENXR
   /* The headset's own are behind no key or pad. */
   if (input_openxr_hotkey(RARCH_HEADSET_RECENTER))
      maybe[RARCH_HEADSET_RECENTER >> 5]     |=
         (1u << (RARCH_HEADSET_RECENTER & 31));
   if (input_openxr_hotkey(RARCH_LASER_POINTER_TOGGLE))
      maybe[RARCH_LASER_POINTER_TOGGLE >> 5] |=
         (1u << (RARCH_LASER_POINTER_TOGGLE & 31));
   if (input_openxr_hotkey(RARCH_HEADSET_VIEW_TOGGLE))
      maybe[RARCH_HEADSET_VIEW_TOGGLE >> 5]  |=
         (1u << (RARCH_HEADSET_VIEW_TOGGLE & 31));
   if (input_openxr_hotkey(RARCH_HEADSET_EDIT_SCREENS))
      maybe[RARCH_HEADSET_EDIT_SCREENS >> 5] |=
         (1u << (RARCH_HEADSET_EDIT_SCREENS & 31));
#endif
}


/* The hotkeys' own binds, for the port the hotkeys are read on: which
 * are usable, which have a pad's button or axis of the port's own
 * (not its controller's profile's), and each one's key. The pass asks
 * the first of every hotkey it goes through, and the blocking rules
 * ask all three of a hotkey that is pressed; they read the bind table
 * for it. One set, since the hotkeys are read on one port, made when a
 * bind changes or the hotkeys move to another port: the port's own
 * kept answers say whether the set is its and current
 * (INPUT_HK_HAS_SET), so a frame tests a bit of a byte it has in hand
 * already. */
#define INPUT_HOT_FIRST_WORD (RARCH_FIRST_META_KEY >> 5)
#define INPUT_HOT_WORDS      (((RARCH_BIND_LIST_END + 31) / 32) - INPUT_HOT_FIRST_WORD)
#define INPUT_HOT_BIT(mask, i) \
   (((mask)[((i) >> 5) - INPUT_HOT_FIRST_WORD] >> ((i) & 31)) & 1)

typedef struct
{
   unsigned port_plus1; /* the port it was made for, and one */
   uint32_t valid[INPUT_HOT_WORDS];
   uint32_t own_pad[INPUT_HOT_WORDS];
   uint16_t key[RARCH_BIND_LIST_END - RARCH_FIRST_META_KEY];
} input_hotkey_set_t;

static input_hotkey_set_t input_hotkey_set;

/* What it takes to say whether a hotkey is blocked: see
 * input_hotkey_blocked(). */
typedef struct
{
   input_driver_state_t *input_st;
   const retro_keybind_set *binds;
   const input_device_driver_t *joypad;
   rarch_joypad_info_t *joypad_info;
   unsigned port;
   unsigned user;             /* a sharer's controller; MAX_USERS: the port's */
   uint8_t mode;              /* 0: none blocked, 1: all, 2: one by one */
   int8_t  enable_blocked;    /* the enabler's own answer; -1 not asked yet */
   bool    libretro_hotkey_set;
   bool    keyboard_hotkey_set;
   bool    is_menu;
} input_hotkey_block_t;

/* Hotkeys use the driver's global key report. A direct keyboard read
 * may instead belong to the port's assigned keyboard (Raw Input), so
 * using it to identify a hotkey's source can block a key already held
 * in the global report when only the controller has Hotkey Enable. */
static bool input_hotkey_key_pressed(input_hotkey_block_t *b, unsigned i,
      bool keyboard_mapping_blocked)
{
   input_driver_t *input = b->input_st->current_driver;
   if (keyboard_mapping_blocked)
      return false;
   if (input && input->keys_down && b->port < MAX_USERS)
   {
      const input_port_keys_t *k = input_port_keys_get(input,
            b->input_st->current_data, b->port);
      return (k->key_down[i >> 5] & (1u << (i & 31))) != 0;
   }
   return input_state_wrap(input, b->input_st->current_data,
         b->joypad, b->joypad_info, b->binds, false, b->port,
         RETRO_DEVICE_KEYBOARD, 0,
         input_hotkey_set.key[i - RARCH_FIRST_META_KEY]) != 0;
}

/* Called for a hotkey already known to be down. Only independent
 * sources need another read; shared inputs cannot cancel the chord. */
static bool input_hotkey_uses_enable(input_hotkey_block_t *b,
      unsigned i, bool keyboard_mapping_blocked)
{
   const struct retro_keybind *bind = INPUT_CONFIG_BIND(b->port, i);
   const struct retro_keybind *en   = INPUT_CONFIG_BIND(b->port, RARCH_ENABLE_HOTKEY);
   const struct retro_keybind *auto_binds = b->joypad_info->auto_binds;
   uint16_t joykey = bind->joykey != NO_BTN ? bind->joykey : auto_binds[i].joykey;
   uint16_t en_key = en->joykey != NO_BTN ? en->joykey : auto_binds[RARCH_ENABLE_HOTKEY].joykey;
   uint32_t joyaxis = bind->joyaxis != AXIS_NONE ? bind->joyaxis : auto_binds[i].joyaxis;
   uint32_t en_axis = en->joyaxis != AXIS_NONE ? en->joyaxis : auto_binds[RARCH_ENABLE_HOTKEY].joyaxis;
   unsigned key = RETRO_KEYBIND_KEY(bind);
   unsigned mbutton = RETRO_KEYBIND_MBUTTON(bind);
   bool shared_pad = b->joypad && joykey != NO_BTN && joykey == en_key;
   bool shared_axis = b->joypad && joyaxis != AXIS_NONE && joyaxis == en_axis;
   bool shared_key = !keyboard_mapping_blocked && key != RETROK_UNKNOWN
      && key == RETRO_KEYBIND_KEY(en);
   bool has_mouse = input_mbutton_bit(mbutton) != 0;
   bool shared_mouse = has_mouse && mbutton == RETRO_KEYBIND_MBUTTON(en);

   if (!RETRO_KEYBIND_VALID(en)
         || !(shared_pad || shared_axis || shared_key || shared_mouse))
      return false;

   if (b->joypad && joykey != NO_BTN && !shared_pad
         && b->joypad->button(b->joypad_info->joy_idx, joykey))
      return false;
   if (b->joypad && joyaxis != AXIS_NONE && !shared_axis
         && (float)abs(b->joypad->axis(b->joypad_info->joy_idx, joyaxis))
               * INV_0x8000 > b->joypad_info->axis_threshold)
      return false;
   if (!keyboard_mapping_blocked && key != RETROK_UNKNOWN && !shared_key
         && input_hotkey_key_pressed(b, i, keyboard_mapping_blocked))
      return false;
   if (has_mouse && !shared_mouse
         && input_state_wrap(b->input_st->current_driver,
               b->input_st->current_data, b->joypad, b->joypad_info,
               b->binds, false, b->port, RETRO_DEVICE_MOUSE, 0, mbutton))
      return false;
   return true;
}

/* As input_hotkey_uses_enable(), for hotkey @i pressed only on the
 * sharers in @pressed: by each one's own button and axis. */
static bool input_share_uses_enable(const input_hotkey_block_t *b,
      uint32_t pressed, unsigned i)
{
   const unsigned h = i - RARCH_FIRST_META_KEY;
   const unsigned e = RARCH_ENABLE_HOTKEY - RARCH_FIRST_META_KEY;
   for (; pressed; pressed &= pressed - 1)
   {
      rarch_joypad_info_t info;
      const input_share_hot_t *t;
      bool shared_pad, shared_axis;
      unsigned user = (unsigned)compat_ctz(pressed);
      input_user_joypad_info(&info, user);
      t           = input_share_hot_get(user, info.auto_binds);
      shared_pad  = t->key[h]  != NO_BTN    && t->key[h]  == t->key[e];
      shared_axis = t->axis[h] != AXIS_NONE && t->axis[h] == t->axis[e];
      if (!shared_pad && !shared_axis)
         return false;
      if (     b->joypad && t->key[h] != NO_BTN && !shared_pad
            && b->joypad->button(info.joy_idx, t->key[h]))
         return false;
      if (     b->joypad && t->axis[h] != AXIS_NONE && !shared_axis
            && (float)abs(b->joypad->axis(info.joy_idx, t->axis[h]))
                  * INV_0x8000 > info.axis_threshold)
         return false;
   }
   return true;
}

/* Hotkey @i, read on @b's controller. */
static bool input_hotkey_block_pad(const input_hotkey_block_t *b,
      bool kb_blocked, unsigned i)
{
   if (b->user < MAX_USERS)
      return input_hotkey_share_read(b->input_st, b->joypad,
            b->joypad_info, b->binds, kb_blocked, b->port, b->user, i);
   return input_state_wrap(b->input_st->current_driver,
         b->input_st->current_data, b->joypad, b->joypad_info, b->binds,
         kb_blocked, b->port, RETRO_DEVICE_JOYPAD, 0, i) != 0;
}

/* Whether hotkey @i is blocked, for one that is pressed.
 *
 * "Hotkey Enable" blocks the hotkeys while it is not held, by rules
 * that tell a controller's hotkeys from the keyboard's where only one
 * of the two has an enabler. They were worked out for every hotkey,
 * every frame the enabler was not held, into a table the hotkeys gone
 * through then looked themselves up in - and with the enabler on the
 * controller only, the common way to set it up, that is a keyboard
 * read and a controller read for each of the sixty, to learn about
 * hotkeys nobody is pressing. The rules are the same; they are asked
 * for the hotkey that is pressed. */
static bool input_hotkey_blocked(input_hotkey_block_t *b, unsigned i)
{
   bool blocked                             = false;

   if (b->mode)
   {
      /* Default */
      blocked = true;

      if (b->mode == 2)
      {
      bool keyboard_hotkey_pressed = false;
      bool libretro_hotkey_pressed = false;

      /* Default */
      blocked              = true;

      /* No 'enable_hotkey' in joypad */
      if (!b->libretro_hotkey_set)
      {
         if (INPUT_HOT_BIT(input_hotkey_set.own_pad, i))
         {
            /* Allow blocking if keyboard hotkey is pressed */
            if (input_hotkey_key_pressed(b, i,
                  !!(b->input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED)))
            {
               keyboard_hotkey_pressed = true;

               /* Always block */
               blocked = true;
            }

            /* Deny blocking if joypad hotkey is pressed */
            if (input_hotkey_block_pad(b,
                  !!(b->input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED), i))
            {
               libretro_hotkey_pressed = true;

               /* Only deny block if keyboard is not pressed */
               if (!keyboard_hotkey_pressed)
                  blocked = false;
            }
         }
      }

      /* No 'enable_hotkey' in keyboard */
      if (!b->keyboard_hotkey_set)
      {
         if (input_hotkey_set.key[i - RARCH_FIRST_META_KEY] != RETROK_UNKNOWN)
         {
            /* Deny blocking if keyboard hotkey is pressed */
            if (input_hotkey_key_pressed(b, i,
                  !!(b->input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED)))
            {
               keyboard_hotkey_pressed = true;

               /* Only deny block if joypad is not pressed */
               if (!libretro_hotkey_pressed)
                  blocked = false;
            }

            /* Allow blocking if joypad hotkey is pressed */
            if (input_hotkey_block_pad(b,
                  !!(b->input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED), i))
            {
               /* Only block if keyboard is not pressed */
               if (!keyboard_hotkey_pressed)
                  blocked = true;
            }
         }
      }

      }

      /* Don't block controller hotkey enabler with Game Focus */
      if (b->input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED)
      {
         bool enabler_open = true;
         if (i != RARCH_ENABLE_HOTKEY)
         {
            if (b->enable_blocked < 0)
               b->enable_blocked = input_hotkey_blocked(b, RARCH_ENABLE_HOTKEY) ? 1 : 0;
            enabler_open = !b->enable_blocked;
         }
         if (     enabler_open
               && input_hotkey_block_pad(b, true, i))
            blocked = false;
      }
   }

   /* Never block Game Focus toggle hotkey */
   if (     i == RARCH_GAME_FOCUS_TOGGLE
         && !b->is_menu
         && INPUT_HOT_BIT(input_hotkey_set.valid, RARCH_GAME_FOCUS_TOGGLE))
      blocked = false;

   return blocked;
}

/* Of the users in @share, those whose controller holds hotkey @id
 * (Hotkey Enable: or hotkey port @port's keys or mouse do). */
static uint32_t input_hotkey_shared_held(input_driver_state_t *input_st,
      const input_device_driver_t *joypad, const retro_keybind_set *binds,
      unsigned port, uint32_t share, unsigned id,
      bool kb_blocked)
{
   uint32_t held = 0;
   for (; share; share &= share - 1)
   {
      rarch_joypad_info_t info;
      unsigned user = (unsigned)compat_ctz(share);
      input_user_joypad_info(&info, user);
      if (input_hotkey_share_read(input_st, joypad, &info, binds,
               kb_blocked, port, user, id))
         held |= 1U << user;
   }
   return held;
}

/* Of the users in @share, those holding Hotkey Enable on their own
 * controller, not on the keyboard. */
static uint32_t input_hotkey_shared_pad_enabled(
      const input_device_driver_t *joypad, uint32_t share)
{
   uint32_t held = 0;
   for (; share; share &= share - 1)
   {
      rarch_joypad_info_t info;
      unsigned user = (unsigned)compat_ctz(share);
      input_user_joypad_info(&info, user);
      if (input_hotkey_share_pad(joypad, &info, user, RARCH_ENABLE_HOTKEY))
         held |= 1U << user;
   }
   return held;
}

/* Of @users, those whose own RetroPad holds nothing. */
static uint32_t input_users_pad_idle(input_driver_state_t *input_st,
      const input_device_driver_t *joypad, const retro_keybind_set *binds,
      uint32_t users, bool kb_blocked)
{
   uint32_t idle = users;
   for (; users; users &= users - 1)
   {
      rarch_joypad_info_t info;
      unsigned user = (unsigned)compat_ctz(users);
      input_user_joypad_info(&info, user);
      if (input_state_wrap(input_st->current_driver,
               input_st->current_data, joypad, &info, binds, kb_blocked,
               user, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK)
            & 0xffff)
         idle &= ~(1U << user);
   }
   return idle;
}

/* Of the users in @share, those whose controller has a Hotkey Enable
 * of its own: its bind or its profile's. */
static uint32_t input_share_enablers(uint32_t share)
{
   uint32_t has = 0;
   for (; share; share &= share - 1)
   {
      rarch_joypad_info_t info;
      const input_share_hot_t *t;
      unsigned user = (unsigned)compat_ctz(share);
      input_user_joypad_info(&info, user);
      t             = input_share_hot_get(user, info.auto_binds);
      if (     t->key[RARCH_ENABLE_HOTKEY - RARCH_FIRST_META_KEY]  != NO_BTN
            || t->axis[RARCH_ENABLE_HOTKEY - RARCH_FIRST_META_KEY] != AXIS_NONE)
         has |= 1U << user;
   }
   return has;
}

/* Whether hotkey @i, pressed on the controllers in @pressed, gets past
 * any of their own Hotkey Enables: @open holds those it does not block;
 * the rest, which have one (@enablers), go by it and the keyboard's. */
static bool input_hotkey_shared_passes(const input_hotkey_block_t *blk,
      uint32_t pressed, uint32_t open, uint32_t enablers, unsigned i)
{
   for (; pressed; pressed &= pressed - 1)
   {
      rarch_joypad_info_t info;
      input_hotkey_block_t b = *blk;
      unsigned user          = (unsigned)compat_ctz(pressed);
      input_user_joypad_info(&info, user);
      b.joypad_info          = &info;
      b.user                 = user;
      b.enable_blocked       = -1;
      b.libretro_hotkey_set  = ((enablers >> user) & 1) != 0;
      b.mode                 = ((open >> user) & 1) ? 0
         : (b.libretro_hotkey_set && b.keyboard_hotkey_set) ? 1 : 2;
      if (!input_hotkey_blocked(&b, i))
         return true;
   }
   return false;
}

/**
 * input_keys_pressed:
 *
 * Grab an input sample for this frame.
 */
/* What the hotkey pass asked the two tables about a port, every frame
 * for every port: whether the controller and the keyboard have a
 * "Hotkey Enable", whether the enabler is one that blocks, whether the
 * menu toggle may be pressed without it, whether the two share a key,
 * the menu toggle's key - a dozen reads of four binds, and a choice
 * between the port's own bind and its controller's profile's each
 * time. Worked out when a bind changes, or the port is read by another
 * controller's profile, and kept by port: a frame looks at one byte.
 *
 * Which hotkeys are usable is the hotkeys' port's alone to ask, and is
 * in its set (input_hotkey_set_t). */
enum
{
   INPUT_HK_PAD_ENABLER     = (1 << 0), /* a pad's button or axis is the enabler */
   INPUT_HK_KEY_ENABLER     = (1 << 1), /* a key is the enabler */
   INPUT_HK_ENABLER         = (1 << 2), /* there is an enabler, and it blocks */
   INPUT_HK_MENU_BYPASS     = (1 << 3), /* the menu toggle's button needs no enabler */
   INPUT_HK_MENU_VALID      = (1 << 4), /* the menu toggle is usable */
   INPUT_HK_MENU_SHARES_KEY = (1 << 5), /* ... and has the enabler's key, or both none */
   INPUT_HK_HAS_SET         = (1 << 6)  /* input_hotkey_set is this port's, and current */
};

typedef struct
{
   unsigned gen;                        /* the change count + 1 it was made at */
   const struct retro_keybind *autob;   /* the profile it was made for */
   uint16_t menu_key;                   /* the menu toggle's key */
   uint8_t  flags;                      /* INPUT_HK_* */
} input_port_hotkeys_t;

static input_port_hotkeys_t input_port_hotkeys[MAX_USERS];

/* Made again: off the path of a frame, which only compares. */
INPUT_NOINLINE static void input_port_hotkeys_make(unsigned port,
      unsigned gen, const struct retro_keybind *autob)
{
   input_port_hotkeys_t *hot          = &input_port_hotkeys[port];
   /* the enabler and the menu toggle are hotkeys: the one set's, with
    * this port's controller's profile behind them */
   const struct retro_keybind *en     = INPUT_CONFIG_BIND(port, RARCH_ENABLE_HOTKEY);
   const struct retro_keybind *menu   = INPUT_CONFIG_BIND(port, RARCH_MENU_TOGGLE);
   /* a read with no profile: nothing there, as no button and no axis */
   static const struct retro_keybind none = {
      AXIS_NONE, NO_BTN,
      RETRO_KEYBIND_ATTR(RETROK_UNKNOWN, NO_BTN, false) };
   const struct retro_keybind *auto_en = autob
      ? &autob[RARCH_ENABLE_HOTKEY] : &none;
   unsigned flags                     = 0;

   if (     en->joykey      != NO_BTN || en->joyaxis      != AXIS_NONE
         || auto_en->joykey != NO_BTN || auto_en->joyaxis != AXIS_NONE)
      flags |= INPUT_HK_PAD_ENABLER;
   if (RETRO_KEYBIND_KEY(en) != RETROK_UNKNOWN)
      flags |= INPUT_HK_KEY_ENABLER;
   if (     (RETRO_KEYBIND_VALID(en) || RETRO_KEYBIND_VALID(auto_en))
         && CHECK_INPUT_DRIVER_BLOCK_HOTKEY(en, auto_en))
      flags |= INPUT_HK_ENABLER;
   if (     menu->joykey != NO_BTN
         && (   auto_en->joykey == menu->joykey
             || auto_en->joykey == NO_BTN))
      flags |= INPUT_HK_MENU_BYPASS;
   if (RETRO_KEYBIND_VALID(menu))
      flags |= INPUT_HK_MENU_VALID;
   if (RETRO_KEYBIND_KEY(menu) == RETRO_KEYBIND_KEY(en))
      flags |= INPUT_HK_MENU_SHARES_KEY;

   hot->menu_key = (uint16_t)RETRO_KEYBIND_KEY(menu);
   hot->flags    = (uint8_t)flags;
   hot->autob    = autob;
   hot->gen      = gen;
}

/* As for the resolved pads: a change to a bind noughts the count the
 * answers were made at, and a read looks at that instead of loading
 * the binds' count to compare. Which profile the port is read by is
 * the caller's to say each time, and is compared each time. */
INPUT_NOINLINE static void input_port_hotkeys_remake(unsigned port,
      const struct retro_keybind *autob)
{
   unsigned gen = input_config_binds_generation() + 1;
   input_port_hotkeys_make(port, gen, autob);
   if (input_config_binds_generation() + 1 != gen)
      input_port_hotkeys[port].gen = 0;
}

static INLINE const input_port_hotkeys_t *input_port_hotkeys_get(
      unsigned port, const struct retro_keybind *autob)
{
   input_port_hotkeys_t *hot = &input_port_hotkeys[port];
   if (     !hot->gen
         || hot->autob != autob)
      input_port_hotkeys_remake(port, autob);
   return hot;
}

/* A bind has changed: what is kept by port and made from the binds is
 * not current. Called by input_config_binds_changed(), with the count.
 * Sixteen ports' worth of noughts, where every read of any of it
 * compared the count. */
void input_binds_kept_invalidate(void)
{
   unsigned port;
   input_keys_ports_at_poll = 0;
   input_remap_kept.valid   = false;
   for (port = 0; port < MAX_USERS; port++)
   {
      input_port_pads[port].gen     = 0;
      input_port_hotkeys[port].gen  = 0;
      input_share_hot[port].gen     = 0;
   }
}

/* The hotkeys' set for @port, made when its kept answers say it has
 * none: off the path of a frame, which tests the bit. The port that had
 * the set is told it no longer has; a port whose answers are worked out
 * again has lost the bit with them. */
INPUT_NOINLINE static void input_hotkey_set_make(unsigned port)
{
   unsigned i;
   input_hotkey_set_t *set           = &input_hotkey_set;
   /* the one set of hotkeys: the same binds for any port */
   const struct retro_keybind *binds = input_config_binds[0];

   if (set->port_plus1)
      input_port_hotkeys[set->port_plus1 - 1].flags &= ~INPUT_HK_HAS_SET;

   memset(set->valid,   0, sizeof(set->valid));
   memset(set->own_pad, 0, sizeof(set->own_pad));
   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      uint32_t bit = (1u << (i & 31));
      if (RETRO_KEYBIND_VALID(&binds[i]))
         set->valid[(i >> 5) - INPUT_HOT_FIRST_WORD]   |= bit;
      if (binds[i].joykey != NO_BTN || binds[i].joyaxis != AXIS_NONE)
         set->own_pad[(i >> 5) - INPUT_HOT_FIRST_WORD] |= bit;
      set->key[i - RARCH_FIRST_META_KEY] = (uint16_t)RETRO_KEYBIND_KEY(&binds[i]);
   }
   set->port_plus1                    = port + 1;
   input_port_hotkeys[port].flags    |= INPUT_HK_HAS_SET;
}

/* Entries: a hotkey or a command reached by something other than a
 * bind of its own.
 *
 * A hotkey has one bind: a key, and a button or an axis of the
 * controller. An entry says "these, held together, are that": some of
 * the RetroPad's buttons, a key, or both, and what they are - one of
 * the hotkeys, by its name, or a command that has no hotkey. It is
 * written in the configuration as
 *
 *    input_combo_1 = "l3+r3 : menu_toggle"
 *    input_combo_2 = "key_f9 : undo_load_state"
 *
 *    input_combo_3 = "start held 2s : exit_emulator"
 *
 * with the RetroPad's buttons by the names their binds have (b, y,
 * select, start, up, down, left, right, a, x, l, r, l2, r2, l3, r3), a
 * key as key_ and the name it has in a bind, a hotkey by the name its
 * bind has, and a command by a name in input_entry_commands[] below.
 * "held" and a time in seconds, to a tenth and up to 25, says the
 * sources must stay down that long first: by the clock, not by frames.
 * "pressed" and a percentage says how far in its buttons must be
 * pushed: for a trigger or a pressure-sensitive button, as the core
 * would read it. A button with no such reading counts as all the way.
 *
 *    input_combo_4 = "l2+r2 pressed 80% : macro_1"
 *
 * The entries are read on the port the hotkeys are read on, after the
 * hotkeys, and are held back by what holds a hotkey back: "Hotkey
 * Enable" not being held, for the kind of source - controller or
 * keyboard - that has an enabler; the keyboard being held by Game
 * Focus or a line of text; input waiting to be let go. A hotkey an
 * entry reaches is down while the entry's sources are; a command is
 * given once, when they go down, after the frame's input has been
 * gone through. With no entry there is one test a frame. */
#define INPUT_ENTRIES_MAX INPUT_ENTRY_ROWS

enum
{
   INPUT_ENTRY_HOTKEY = 1,
   INPUT_ENTRY_COMMAND,
   INPUT_ENTRY_MACRO      /* its number, and above that the user it plays for */
};

typedef struct
{
   uint16_t pad;      /* the RetroPad's buttons that must all be held; 0 for none */
   uint16_t key;      /* a key that must be down; RETROK_UNKNOWN for none */
   uint16_t target;   /* a hotkey's bind number, or a command */
   uint8_t  kind;
   uint8_t  number;   /* the N of its input_combo_N */
   uint8_t  hold;     /* tenths of a second its sources must stay down first; 0 for none */
   uint8_t  depth;    /* percent its buttons must be pushed in; 0 for any press */
} input_entry_t;

static struct
{
   input_entry_t entry[INPUT_ENTRIES_MAX];
   uint16_t keys[INPUT_ENTRIES_MAX];     /* the keys the entries name, for the driver */
   uint8_t  key_bind[INPUT_ENTRIES_MAX]; /* ... which are hotkeys' keys to it */
   uint16_t commands[INPUT_ENTRIES_MAX]; /* given this frame, to be carried out after it */
   retro_time_t since[INPUT_ENTRIES_MAX]; /* when entry n's sources went down, for one that is timed; 0 while up */
   uint16_t on;                          /* bit n: entry n's sources were all down when last looked at */
   uint8_t  work;                        /* bit 0: there are entries; bit 1: a capture runs - one load a frame */
   uint8_t  count;
   uint8_t  key_count;
   uint8_t  command_count;
   uint8_t slots[INPUT_ENTRIES_MAX]; /* one-based entry index per menu row */
} input_entries;

/* The commands an entry can reach: ones that have no hotkey and need
 * nothing told them. */
static const struct
{
   const char *name;
   uint16_t    cmd;
} input_entry_commands[] = {
   { "pause",           CMD_EVENT_PAUSE },
   { "unpause",         CMD_EVENT_UNPAUSE },
   { "undo_load_state", CMD_EVENT_UNDO_LOAD_STATE },
   { "undo_save_state", CMD_EVENT_UNDO_SAVE_STATE },
   { "save_config",     CMD_EVENT_MENU_SAVE_CURRENT_CONFIG }
};

/* Assigning by pressing: an entry's buttons are the RetroPad's buttons
 * held together, set by holding them.
 *
 * Started for an entry there is. First what is held when it starts -
 * the press that asked for it - is let go of; then what is pressed is
 * gathered for as long as anything is held, and when all of it is let
 * go the entry's buttons are those, its key and what it is staying as
 * they were. Five seconds with nothing pressed gives up and changes
 * nothing. While it runs the RetroPad's buttons it reads are taken
 * out of the frame's input, so the menu does not move under it and
 * nothing else is pressed by them. */
#define INPUT_ENTRY_CAPTURE_USEC 5000000

static struct
{
   retro_time_t deadline;
   uint16_t     seen;
   uint16_t     fresh_pad;  /* the buttons held for a number with no entry */
   uint8_t      number;     /* 0 while none runs */
   uint8_t      fresh_done; /* the number they were held for; 0 for none */
   bool         released;
   bool         fresh;      /* the number has no entry yet */
} input_entry_capture;

/* What the frame has to do for entries, made again when it changes:
 * the frame looks at this one byte and at nothing else of them. */
static void input_entries_work_update(void)
{
   input_entries.work = (uint8_t)((input_entries.count ? 1 : 0)
                      | (input_entry_capture.number ? 2 : 0));
}

void input_entries_clear(void)
{
   input_entry_capture.number  = 0;
   input_entries.work          = 0;
   input_entries.count         = 0;
   memset(input_entries.slots, 0, sizeof(input_entries.slots));
   input_entries.key_count     = 0;
   input_entries.command_count = 0;
   input_entries.on            = 0;
   memset(input_entries.since, 0, sizeof(input_entries.since));
}

unsigned input_entries_count(void)
{
   return input_entries.count;
}

/* One word of an entry, between @s and @end with the spaces at its
 * ends left off, copied into @out. Return the length or zero on failure. */
static size_t input_entry_word(const char *s, const char *end,
      char *out, size_t len)
{
   size_t n;
   while (s < end && (*s == ' ' || *s == '\t'))
      s++;
   while (end > s && (end[-1] == ' ' || end[-1] == '\t'))
      end--;
   n = (size_t)(end - s);
   if (!n || n >= len)
      return 0;
   memcpy(out, s, n);
   out[n] = '\0';
   return n;
}

/* " held 2s" or " pressed 80%" between @s and @end: its number, in
 * tenths of a second for @unit 's', in percent for '%'. 0 if it does
 * not read as one. */
static unsigned input_entry_amount(const char *s, const char *end,
      char unit)
{
   unsigned n  = 0;
   bool digits = false;
   while (s < end && *s == ' ')
      s++;
   for (; s < end && *s >= '0' && *s <= '9'; s++)
   {
      n      = n * 10 + (unsigned)(*s - '0');
      digits = true;
      if (n > 250)
         return 0;
   }
   if (unit == 's')
   {
      n *= 10;
      if (s < end && *s == '.')
      {
         s++;
         if (s >= end || *s < '0' || *s > '9')
            return 0;
         n += (unsigned)(*s - '0');
         s++;
      }
   }
   if (!digits || s >= end || *s != unit)
      return 0;
   for (s++; s < end; s++)
      if (*s != ' ' && *s != '\t')
         return 0;
   return n;
}

/* Targets are single identifiers. Borrow the trimmed span and keep
 * the configuration parser's 63-byte word limit. */
static bool input_entry_parse_target(input_entry_t *e, const char *word)
{
   const char *end;
   size_t n;
   unsigned i;
   while (*word == ' ' || *word == '\t')
      word++;
   end = word;
   while (*end && *end != ' ' && *end != '\t')
      end++;
   n = (size_t)(end - word);
   if (!n || n >= 64)
      return false;
   if (*end)
   {
      const char *tail = end;
      while (*tail == ' ' || *tail == '\t')
         tail++;
      if (*tail)
         return false;
   }

   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      const struct input_bind_map *bind = &input_config_bind_map[i];
      if (bind->base_size == n + 1
            && !memcmp(bind->base, word, n))
      {
         /* The enabler is held to reach the other hotkeys. */
         if (i == RARCH_ENABLE_HOTKEY)
            return false;
         e->kind   = INPUT_ENTRY_HOTKEY;
         e->target = (uint16_t)i;
         return true;
      }
   }
   if (n >= 6 && !memcmp(word, "macro_", 6))
   {
      /* a macro by its number, for the first user or the one after @ */
      unsigned number = 0, user = 1;
      const char *d   = word + 6;
      if (*d < '0' || *d > '9')
         return false;
      for (; *d >= '0' && *d <= '9'; d++)
         if ((number = number * 10 + (unsigned)(*d - '0')) > 255)
            return false;
      if (*d == '@')
      {
         user = 0;
         d++;
         if (*d < '0' || *d > '9')
            return false;
         for (; *d >= '0' && *d <= '9'; d++)
            if ((user = user * 10 + (unsigned)(*d - '0')) > MAX_USERS)
               return false;
      }
      if (d != end || !number || !user)
         return false;
      e->kind   = INPUT_ENTRY_MACRO;
      e->target = (uint16_t)(number | ((user - 1) << 8));
      return true;
   }
   for (i = 0; i < ARRAY_SIZE(input_entry_commands); i++)
   {
      const char *name = input_entry_commands[i].name;
      if (!strncmp(name, word, n) && !name[n])
      {
         e->kind   = INPUT_ENTRY_COMMAND;
         e->target = input_entry_commands[i].cmd;
         return true;
      }
   }
   return false;
}

/* An entry read from how the configuration writes it, "sources :
 * target", into @out. False if it does not read as one. */
static bool input_entry_parse(unsigned number, const char *spec,
      input_entry_t *out)
{
   char word[64];
   unsigned i;
   input_entry_t e;
   const char *colon = spec ? strchr(spec, ':') : NULL;
   /* where the sources end: at the colon, or at "held" or "pressed"
    * before it */
   const char *colon_src = colon;
   const char *s     = spec;

   if (!colon)
      return false;

   e.pad    = 0;
   e.key    = RETROK_UNKNOWN;
   e.number = (uint8_t)number;
   e.hold   = 0;
   e.depth  = 0;

   /* after what is held, either or both, in either order: "held 2s"
    * or "held 0.5s", a time in tenths; "pressed 80%" */
   {
      const char *h       = spec;
      const char *held    = NULL;
      const char *pressed = NULL;
      for (; h + 6 <= colon; h++)
      {
         if (!strncmp(h, " held ", 6))
            held = h;
         else if (h + 9 <= colon && !strncmp(h, " pressed ", 9))
            pressed = h;
      }
      if (held)
      {
         const char *end = (pressed && pressed > held) ? pressed : colon;
         unsigned tenths = input_entry_amount(held + 6, end, 's');
         if (!tenths || tenths > 250)
            return false;
         e.hold    = (uint8_t)tenths;
         colon_src = held;
      }
      if (pressed)
      {
         const char *end = (held && held > pressed) ? held : colon;
         unsigned pct    = input_entry_amount(pressed + 9, end, '%');
         if (!pct || pct > 100)
            return false;
         e.depth = (uint8_t)pct;
         if (pressed < colon_src)
            colon_src = pressed;
      }
   }

   /* what is held: words with + between them */
   while (s < colon_src)
   {
      const char *plus = (const char*)memchr(s, '+', (size_t)(colon_src - s));
      const char *end  = plus ? plus : colon_src;
      size_t word_len  = input_entry_word(s, end, word, sizeof(word));

      if (!word_len)
         return false;
      if (!strncmp(word, "key_", 4))
      {
         enum retro_key key = input_config_translate_str_to_rk(
               word + 4, word_len - 4);
         /* one key to an entry, and one there is */
         if (key == RETROK_UNKNOWN || key >= RETROK_LAST
               || e.key != RETROK_UNKNOWN)
            return false;
         e.key = (uint16_t)key;
      }
      else
      {
         for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
         {
            const char *base = input_config_bind_map_get_base(i);
            if (base && !strcmp(base, word))
               break;
         }
         if (i == RARCH_FIRST_CUSTOM_BIND)
            return false;
         e.pad |= (uint16_t)(1u << i);
      }
      s = end + 1;
   }
   if (!e.pad && e.key == RETROK_UNKNOWN)
      return false;

   if (!input_entry_parse_target(&e, colon + 1))
      return false;
   *out = e;
   return true;
}

/* The lines of the configuration that did not read as an entry or as
 * a macro, by number (bit N for input_combo_N, input_macro_N). A save
 * writes the ones there are and takes out the line of one there is
 * not; a line somebody wrote with a slip in it is neither, and is left
 * in the file as they wrote it, to be put right. It is theirs until
 * that number is set or taken out here. */
static uint32_t input_entries_unread;
static uint32_t input_macros_unread;

/* The keys the entries name, for the driver, made again from the
 * entries; and every entry counted as up, so that one whose sources
 * are down when the entries change is given when they next go down. */
INPUT_NOINLINE static void input_entries_changed(void)
{
   unsigned i;
   input_entries.key_count = 0;
   for (i = 0; i < input_entries.count; i++)
   {
      if (input_entries.entry[i].key == RETROK_UNKNOWN)
         continue;
      input_entries.keys[input_entries.key_count]       = input_entries.entry[i].key;
      input_entries.key_bind[input_entries.key_count++] = RARCH_FIRST_META_KEY;
   }
   input_entries.on = 0;
   memset(input_entries.since, 0, sizeof(input_entries.since));
   input_entries_work_update();
}

/* Menu rows use numbers 1 through 16. Higher configuration numbers
 * remain valid and uncommon enough to scan for. */
INPUT_NOINLINE static unsigned input_entry_find_other(unsigned number)
{
   unsigned i;
   for (i = 0; i < input_entries.count; i++)
      if (input_entries.entry[i].number == number)
         break;
   return i;
}

static INLINE unsigned input_entry_index(unsigned number)
{
   if (number - 1 < INPUT_ENTRIES_MAX)
   {
      unsigned slot = input_entries.slots[number - 1];
      return slot ? slot - 1 : input_entries.count;
   }
   return input_entry_find_other(number);
}

static INLINE input_entry_t *input_entry_find(unsigned number)
{
   unsigned i = input_entry_index(number);
   return i < input_entries.count ? &input_entries.entry[i] : NULL;
}

INPUT_NOINLINE static bool input_entry_store(const input_entry_t *entry)
{
   unsigned number = entry->number;
   unsigned i      = input_entry_index(number);
   if (i == input_entries.count)
   {
      if (input_entries.count >= INPUT_ENTRIES_MAX)
         return false;
      input_entries.count++;
      if (number - 1 < INPUT_ENTRIES_MAX)
         input_entries.slots[number - 1] = (uint8_t)(i + 1);
   }
   input_entries.entry[i] = *entry;
   if (number < 32)
      input_entries_unread &= ~((uint32_t)1 << number);
   input_entries_changed();
   return true;
}

/* Entry @number is what @spec says: the one of that number if there is
 * one, a new one if there is room. False, and nothing changed, if
 * @spec does not read as an entry or there is no room. */
bool input_entry_add(unsigned number, const char *spec)
{
   input_entry_t e;

   if (!number || number > 255 || !input_entry_parse(number, spec, &e))
      return false;
   return input_entry_store(&e);
}

static void input_entry_capture_end(const char *msg)
{
   input_entry_capture.number = 0;
   input_entries_work_update();
   if (msg)
      runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* For an entry there is, its buttons are set when they are let go.
 * For a number with no entry - an empty row - they are kept, to be
 * taken with input_entry_capture_take_fresh() and made an entry with
 * what it is to be (input_entry_set_from_pad()). */
bool input_entry_capture_start(unsigned number)
{
   unsigned i;
   if (!number || number > INPUT_ENTRIES_MAX)
      return false;
   for (i = 0; i < input_entries.count; i++)
      if (input_entries.entry[i].number == number)
         break;
   /* a new one only while there is room for it */
   if (i == input_entries.count && input_entries.count >= INPUT_ENTRIES_MAX)
      return false;
   input_entry_capture.fresh      = (i == input_entries.count);
   input_entry_capture.fresh_done = 0;
   input_entry_capture.number   = (uint8_t)number;
   input_entries_work_update();
   input_entry_capture.seen     = 0;
   input_entry_capture.released = false;
   input_entry_capture.deadline = cpu_features_get_time_usec()
      + INPUT_ENTRY_CAPTURE_USEC;
   return true;
}

bool input_entry_capture_running(void)
{
   return input_entry_capture.number != 0;
}

/* The buttons held on an empty row, once let go: true once, with the
 * row's number and them. */
bool input_entry_capture_take_fresh(unsigned *number, unsigned *pad)
{
   if (!input_entry_capture.fresh_done)
      return false;
   *number = input_entry_capture.fresh_done;
   *pad    = input_entry_capture.fresh_pad;
   input_entry_capture.fresh_done = 0;
   return true;
}

/* Whole seconds left before it gives up, rounded up: while nothing has
 * been pressed. 0 once something has, or when none runs. */
unsigned input_entry_capture_seconds_left(void)
{
   retro_time_t now = cpu_features_get_time_usec();
   if (     !input_entry_capture.number
         || input_entry_capture.seen
         || now >= input_entry_capture.deadline)
      return 0;
   return (unsigned)((input_entry_capture.deadline - now) / 1000000) + 1;
}

/* A frame of it, with the RetroPad's buttons the frame's input holds. */
INPUT_NOINLINE static void input_entry_capture_frame(input_bits_t *bits,
      retro_time_t now_us)
{
   unsigned held = bits->data[0] & 0xffff;
   unsigned i;

   /* none of them reaches anything else while this runs */
   bits->data[0] &= ~(uint32_t)0xffff;

   if (!input_entry_capture.released)
   {
      if (!held)
      {
         input_entry_capture.released = true;
         input_entry_capture.deadline = now_us + INPUT_ENTRY_CAPTURE_USEC;
      }
      return;
   }
   if (held)
   {
      input_entry_capture.seen |= (uint16_t)held;
      return;
   }
   if (!input_entry_capture.seen)
   {
      if (now_us >= input_entry_capture.deadline)
         input_entry_capture_end("Nothing was pressed: the combination is as it was.");
      return;
   }
   /* all let go: these are its buttons - kept, for an empty row */
   if (input_entry_capture.fresh)
   {
      input_entry_capture.fresh_pad  = input_entry_capture.seen;
      input_entry_capture.fresh_done = input_entry_capture.number;
      input_entry_capture_end(NULL);
      return;
   }
   for (i = 0; i < input_entries.count; i++)
      if (input_entries.entry[i].number == input_entry_capture.number)
      {
         input_entries.entry[i].pad = input_entry_capture.seen;
         input_entries_changed();
         if (input_entry_capture.number < 32)
            input_entries_unread &= ~((uint32_t)1 << input_entry_capture.number);
         break;
      }
   input_entry_capture_end(NULL);
}

/* Entry @number goes, and a line of that number that did not read
 * with it. False if there was neither. */
bool input_entry_remove(unsigned number)
{
   unsigned i;
   bool unread = number < 32
      && (input_entries_unread & ((uint32_t)1 << number)) != 0;
   if (number < 32)
      input_entries_unread &= ~((uint32_t)1 << number);
   i = input_entry_index(number);
   if (i == input_entries.count)
      return unread;
   if (input_entry_capture.number == number)
      input_entry_capture_end(NULL);
   if (number - 1 < INPUT_ENTRIES_MAX)
      input_entries.slots[number - 1] = 0;
   for (; i + 1 < input_entries.count; i++)
   {
      unsigned moved = input_entries.entry[i + 1].number;
      input_entries.entry[i] = input_entries.entry[i + 1];
      if (moved - 1 < INPUT_ENTRIES_MAX)
         input_entries.slots[moved - 1] = (uint8_t)(i + 1);
   }
   input_entries.count--;
   input_entries_changed();
   return true;
}

/* The RetroPad's buttons in @pad by the names their binds have, with
 * + between them, written at @s; how much was written. */
static size_t input_entry_pad_names(unsigned pad, char *s, size_t len)
{
   unsigned i;
   size_t at = 0;
   if (!len)
      return 0;
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND && pad && at < len - 1; i++, pad >>= 1)
   {
      const char *base;
      if (!(pad & 1) || !(base = input_config_bind_map_get_base(i)))
         continue;
      if (at)
         s[at++] = '+';
      while (*base && at < len - 1)
         s[at++] = *base++;
   }
   s[at] = '\0';
   return at;
}

/* Append a target name, reserving the last byte for the terminator. */
static size_t input_entry_append_target(char *s, size_t at, size_t limit,
      const char *name)
{
   if (at && at < limit)
      s[at++] = '|';
   while (at < limit && *name)
      s[at++] = *name++;
   return at;
}

/* Append a byte-sized number, counting even the digits that do not
 * fit. The caller reserves and writes the terminator. */
static size_t input_entry_append_byte(char *s, size_t at, size_t limit,
      unsigned value)
{
   unsigned digits = 1 + (value >= 10) + (value >= 100);
   size_t end = at + digits;
   do
   {
      if (--end < limit)
         s[end] = (char)('0' + value % 10);
      value /= 10;
   } while (end > at);
   return at + digits;
}

/* Return the full length like snprintf, even for a short menu buffer. */
static size_t input_entry_format_macro(char *s, size_t len, unsigned target)
{
   size_t at = strlcpy(s, "macro_", len);
   at = input_entry_append_byte(s, at, len - 1, target & 0xff);
   if (target >> 8)
   {
      if (at < len - 1)
         s[at] = '@';
      at = input_entry_append_byte(s, at + 1, len - 1, (target >> 8) + 1);
   }
   s[at < len ? at : len - 1] = '\0';
   return at;
}

/* What an entry can be, as the configuration names them, with | between
 * them: the hotkeys but the enabler, the commands, and the macros
 * there are. Its length. */
size_t input_entry_targets(char *s, size_t len)
{
   unsigned i;
   size_t at = 0;
   if (!len)
      return 0;
   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END && at < len - 1; i++)
   {
      const char *base = input_config_bind_map[i].base;
      if (i != RARCH_ENABLE_HOTKEY && base && *base)
         at = input_entry_append_target(s, at, len - 1, base);
   }
   for (i = 0; i < ARRAY_SIZE(input_entry_commands) && at < len - 1; i++)
      at = input_entry_append_target(s, at, len - 1, input_entry_commands[i].name);
   for (i = 0; i < input_macros.count && at < len - 1; i++)
   {
      if (at)
         s[at++] = '|';
      at += input_entry_format_macro(s + at, len - at, input_macros.macro[i].number);
      if (at >= len)
         return len - 1;
   }
   s[at] = '\0';
   return at;
}

/* What a target is called in the menu: a hotkey by its name there, a
 * command or a macro by its own. */
size_t input_entry_target_desc(const char *target, char *s, size_t len)
{
   unsigned i;
   static const char *command_desc[] = {
      "Pause", "Unpause", "Undo Load State", "Undo Save State",
      "Save Current Configuration" };
   if (!len)
      return 0;
   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      const char *base = input_config_bind_map[i].base;
      if (base && *base == *target && !strcmp(base, target))
         return strlcpy(s, input_config_bind_map_get_desc(i), len);
   }
   for (i = 0; i < ARRAY_SIZE(input_entry_commands); i++)
      if (!strcmp(input_entry_commands[i].name, target))
         return strlcpy(s, command_desc[i], len);
   if (!strncmp(target, "macro_", 6))
      return (size_t)snprintf(s, len, "Macro %s", target + 6);
   return strlcpy(s, target, len);
}

/* Entry @number made of the RetroPad's buttons in @pad and @target,
 * replacing the one of that number if there is one. */
bool input_entry_set_from_pad(unsigned number, unsigned pad,
      const char *target)
{
   input_entry_t e = {0};
   if (!number || number > 255 || !(uint16_t)pad || !target)
      return false;
   e.pad    = (uint16_t)pad;
   e.key    = RETROK_UNKNOWN;
   e.number = (uint8_t)number;
   return input_entry_parse_target(&e, target) && input_entry_store(&e);
}

/* Validate before replacing the target. Leave the sources, hold time
 * and button depth untouched on both success and failure. */
bool input_entry_set_target(unsigned number, const char *target)
{
   input_entry_t *entry = input_entry_find(number);
   input_entry_t e;
   if (!entry || !target)
      return false;
   e = *entry;
   if (!input_entry_parse_target(&e, target))
      return false;
   *entry = e;
   if (number < 32)
      input_entries_unread &= ~((uint32_t)1 << number);
   input_entries_changed();
   return true;
}

/* How long entry @number's sources must be held first, in tenths of a
 * second: 0 for at once. */
unsigned input_entry_hold(unsigned number)
{
   const input_entry_t *entry = input_entry_find(number);
   return entry ? entry->hold : 0;
}

/* ... and set: up to 25 seconds. False if there is no such entry. */
bool input_entry_set_hold(unsigned number, unsigned tenths)
{
   input_entry_t *entry;
   if (tenths > 250 || !(entry = input_entry_find(number)))
      return false;
   entry->hold = (uint8_t)tenths;
   if (number < 32)
      input_entries_unread &= ~((uint32_t)1 << number);
   input_entries_changed();
   return true;
}

/* How far in entry @number's buttons must be pushed, in percent: 0 for
 * any press. */
unsigned input_entry_depth(unsigned number)
{
   const input_entry_t *entry = input_entry_find(number);
   return entry ? entry->depth : 0;
}

/* ... and set. False if there is no such entry. */
bool input_entry_set_depth(unsigned number, unsigned percent)
{
   input_entry_t *entry;
   if (percent > 100 || !(entry = input_entry_find(number)))
      return false;
   entry->depth = (uint8_t)percent;
   if (number < 32)
      input_entries_unread &= ~((uint32_t)1 << number);
   input_entries_changed();
   return true;
}

static size_t input_entry_format_target(const input_entry_t *e,
      char *s, size_t len)
{
   unsigned i;
   if (e->kind == INPUT_ENTRY_HOTKEY)
      return strlcpy(s, input_config_bind_map_get_base(e->target), len);
   if (e->kind == INPUT_ENTRY_MACRO)
      return input_entry_format_macro(s, len, e->target);
   for (i = 0; i < ARRAY_SIZE(input_entry_commands); i++)
      if (input_entry_commands[i].cmd == e->target)
         return strlcpy(s, input_entry_commands[i].name, len);
   *s = '\0';
   return 0;
}

size_t input_entry_target(unsigned number, char *s, size_t len)
{
   const input_entry_t *e = input_entry_find(number);
   return e && len ? input_entry_format_target(e, s, len) : 0;
}

/* Entry @number as the configuration writes it, in @s; its length, 0
 * if there is no such entry. What input_entry_add() reads back as the
 * same entry. */
size_t input_entry_spec(unsigned number, char *s, size_t len)
{
   size_t at;
   const input_entry_t *e = input_entry_find(number);
   if (!e || !len)
      return 0;
   at = input_entry_pad_names(e->pad, s, len);
   if (e->key != RETROK_UNKNOWN)
   {
      at += strlcpy(s + at, at ? "+key_" : "key_", len - at);
      if (at < len)
         at += strlcpy(s + at,
               input_keymaps_get_key_name((enum retro_key)e->key), len - at);
   }
   if (e->hold && at < len)
   {
      at += strlcpy(s + at, " held ", len - at);
      at = input_entry_append_byte(s, at, len - 1, e->hold / 10);
      if (e->hold % 10)
      {
         if (at < len - 1)
            s[at] = '.';
         at = input_entry_append_byte(s, at + 1, len - 1, e->hold % 10);
      }
      if (at < len - 1)
         s[at++] = 's';
      s[at < len ? at : len - 1] = '\0';
   }
   if (e->depth && at < len)
   {
      at += strlcpy(s + at, " pressed ", len - at);
      at = input_entry_append_byte(s, at, len - 1, e->depth);
      if (at < len - 1)
         s[at++] = '%';
      s[at < len ? at : len - 1] = '\0';
   }

   if (at < len)
      at += strlcpy(s + at, " : ", len - at);
   if (at < len)
      at += input_entry_format_target(e, s + at, len - at);
   return at < len ? at : len - 1;
}

void input_macros_clear(void)
{
   unsigned user;
   for (user = 0; user < MAX_USERS; user++)
      if (input_macros.users & (1u << user))
         input_macro_stop(user);
   memset(input_macros.slots, 0, sizeof(input_macros.slots));
   input_macros.count     = 0;
   input_macros.pool_used = 0;
}

unsigned input_macros_count(void)
{
   return input_macros.count;
}

/* A macro, as the configuration writes it: steps with commas between,
 * each some buttons of the RetroPad with + between them, or - for
 * none, and the frames it lasts: "down 2, down+right 2, - 1, a 4".
 * False, and nothing added, if it does not read as one, is longer than
 * a macro may be, or there is no room left for its steps. */
INPUT_NOINLINE static bool input_macro_parse(const char *spec,
      input_macro_step_t *step, unsigned capacity, unsigned *count)
{
   unsigned i;
   unsigned steps = 0;
   const char *s = spec;

   if (!s || !*s)
      return false;

   for (;;)
   {
      const char *comma = s + strcspn(s, ",");
      const char *end   = comma;
      const char *sp;
      const char *b;
      unsigned frames   = 0;
      unsigned buttons  = 0;

      if (steps == capacity)
         return false;
      /* the frames: the last word of the step */
      while (end > s && (end[-1] == ' ' || end[-1] == '\t'))
         end--;
      sp = end;
      while (sp > s && sp[-1] >= '0' && sp[-1] <= '9')
         sp--;
      if (sp == end || sp == s || (sp[-1] != ' ' && sp[-1] != '\t'))
         return false;
      for (b = sp; b < end; b++)
         if ((frames = frames * 10 + (unsigned)(*b - '0')) > 0xffff)
            return false;
      if (!frames)
         return false;
      /* the buttons before them */
      b = s;
      while (b < sp)
      {
         const char *plus = (const char*)memchr(b, '+', (size_t)(sp - b));
         const char *bend = plus ? plus : sp;
         const char *name = b;
         const char *last = bend;
         size_t n;
         while (name < last && (*name == ' ' || *name == '\t'))
            name++;
         while (last > name && (last[-1] == ' ' || last[-1] == '\t'))
            last--;
         n = (size_t)(last - name);
         if (!n || n >= 64)
            return false;
         if (n != 1 || *name != '-')
         {
            for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
            {
               const char *base = input_config_bind_map_get_base(i);
               if (base && *base == *name && !strncmp(base, name, n) && !base[n])
                  break;
            }
            if (i == RARCH_FIRST_CUSTOM_BIND)
               return false;
            buttons |= (1u << i);
         }
         else if (plus || b != s)
            return false;   /* "-" is a step's only word */
         b = bend + 1;
      }
      step[steps].buttons = (uint16_t)buttons;
      step[steps].frames  = (uint16_t)frames;
      steps++;
      /* a comma is between two steps: not after the last */
      if (!*comma)
         break;
      s = comma + 1;
      if (!*s)
         return false;
   }
   *count = steps;
   return true;
}

/* Macro @number goes, and its steps' room with it. Whatever is playing
 * stops: the macros after it move up. False if there was none. */
bool input_macro_remove(unsigned number)
{
   unsigned m, i, user;
   unsigned first, count;
   bool unread = number < 32
      && (input_macros_unread & ((uint32_t)1 << number)) != 0;

   if (number < 32)
      input_macros_unread &= ~((uint32_t)1 << number);
   m = input_macro_index(number);
   if (m == input_macros.count)
      return unread;
   for (user = 0; user < MAX_USERS; user++)
      if (input_macros.users & (1u << user))
         input_macro_stop(user);
   first = input_macros.macro[m].first;
   count = input_macros.macro[m].count;
   memmove(&input_macros.pool[first], &input_macros.pool[first + count],
         (input_macros.pool_used - first - count) * sizeof(input_macros.pool[0]));
   input_macros.pool_used = (uint16_t)(input_macros.pool_used - count);
   if (number - 1 < INPUT_MACROS_MAX)
      input_macros.slots[number - 1] = 0;
   for (i = m; i + 1 < input_macros.count; i++)
   {
      unsigned moved = input_macros.macro[i + 1].number;
      if (moved - 1 < INPUT_MACROS_MAX)
         input_macros.slots[moved - 1] = (uint8_t)(i + 1);
      input_macros.macro[i]       = input_macros.macro[i + 1];
      input_macros.macro[i].first = (uint16_t)(input_macros.macro[i].first - count);
   }
   input_macros.count--;
   return true;
}

/* Publish only complete, validated steps at the end of the pool. */
INPUT_NOINLINE static void input_macro_keep(unsigned number, unsigned steps)
{
   input_macros.macro[input_macros.count].first  = input_macros.pool_used;
   input_macros.macro[input_macros.count].count  = (uint8_t)steps;
   input_macros.macro[input_macros.count].number = (uint8_t)number;
   input_macros.pool_used                        = (uint16_t)(input_macros.pool_used + steps);
   input_macros.count++;
   if (number - 1 < INPUT_MACROS_MAX)
      input_macros.slots[number - 1] = input_macros.count;
   if (number < 32)
      input_macros_unread &= ~((uint32_t)1 << number);
}

/* A new macro, @number: false if there is one of that number already,
 * @spec does not read as a macro, or there is no room. */
INPUT_NOINLINE bool input_macro_add(unsigned number, const char *spec)
{
   unsigned steps;
   unsigned room = INPUT_MACRO_POOL - input_macros.pool_used;
   if (!number || number > 255 || !room
         || input_macros.count >= INPUT_MACROS_MAX
         || input_macro_index(number) != input_macros.count)
      return false;
   if (room > INPUT_MACRO_STEPS_MAX)
      room = INPUT_MACRO_STEPS_MAX;
   if (!input_macro_parse(spec, input_macros.pool + input_macros.pool_used,
            room, &steps))
      return false;
   input_macro_keep(number, steps);
   return true;
}

/* Macro @number is what @spec says, whether or not there was one of
 * that number. False, and nothing changed, if @spec does not read as a
 * macro or there is no room for it even with the old one gone. */
bool input_macro_set(unsigned number, const char *spec)
{
   unsigned i, steps;
   unsigned old_steps;
   input_macro_step_t step[INPUT_MACRO_STEPS_MAX];

   if (!number || number > 255)
      return false;
   i = input_macro_index(number);
   if (i == input_macros.count)
      return input_macro_add(number, spec);

   /* A replacement may need the old steps' space. Validate it before
    * moving any live steps or stopping playback. */
   old_steps = input_macros.macro[i].count;
   if (!input_macro_parse(spec, step, INPUT_MACRO_STEPS_MAX, &steps)
         || input_macros.pool_used - old_steps + steps > INPUT_MACRO_POOL)
      return false;
   input_macro_remove(number);
   memcpy(input_macros.pool + input_macros.pool_used, step,
         steps * sizeof(step[0]));
   input_macro_keep(number, steps);
   return true;
}

/* Macro @number as the configuration writes it, in @s; its length, 0
 * if there is no such macro. What input_macro_add() reads back as the
 * same macro. */
INPUT_NOINLINE size_t input_macro_spec(unsigned number, char *s, size_t len)
{
   unsigned m, i;
   size_t at = 0;

   m = input_macro_index(number);
   if (m == input_macros.count || !len)
      return 0;
   /* Reserve the terminator. A truncated row keeps the leading digits
    * of its final frame count, just as the configuration text does. */
   len--;
   for (i = 0; i < input_macros.macro[m].count && at < len; i++)
   {
      const input_macro_step_t *st =
         &input_macros.pool[input_macros.macro[m].first + i];
      unsigned frames = st->frames;
      unsigned digits, j;
      if (i)
      {
         s[at++] = ',';
         if (at == len)
            break;
         s[at++] = ' ';
         if (at == len)
            break;
      }
      if (st->buttons)
         at += input_entry_pad_names(st->buttons, s + at, len - at + 1);
      else
         s[at++] = '-';
      if (at == len)
         break;
      s[at++] = ' ';
      digits = 1 + (frames >= 10) + (frames >= 100)
            + (frames >= 1000) + (frames >= 10000);
      if (digits > len - at)
      {
         do
         {
            frames /= 10;
            digits--;
         } while (digits > len - at);
      }
      for (j = digits; j; j--)
      {
         s[at + j - 1] = (char)('0' + frames % 10);
         frames /= 10;
      }
      at += digits;
   }
   s[at] = '\0';
   return at;
}

/* Keep the keys inline so the menu can borrow them without a table
 * of pointers. Both prefixes have the same length. */
#define INPUT_ROW_KEYS(prefix) { \
   prefix "1",  prefix "2",  prefix "3",  prefix "4", \
   prefix "5",  prefix "6",  prefix "7",  prefix "8", \
   prefix "9",  prefix "10", prefix "11", prefix "12", \
   prefix "13", prefix "14", prefix "15", prefix "16" }
const char input_entry_keys[2][INPUT_ENTRY_ROWS][sizeof("input_combo_16")] = {
   INPUT_ROW_KEYS("input_combo_"),
   INPUT_ROW_KEYS("input_macro_")
};
#undef INPUT_ROW_KEYS

/* The entries and macros there are, written into the configuration as
 * it reads them back; and the line of any that there is not, taken
 * out, so that one removed stays removed. */
void input_entries_write(void *data)
{
   unsigned i;
   char spec[512];
   config_file_t *conf = (config_file_t*)data;

   if (!conf)
      return;
   for (i = 1; i <= INPUT_ENTRIES_MAX; i++)
   {
      const char *key = input_entry_keys[0][i - 1];
      if (input_entry_spec(i, spec, sizeof(spec)))
         config_set_string(conf, key, spec);
      else if (!(input_entries_unread & ((uint32_t)1 << i)))
         config_unset(conf, key);
   }
   for (i = 1; i <= INPUT_MACROS_MAX; i++)
   {
      const char *key = input_entry_keys[1][i - 1];
      if (input_macro_spec(i, spec, sizeof(spec)))
         config_set_string(conf, key, spec);
      else if (!(input_macros_unread & ((uint32_t)1 << i)))
         config_unset(conf, key);
   }
}

/* The entries and macros that are not what @base_data, the main
 * configuration, has for them: written into an override's, as nothing if
 * there is none any more. A line that was not read stays out of it. */
void input_entries_write_changed(void *data, void *base_data)
{
   unsigned i, kind;
   char spec[512];
   config_file_t *conf = (config_file_t*)data;
   config_file_t *base = (config_file_t*)base_data;

   for (kind = 0; kind < 2; kind++)
   {
      uint32_t unread = kind ? input_macros_unread : input_entries_unread;
      for (i = 1; i <= INPUT_ENTRY_ROWS; i++)
      {
         const char *key = input_entry_keys[kind][i - 1];
         const struct config_entry_list *entry =
            base ? config_get_entry(base, key) : NULL;
         *spec = '\0';
         if (     !(kind ? input_macro_spec(i, spec, sizeof(spec))
                         : input_entry_spec(i, spec, sizeof(spec)))
               && (unread & ((uint32_t)1 << i)))
            continue;
         if (!string_is_equal(spec, entry && entry->value ? entry->value : ""))
            config_set_string(conf, key, spec);
      }
   }
}

/* The configuration's entries and macros, in place of the ones there
 * are: input_combo_1 and input_macro_1 and up, as many as there is
 * room for. */
void input_entries_read(void *data)
{
   unsigned i;
   config_file_t *conf = (config_file_t*)data;

   input_entries_clear();
   input_macros_clear();
   input_entries_unread = 0;
   input_macros_unread  = 0;
   if (!conf)
      return;
   for (i = 1; i <= INPUT_MACROS_MAX; i++)
   {
      const char *key = input_entry_keys[1][i - 1];
      struct config_entry_list *entry = config_get_entry_len(conf, key,
            sizeof("input_macro_1") - 1 + (i >= 10));
      if (!entry || !entry->value || !*entry->value)
         continue;
      if (!input_macro_add(i, entry->value))
         input_macros_unread |= (uint32_t)1 << i;
      if (input_macros_unread & ((uint32_t)1 << i))
         RARCH_WARN("[Input] %s = \"%s\" is not read: it wants steps"
               " with commas between, each \"buttons with + between"
               " them, or -, and a number of frames\".\n",
               key, entry->value);
   }
   for (i = 1; i <= INPUT_ENTRIES_MAX; i++)
   {
      const char *key = input_entry_keys[0][i - 1];
      struct config_entry_list *entry = config_get_entry_len(conf, key,
            sizeof("input_combo_1") - 1 + (i >= 10));
      if (!entry || !entry->value || !*entry->value)
         continue;
      if (!input_entry_add(i, entry->value))
         input_entries_unread |= (uint32_t)1 << i;
      if (input_entries_unread & ((uint32_t)1 << i))
         RARCH_WARN("[Input] %s = \"%s\" is not read: it wants"
               " \"buttons and a key with + between them : a hotkey"
               " or a command\".\n", key, entry->value);
   }
}

/* This frame's Hotkey Enable is held on a sharer only: the hotkeys'
 * block is lifted for its own pad, and an entry with a key is still
 * held back, as with nobody sharing. Made by the hotkey pass. */
static bool input_hotkey_share_only;

/* The entries gone through, once a frame, after the ports have been:
 * with what is held of the RetroPad as the hotkeys' combinations have
 * always had it - the buttons delivered this frame - and the keys of
 * the port the hotkeys are read on. */
INPUT_NOINLINE static void input_entries_frame(
      input_driver_state_t *input_st,
      const input_device_driver_t *joypad,
      unsigned port, bool device_merge,
      input_bits_t *p_new_state, retro_time_t now_us)
{
   unsigned i;
   unsigned n               = 0;
   uint32_t down            = 0;
   uint16_t on              = 0;
   uint16_t timed           = 0;   /* sources down, its time not yet up */
   unsigned held16          = p_new_state->data[0] & 0xffff;
   input_driver_t *input    = input_st->current_driver;
   bool kb_blocked          = (input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED) != 0;
   bool wait                = (input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE) != 0;
   bool no_enabler          = (input_st->flags & INP_FLAG_BLOCK_HOTKEY) != 0;
   const input_port_hotkeys_t *hk;
   bool pad_enabler, key_enabler;
   rarch_joypad_info_t joypad_info;
   settings_t *settings     = config_get_ptr();

   if (port >= MAX_USERS)
      port = 0;
   joypad_info.axis_threshold = settings->floats.input_player_axis_threshold[port];
   joypad_info.joy_idx        = settings->uints.input_joypad_index[port];
   if (joypad_info.joy_idx >= MAX_USERS)
      joypad_info.joy_idx     = 0;
   joypad_info.auto_binds     = input_autoconf_binds[joypad_info.joy_idx];

   /* which kind of source has an enabler, as the hotkey pass has it */
   hk          = input_port_hotkeys_get(port, joypad_info.auto_binds);
   pad_enabler = (hk->flags & INPUT_HK_PAD_ENABLER) != 0;
   key_enabler = (hk->flags & INPUT_HK_KEY_ENABLER) != 0;
   if (device_merge && (pad_enabler || key_enabler))
      pad_enabler = key_enabler = true;

   if (input_entries.key_count && !kb_blocked && input)
   {
      if (input->keys_down)
         input->keys_down(input_st->current_data, port,
               input_entries.keys, input_entries.key_bind,
               input_entries.key_count, &down);
      else
         for (i = 0; i < input_entries.key_count; i++)
            if (input_state_wrap(input, input_st->current_data,
                     joypad, &joypad_info,
                     (const retro_keybind_set *)input_config_binds,
                     kb_blocked,
                     port, RETRO_DEVICE_KEYBOARD, 0,
                     input_entries.keys[i]))
               down |= (1u << i);
   }

   for (i = 0; i < input_entries.count; i++)
   {
      const input_entry_t *e = &input_entries.entry[i];
      bool all               = true;

      if (e->pad && (held16 & e->pad) != e->pad)
         all = false;
      /* pushed far enough in: as the core reads the button. One held
       * through something with no reading of how far - a key - reads
       * 0, and counts as all the way. */
      else if (e->depth && e->pad)
      {
         unsigned k;
         int16_t need = (int16_t)(e->depth * 327);
         for (k = 0; k < RARCH_FIRST_CUSTOM_BIND; k++)
         {
            int16_t v;
            if (!(e->pad & (1u << k)))
               continue;
            v = input_joypad_analog_button(port, input_st->port_deadzone[port][1],
                  settings->floats.input_player_analog_sensitivity[port],
                  joypad, &joypad_info, k, &input_config_binds[port][k]);
            if (v && v < need)
            {
               all = false;
               break;
            }
         }
      }
      if (e->key != RETROK_UNKNOWN)
      {
         if (!((down >> n) & 1))
            all = false;
         n++;
      }
      if (!all)
         continue;
      /* held back with the hotkeys: by the enabler of its kind of
       * source not being held ... */
      if (     (   no_enabler
                || (e->key != RETROK_UNKNOWN && input_hotkey_share_only))
            && (   (e->pad && pad_enabler)
                || (e->key != RETROK_UNKNOWN && key_enabler)))
         continue;
      /* one that is timed counts from when its sources went down, and
       * is not down until they have been for its time */
      if (e->hold)
      {
         if (!input_entries.since[i])
            input_entries.since[i] = now_us ? now_us : 1;
         if (now_us - input_entries.since[i]
               < (retro_time_t)e->hold * 100000)
         {
            timed |= (uint16_t)(1u << i);
            continue;
         }
      }
      on |= (uint16_t)(1u << i);
      /* ... and while input waits to be let go, when it counts as
       * down already and is given again only after it has been up */
      if (wait)
         continue;
      if (e->kind == INPUT_ENTRY_HOTKEY)
         BIT256_SET_PTR(p_new_state, e->target);
      else if (input_entries.on & (1u << i))
         continue;   /* given when it went down: not again while it stays */
      else if (e->kind == INPUT_ENTRY_MACRO)
         input_macro_start(e->target & 0xff, e->target >> 8);
      else if (input_entries.command_count < INPUT_ENTRIES_MAX)
         input_entries.commands[input_entries.command_count++] = e->target;
   }
   /* a timed one whose sources are up, or held back, starts over */
   for (i = 0; i < input_entries.count; i++)
      if (     input_entries.since[i]
            && !((on | timed) & (1u << i)))
         input_entries.since[i] = 0;
   input_entries.on = on;
}

/* The commands the entries gave this frame, carried out: after the
 * frame's input has been gone through, since a command may start the
 * drivers again. */
INPUT_NOINLINE static void input_entries_commands(void)
{
   unsigned i;
   unsigned count = input_entries.command_count;
   uint16_t commands[INPUT_ENTRIES_MAX];

   memcpy(commands, input_entries.commands, sizeof(commands));
   input_entries.command_count = 0;
   for (i = 0; i < count; i++)
      command_event((enum event_command)commands[i], NULL);
}

/* "Hotkey Enable Tap Delay": the game buttons the hotkey enabler is
 * also bound to are kept from the core until it is known whether a
 * hotkey follows. A tap is played on release, a hold passes after the
 * delay, and a hotkey swallows it. */
enum
{
   ENABLER_TAP_IDLE = 0,
   ENABLER_TAP_HELD,
   ENABLER_TAP_PASS,
   ENABLER_TAP_SWALLOW,
   ENABLER_TAP_PLAY
};

typedef struct
{
   retro_time_t since;
   uint16_t     frames;   /* held; then left to play */
   uint8_t      state;
} input_enabler_tap_user_t;

static struct
{
   input_enabler_tap_user_t user[MAX_USERS]; /* each taps its own */
   retro_bits_t solo;     /* hotkeys only sharers fired */
   unsigned     gen;      /* binds generation + 1 the mask was made at */
   uint32_t     down;     /* users holding their own enabler, by bit */
   uint32_t     hot;      /* users whose tap a hotkey swallows */
   uint32_t     busy;     /* users not idle */
   uint32_t     pass;     /* users whose hold is the game's */
   uint32_t     read;     /* users whose enabler the hotkey pass read */
   uint32_t     idle;     /* of those, the idle ones */
   uint16_t     mask;     /* the hotkey port's */
   uint16_t     withhold;
   uint16_t     force;
   uint16_t     idle_mask; /* the idle ones' */
   uint8_t      port;     /* core port */
   uint8_t      hotkey_port;
} input_enabler_tap;

static INPUT_FORCEINLINE void input_keys_pressed(
      unsigned port,
      unsigned hotkey_port,
      bool is_menu,
      unsigned libretro_device,
      unsigned input_hotkey_block_delay,
      const uint8_t *direct,
      input_bits_t *p_new_state,
      const retro_keybind_set *binds,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      uint32_t share,
      bool input_hotkey_device_merge)
{
   uint32_t maybe_held[(RARCH_BIND_LIST_END + 31) / 32];
   uint32_t sources = 0;
   unsigned hot_word;
   unsigned i;
   int32_t ret                    = 0;
   input_driver_state_t *input_st = &input_driver_st;
   /* RetroPad buttons held this frame, for wait_release_mask pruning */
   uint16_t held_now              = 0;
   input_hotkey_block_t blk;
   bool enable_hotkey_pressed     = false;
   bool own_enabled               = false;
   /* of @share, those holding Hotkey Enable (and on their own pad),
    * those it lets through, and those with one of their own */
   uint32_t share_enabled         = 0;
   uint32_t share_pad             = 0;
   uint32_t share_open            = 0;
   uint32_t share_enablers        = 0;
   uint8_t block_mode;
   bool any_pressed               = false;
   /* what the tables say of this port's hotkeys, as of the last
    * change to a bind (input_port_hotkeys_t) */
   const input_port_hotkeys_t *hk;
   bool libretro_hotkey_set;
   bool keyboard_hotkey_set;

   if (!binds || port >= MAX_USERS)
      return;

   hk                  = input_port_hotkeys_get(port,
         joypad_info->auto_binds);
   libretro_hotkey_set = (hk->flags & INPUT_HK_PAD_ENABLER) != 0;
   keyboard_hotkey_set = (hk->flags & INPUT_HK_KEY_ENABLER) != 0;

   if (     input_hotkey_device_merge
         && (libretro_hotkey_set || keyboard_hotkey_set))
      libretro_hotkey_set = keyboard_hotkey_set = true;

   /* Cache once - flag does not change during a single poll */
   {
      bool kb_blocked = !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED);

   if (share && port == hotkey_port)
   {
      share_enablers   = input_share_enablers(share);
      /* Device Merge: a sharer with none waits for the keyboard's */
      if (     input_hotkey_device_merge
            && (hk->flags & INPUT_HK_KEY_ENABLER))
         share_enablers = share;
   }
   if (     (port == hotkey_port)
         && ((hk->flags & INPUT_HK_ENABLER) || share_enablers))
   {
      own_enabled      = (hk->flags & INPUT_HK_ENABLER)
         && input_state_wrap(
            input_st->current_driver,
            input_st->current_data,
            joypad,
            joypad_info,
            binds,
            kb_blocked,
            port, RETRO_DEVICE_JOYPAD, 0,
            RARCH_ENABLE_HOTKEY) != 0;
      if (share)
         share_enabled = input_hotkey_shared_held(input_st, joypad, binds,
               port, share,
               RARCH_ENABLE_HOTKEY, kb_blocked);
      input_enabler_tap.read = ((hk->flags & INPUT_HK_ENABLER)
            ? 1U << port : 0) | share;
      input_hotkey_share_only = share_enabled && !own_enabled
         && (hk->flags & INPUT_HK_ENABLER);
      if (own_enabled || share_enabled)
      {
         enable_hotkey_pressed = true;
         if (own_enabled)
            input_enabler_tap.down |= 1U << port;
         if (share_enabled)
         {
            share_pad = input_hotkey_shared_pad_enabled(
                  joypad, share_enabled);
            input_enabler_tap.down |= share_pad;
         }
         if (input_st->input_hotkey_block_counter < input_hotkey_block_delay)
            input_st->input_hotkey_block_counter++;
         /* held past the tap delay, it is the game's button */
         else if (   !input_enabler_tap.down
                  || (input_enabler_tap.down & ~input_enabler_tap.pass))
            input_st->flags |= INP_FLAG_BLOCK_LIBRETRO_INPUT;
      }
      else if (hk->flags & INPUT_HK_ENABLER)
         input_st->flags |= INP_FLAG_BLOCK_HOTKEY;
   }

   /* While the wait is clear nothing has been captured; the first
    * frame it is armed (here, or by the menu bind / dialog paths)
    * captures whatever is held below. */
   if (!(input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE))
      input_st->wait_release_mask[port] = 0xFFFF;

#ifdef HAVE_MENU
   /* Prevent triggering menu actions after binding */
   if (     !(input_st->flags & INP_FLAG_MENU_PRESS_PENDING)
         && input_st->held_bits_phase)
      input_st->flags |= INP_FLAG_WAIT_INPUT_RELEASE;
#endif

   /* Check libretro input if emulated device type is active,
    * except device type must be always active in menu. The port's
    * device is the caller's to give: it has the settings in hand, and
    * asking for them again here was a call a port, every frame. */
   if (     !(input_st->flags & INP_FLAG_BLOCK_LIBRETRO_INPUT)
         && !(!is_menu && !libretro_device))
   {
      input_driver_t *input = input_st->current_driver;
      if (input && input->keys_down)
         ret = input_port_button_mask(input, input_st->current_data,
               joypad, joypad_info, kb_blocked, port, is_menu ? &sources : NULL);
      else
      {
         ret = input_state_wrap_slow(input, input_st->current_data,
               joypad, joypad_info, binds, kb_blocked, port,
               RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
         sources = (uint16_t)ret;
      }
   }

#ifdef HAVE_MENU
   if (is_menu)
   {
      struct menu_state *menu = menu_state_get_ptr();
      uint32_t pressed = sources & ~menu->legend_held[port];
      menu->legend_held[port] = sources;
      if (pressed)
      {
         menu->legend_port = port;
         menu->legend_keyboard = (pressed >> 16) != 0;
         menu->legend_pointer = false;
      }
   }
#endif

   /* what a controller or a key holds is not the overlay's alone */
   input_st->system_buttons_not_overlay |= (uint16_t)ret;

   {
      /* The RetroPad's sixteen in one word: what the controller and
       * the keys hold, and what a command interface, the remote pad or
       * the overlay holds. They were gone through a button at a time,
       * each asking every other source in turn. */
      unsigned held    = ((unsigned)ret & 0xffff)
         | input_pad_buttons_other_sources(input_st);
      unsigned deliver = held;

      if (held)
         any_pressed   = true;
      held_now        |= (uint16_t)held;
      /* Only the buttons the wait was armed against are held
       * back; a button pressed after arming is delivered, so a
       * button that stays down (rear-touch triggers, a stuck or
       * remapped key) cannot lock out the rest of the pad. */
      if (input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE)
      {
         unsigned back = held & input_st->wait_release_mask[port];
         deliver      &= ~back;
         /* a command's is nobody's held button */
         for (; back && !kb_blocked; back &= back - 1)
            if (input_command_presses(input_st, compat_ctz(back)))
               deliver |= back & (0u - back);
      }
      p_new_state->data[0] |= deliver;
   }

   /* Drop released buttons from the captured set; on the arming
    * frame this narrows 0xFFFF down to what is actually held. */
   input_st->wait_release_mask[port] &= held_now;

   /* Allow menu toggle to bypass 'enable_hotkey' when it is
    * not part of the usual buttons, unless 'enable_hotkey'
    * is set in autoconf. */
   if (     !any_pressed
         && !(input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE)
         && (hk->flags & INPUT_HK_MENU_BYPASS))
   {
      /* Ignore keyboard menu toggle button and check
       * joypad menu toggle button for pressing
       * it without 'enable_hotkey', because Guide button
       * is not part of the usual buttons. */
      i = RARCH_MENU_TOGGLE;

      if (!((hk->flags & INPUT_HK_MENU_VALID)
            && input_state_wrap(
                  input_st->current_driver,
                  input_st->current_data,
                  joypad,
                  joypad_info,
                  binds,
                  !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED),
                  port, RETRO_DEVICE_KEYBOARD, 0,
                  hk->menu_key)))
      {
         bool bit_pressed = (hk->flags & INPUT_HK_MENU_VALID)
               && input_state_wrap(
                     input_st->current_driver,
                     input_st->current_data,
                     joypad,
                     joypad_info,
                     binds,
                     !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED),
                     port, RETRO_DEVICE_JOYPAD, 0, i);

         /* Bypass only from an idle pad: with another pad's Hotkey
          * Enable held, the hotkey user's buttons were not read for
          * any_pressed. */
         if (bit_pressed && share_enabled && !own_enabled)
            bit_pressed = input_users_pad_idle(input_st, joypad, binds,
                  1U << port, kb_blocked) != 0;
         /* a sharer's only where it has no Hotkey Enable of its own */
         if (     !bit_pressed
               && (share & ~share_enablers)
               && (hk->flags & INPUT_HK_MENU_VALID))
            bit_pressed = input_users_pad_idle(input_st, joypad, binds,
                  input_hotkey_shared_held(input_st, joypad, binds,
                     port,
                     share & ~share_enablers, i, kb_blocked),
                  kb_blocked) != 0;

         if (     bit_pressed
               || (i == RARCH_MENU_TOGGLE && input_st->platform_menu_button)
               || input_keys_pressed_other_sources(input_st, i, p_new_state))
         {
            if (!(input_st->flags & INP_FLAG_MENU_PRESS_PENDING))
               input_st->flags &= ~INP_FLAG_MENU_PRESS_CANCEL;

            input_st->flags |= INP_FLAG_MENU_PRESS_PENDING;
         }
         else if (input_st->flags & INP_FLAG_MENU_PRESS_PENDING)
            /* Also set 'enable_hotkey' to prevent hotkey delay untrigger */
            BIT256_SET_PTR(p_new_state, RARCH_ENABLE_HOTKEY);
      }
   }

   /* Ignore hotkey block delay when menu toggle and hotkey enabler share the same key */
   if (     !any_pressed
         && !(input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE)
         && !(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED)
         && (hk->flags & INPUT_HK_MENU_SHARES_KEY))
   {
      i = RARCH_MENU_TOGGLE;

      /* The two share a key where neither has one, too - every port but
       * the first, as the binds come - and "no key" was then asked of
       * the driver like any other, each frame for each of them. No key
       * is not a key that can be down. */
      if (     (hk->flags & INPUT_HK_MENU_VALID)
            && hk->menu_key != RETROK_UNKNOWN
            && input_state_wrap(
                  input_st->current_driver,
                  input_st->current_data,
                  joypad,
                  joypad_info,
                  binds,
                  !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED),
                  port, RETRO_DEVICE_KEYBOARD, 0,
                  hk->menu_key))
         input_st->flags |= INP_FLAG_MENU_PRESS_PENDING;
      else if (input_st->flags & INP_FLAG_MENU_PRESS_PENDING)
         /* Also set 'enable_hotkey' to prevent hotkey delay untrigger */
         BIT256_SET_PTR(p_new_state, RARCH_ENABLE_HOTKEY);
   }

   /* Hotkeys are only relevant for the first user or core port */
   if (port != hotkey_port)
      return;

   /* Hotkeys are blocked by "Hotkey Enable" not being held: all of
    * them where the controller and the keyboard both have an enabler,
    * one by one where only one of them has. Which it is, is settled
    * here; whether a hotkey is blocked is asked when one is pressed
    * (input_hotkey_blocked()). */
   /* the hotkeys' own binds, for this port */
   if (!(hk->flags & INPUT_HK_HAS_SET))
      input_hotkey_set_make(port);

   blk.input_st            = input_st;
   blk.binds               = binds;
   blk.joypad              = joypad;
   blk.joypad_info         = joypad_info;
   blk.port                = port;
   blk.user                = MAX_USERS;
   blk.enable_blocked      = -1;
   blk.libretro_hotkey_set = libretro_hotkey_set;
   blk.keyboard_hotkey_set = keyboard_hotkey_set;
   blk.is_menu             = is_menu;
   block_mode              = (libretro_hotkey_set && keyboard_hotkey_set) ? 1 : 2;
   blk.mode                = !(input_st->flags & INP_FLAG_BLOCK_HOTKEY) ? 0
      : block_mode;
   /* each controller's hotkeys go by its own Hotkey Enable: a sharer's
    * are let through while it holds its own, or where it has none (but
    * see Device Merge) */
   if (     !blk.mode && enable_hotkey_pressed && !own_enabled
         && (hk->flags & INPUT_HK_ENABLER))
      blk.mode             = block_mode;
   share_open              = share_enabled | (share & ~share_enablers);
   /* no enabler of its own: nothing blocks the port's, Game Focus too */
   if (!libretro_hotkey_set && !keyboard_hotkey_set)
      blk.mode             = 0;

   /* Which hotkeys anything could be holding: all that is gone through
    * below. The rest have nothing to do here - but for the menu toggle,
    * which acts on being let go and is always among them. */
   input_hotkeys_maybe_held(input_st, port, joypad_info, share, maybe_held);

   /* Only the hotkeys in it are gone through, lowest first as before:
    * a word of it at a time, a set bit at a time. Going through all
    * sixty to test each one's bit was most of what was left here. */
   for (hot_word = RARCH_FIRST_META_KEY >> 5;
         hot_word < (RARCH_BIND_LIST_END + 31) / 32; hot_word++)
   {
      uint32_t hot = maybe_held[hot_word];

      /* none below the first hotkey, none past the last bind */
      if (hot_word == (RARCH_FIRST_META_KEY >> 5))
         hot &= ~(uint32_t)0 << (RARCH_FIRST_META_KEY & 31);
      if (hot_word == (RARCH_BIND_LIST_END >> 5) && (RARCH_BIND_LIST_END & 31) != 0)
         hot &= ((uint32_t)1 << (RARCH_BIND_LIST_END & 31)) - 1;

      for (; hot; hot &= hot - 1)
      {
         bool other_pressed;
         bool bit_pressed;
         uint32_t shared_pressed;

         i = (hot_word << 5) + (unsigned)compat_ctz(hot);

         other_pressed = input_keys_pressed_other_sources(input_st, i, p_new_state);
         bit_pressed   = INPUT_HOT_BIT(input_hotkey_set.valid, i)
               && input_state_wrap(
                     input_st->current_driver,
                     input_st->current_data,
                     joypad,
                     joypad_info,
                     binds,
                     kb_blocked,
                     port, RETRO_DEVICE_JOYPAD, 0,
                     i);
         shared_pressed = (share && INPUT_HOT_BIT(input_hotkey_set.valid, i))
               ? input_hotkey_shared_held(input_st, joypad, binds,
                     port, share, i,
                     kb_blocked)
               : 0;

         if (     bit_pressed
               || shared_pressed
               || other_pressed
               || (i == RARCH_MENU_TOGGLE && input_st->platform_menu_button))
         {
            any_pressed = true;
            /* Down while input waits to be let go: passed over, as it
             * was - and the wait goes on for it. The wait ended when
             * the RetroPad's buttons were up, whatever the hotkeys
             * were doing, and a hotkey still down then was taken as
             * pressed: F held through a change to fullscreen changed
             * it back. Not the enabler, which is held to reach the
             * others. */
            /* A captured controller button must not block a new quit
             * press. The runloop's per-control hold still suppresses
             * a quit key held across a menu/window transition. Nor is
             * a command held at all. Bind capture keeps its blanket
             * wait until it has finished. */
            if ((input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE)
                  && (kb_blocked
                     || (     i != RARCH_QUIT_KEY
                           && !input_command_presses(input_st, i))))
            {
#ifdef HAVE_MENU
               /* kept in the hold's own byte, which the wait is armed
                * from each frame: nothing is added to a frame on which
                * no hotkey is down under a wait */
               if (i != RARCH_ENABLE_HOTKEY)
                  input_st->held_bits_phase |= INPUT_HELD_HOTKEY;
#endif
               continue;
            }

            if (libretro_hotkey_set || keyboard_hotkey_set || share_enablers)
            {
               /* Do not block "other source" (input overlay) presses */
               if (     !other_pressed
                     && !BIT_GET(direct, i)
                     && (   (shared_pressed && !bit_pressed)
                         || input_hotkey_blocked(&blk, i))
                     && !input_hotkey_shared_passes(&blk, shared_pressed,
                           share_open, share_enablers, i))
                  continue;
            }

            /* Set menu toggle on release */
            if (i == RARCH_MENU_TOGGLE)
            {
               if (!(input_st->flags & INP_FLAG_MENU_PRESS_PENDING))
               {
                  input_st->flags |=  INP_FLAG_MENU_PRESS_PENDING;
                  input_st->flags &= ~INP_FLAG_MENU_PRESS_CANCEL;
               }
               continue;
            }
            else if (i != RARCH_ENABLE_HOTKEY)
            {
               if ((input_st->flags & (INP_FLAG_MENU_PRESS_PENDING
                        | INP_FLAG_MENU_PRESS_CANCEL)) != INP_FLAG_MENU_PRESS_PENDING
                     || other_pressed
                     || !((shared_pressed && !bit_pressed)
                        ? input_share_uses_enable(&blk, shared_pressed, i)
                        : input_hotkey_uses_enable(&blk, i, kb_blocked)))
                  input_st->flags |= INP_FLAG_MENU_PRESS_CANCEL;

               /* Game Focus toggle is always allowed, so it must clear menu cancel */
               if (i == RARCH_GAME_FOCUS_TOGGLE)
                  input_st->flags &= ~INP_FLAG_MENU_PRESS_CANCEL;
            }

            BIT256_SET_PTR(p_new_state, i);

            /* for Tap Delay: whose tap it swallows */
            if (i != RARCH_ENABLE_HOTKEY)
            {
               uint32_t fired = shared_pressed & share_open;
               input_enabler_tap.hot |= fired;
               /* the keyboard's Enable opened it: its tap too */
               if (fired & share_enablers & ~share_pad)
                  input_enabler_tap.hot |= 1U << port;
               if (shared_pressed && !bit_pressed && !other_pressed)
                  BIT256_SET(input_enabler_tap.solo, i);
            }
         }
         else
         {
            if (i == RARCH_MENU_TOGGLE)
            {
               /* Untrigger menu if press was shorter than hotkey block delay */
               if (      (input_st->flags & INP_FLAG_MENU_PRESS_PENDING)
                     && !(input_st->flags & INP_FLAG_MENU_PRESS_CANCEL)
                     && !BIT256_GET_PTR(p_new_state, RARCH_ENABLE_HOTKEY)
                     && input_st->input_hotkey_block_counter
                     && input_st->input_hotkey_block_counter < input_hotkey_block_delay)
                  input_st->flags &= ~INP_FLAG_MENU_PRESS_PENDING;

               if (input_st->flags & INP_FLAG_MENU_PRESS_PENDING)
               {
                  /* Forget menu press if any other hotkey was pressed */
                  if (!(input_st->flags & INP_FLAG_MENU_PRESS_CANCEL))
                     BIT256_SET_PTR(p_new_state, i);

                  input_st->flags &= ~(INP_FLAG_MENU_PRESS_PENDING | INP_FLAG_MENU_PRESS_CANCEL);
               }
            }
         }

      }
   }

   if (     (input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE)
         && !input_st->wait_release_mask[port])
      input_st->flags &= ~INP_FLAG_WAIT_INPUT_RELEASE;

   if (     ((input_st->flags & INP_FLAG_BLOCK_HOTKEY) || share_enablers)
         && !enable_hotkey_pressed)
      input_st->input_hotkey_block_counter = 0;

   } /* kb_blocked scope */
}

void input_driver_shader_sensors_ref(void)
{
   retro_atomic_inc_int(&input_driver_st.shader_sensor_readers);
}

void input_driver_shader_sensors_unref(void)
{
   retro_atomic_dec_int(&input_driver_st.shader_sensor_readers);
}

void input_driver_shader_sensors_sync(unsigned *counted, unsigned n)
{
   if (*counted != n)
      (void)retro_atomic_fetch_add_int(&input_driver_st.shader_sensor_readers,
            (int)n - (int)*counted);
   *counted = n;
}

/* What the poll has published, one per frame. Never waits. One reader. */
const float *input_driver_sensor_snapshot_borrow(uint64_t frame)
{
   return input_sensor_snap_borrow_frame(&input_driver_st.sensor_snap,
         frame);
}

#ifdef HAVE_THREADS
static void input_key_lane_poll(void);
#endif

/* RetroPad buttons a first press is looked for on: all but the d-pad. */
#define INPUT_FIRST_PRESS_BUTTONS ( \
        ((1U << RARCH_FIRST_CUSTOM_BIND) - 1) \
      & ~(  (1U << RETRO_DEVICE_ID_JOYPAD_UP) \
          | (1U << RETRO_DEVICE_ID_JOYPAD_DOWN) \
          | (1U << RETRO_DEVICE_ID_JOYPAD_LEFT) \
          | (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT)))
/* in first_press_pending: no press, every unmapped user gets its own port */
#define INPUT_FIRST_PRESS_GIVE_UP (1U << 31)
/* in first_press_pending: a controller began or stopped playing as
 * another user's player; the core is told its controllers again */
#define INPUT_FIRST_PRESS_ANNOUNCE (1U << 30)
static bool input_first_press_blocked(void);

#ifdef HAVE_BSV_MOVIE
/* The replay is over: said by the code that reads it, which is handed
 * the replay and not the input state. */
void bsv_movie_set_end(void)
{
   input_driver_st.bsv_movie_state.flags |= BSV_FLAG_MOVIE_END;
}

#ifdef HAVE_NETWORKING
/* ===== BEGIN netplay BSV frontend ===== */
bsv_movie_t *input_driver_netplay_bsv_recording(void)
{
   bsv_movie_t *movie = input_driver_st.bsv_movie_state_handle;
   uint16_t flags = input_driver_st.bsv_movie_state.flags;
   if (   movie && BSV_MOVIE_IS_NETPLAY(movie)
       && (flags & BSV_FLAG_MOVIE_RECORDING)
       && !(flags & BSV_FLAG_MOVIE_END))
      return movie;
   return NULL;
}

void input_driver_netplay_bsv_stop(const char *reason, bool checkpoint_failed)
{
   bsv_movie_t *movie = input_driver_st.bsv_movie_state_handle;
   if (!movie)
      movie = input_driver_st.bsv_movie_state_next_handle;
   if (movie && BSV_MOVIE_IS_NETPLAY(movie))
   {
      /* Finish outside the netplay synchronization callback. */
      movie->netplay_error = reason;
      input_driver_st.bsv_movie_state.flags |= BSV_FLAG_MOVIE_END;
      if (checkpoint_failed)
         task_notify_fire(&input_driver_st.bsv_movie_op, NULL,
               "Failed to capture the netplay checkpoint.");
   }
}

bool input_driver_netplay_bsv_take_checkpoint(void)
{
   if (!(input_driver_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_FORCE_CHECKPOINT))
      return false;
   input_driver_st.bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_FORCE_CHECKPOINT;
   return true;
}

bool input_driver_netplay_bsv_next_frame(uint8_t **state, size_t *size,
      bool forced)
{
   bool success;
   bsv_movie_next_frame_from_state(&input_driver_st, state, size);
   success = !(input_driver_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END);
   if (forced)
      task_notify_fire(&input_driver_st.bsv_movie_op, NULL,
            success ? NULL : "Failed to write the netplay checkpoint.");
   return success;
}

bool input_driver_bsv_stop_recording(void)
{
   if (!(input_driver_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING))
      return false;
   return movie_stop_record(&input_driver_st);
}
/* ===== END netplay BSV frontend ===== */
#endif
#endif

/* The settings a driver reads, by name. A driver does not take the
 * settings (config_get_ptr()) and pick a field out: what drivers
 * depend on is this list, and the layout of the settings is the
 * frontend's business. Each answers with the default before the
 * settings are there. */
unsigned input_config_get_mouse_index(unsigned port)
{
   settings_t *settings = config_get_ptr();
   return (settings && port < MAX_USERS)
      ? settings->uints.input_mouse_index[port] : 0;
}

unsigned input_config_get_joypad_index(unsigned port)
{
   settings_t *settings = config_get_ptr();
   return (settings && port < MAX_USERS)
      ? settings->uints.input_joypad_index[port] : port;
}

unsigned input_config_get_rumble_gain(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->uints.input_rumble_gain : DEFAULT_RUMBLE_GAIN;
}

bool input_device_ignored(uint16_t vid, uint16_t pid)
{
   settings_t *settings = config_get_ptr();
   return input_ignore_devices_check(
         settings ? settings->arrays.input_ignore_devices : NULL, vid, pid);
}

#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
bool input_config_get_nowinkey_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_nowinkey_enable;
}
#endif

#ifdef HAVE_VIDEO_WINDOWS
bool input_config_get_video_windows_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.video_windows_enable;
}
#endif

#if defined(_WIN32) && defined(HAVE_WINRAWINPUT)
bool input_config_get_keyboard_background(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_keyboard_background;
}

bool input_config_get_winraw_xinput_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_winraw_xinput_enable;
}

bool input_config_get_winraw_player_lights(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_winraw_player_lights;
}
#endif

#ifdef HAVE_SDL3
bool input_config_get_sdl3_system_keyboard(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_sdl3_system_keyboard;
}
#endif

/* Sensors are allowed; and they are, until the settings say not. */
bool input_config_get_sensors_enable(void)
{
   settings_t *settings = config_get_ptr();
   return !settings || settings->bools.input_sensors_enable;
}

unsigned input_config_get_block_timeout(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->uints.input_block_timeout : 0;
}

/* The device itself may vibrate, where it can. */
bool input_config_get_device_vibration(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.enable_device_vibration;
}

#if defined(__linux__) && !defined(ANDROID)
/* From the kernel's Bluetooth sockets, whose headers come with BlueZ's
 * library and are not needed for this: an HCI socket and the adapter
 * information it answers, struct hci_dev_info, whose first bytes are
 * the adapter's number, its name and its address (least significant
 * byte first), with its flags (bit 0: up) after. */
#define INPUT_AF_BLUETOOTH  31
#define INPUT_BTPROTO_HCI   1
#define INPUT_HCIGETDEVINFO _IOR('H', 211, int)
#define INPUT_HCI_MAX_DEVS  16
#elif defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
/* The Bluetooth API's, loaded when asked for: it is in bthprops.cpl from
 * XP SP2 on (and BluetoothApis.dll from 8 on), and where it is not, there
 * is no address to give. Declared here, not from bluetoothapis.h, which
 * older SDKs do not have. */
typedef struct
{
   DWORD dwSize;
} input_bt_find_radio_params_t;

typedef struct
{
   DWORD dwSize;
   union
   {
      ULONGLONG ullLong;
      BYTE rgBytes[6];
   } address;
   WCHAR szName[248];
   ULONG ulClassofDevice;
   USHORT lmpSubversion;
   USHORT manufacturer;
} input_bt_radio_info_t;

typedef char input_bt_radio_info_size[
   (sizeof(input_bt_radio_info_t) == 520) ? 1 : -1];

typedef HANDLE (WINAPI *input_bt_find_first_radio_t)(
      const input_bt_find_radio_params_t*, HANDLE*);
typedef DWORD  (WINAPI *input_bt_get_radio_info_t)(
      HANDLE, input_bt_radio_info_t*);
typedef BOOL   (WINAPI *input_bt_find_radio_close_t)(HANDLE);
#endif

bool input_bluetooth_host_address(uint8_t *addr, char *name, size_t len)
{
#if defined(__linux__) && !defined(ANDROID)
   uint8_t info[128];
   unsigned dev;
   bool found = false;
   int fd     = socket(INPUT_AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC,
         INPUT_BTPROTO_HCI);

   if (fd < 0)
      return false;
   /* the first adapter that is up, or else the first there is */
   for (dev = 0; dev < INPUT_HCI_MAX_DEVS; dev++)
   {
      unsigned i;
      uint32_t flags;
      bool up;
      uint16_t id = (uint16_t)dev;
      memset(info, 0, sizeof(info));
      memcpy(info, &id, sizeof(id));
      if (ioctl(fd, INPUT_HCIGETDEVINFO, info) < 0)
         continue;
      memcpy(&flags, info + 16, sizeof(flags));
      up = (flags & 1) != 0;
      if (found && !up)
         continue;
      for (i = 0; i < 6; i++)
         addr[i] = info[15 - i];
      if (name && len)
      {
         char n[9];
         memcpy(n, info + 2, 8);
         n[8] = '\0';
         strlcpy(name, n, len);
      }
      found = true;
      if (up)
         break;
   }
   close(fd);
   return found;
#elif defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   input_bt_find_first_radio_t find_first;
   input_bt_get_radio_info_t   get_info;
   input_bt_find_radio_close_t find_close;
   input_bt_find_radio_params_t params;
   input_bt_radio_info_t info;
   HANDLE radio = NULL;
   HANDLE find;
   bool found   = false;
   HMODULE lib  = LoadLibraryA("bthprops.cpl");

   if (!lib && !(lib = LoadLibraryA("BluetoothApis.dll")))
      return false;
   find_first = (input_bt_find_first_radio_t)GetProcAddress(lib,
         "BluetoothFindFirstRadio");
   get_info   = (input_bt_get_radio_info_t)GetProcAddress(lib,
         "BluetoothGetRadioInfo");
   find_close = (input_bt_find_radio_close_t)GetProcAddress(lib,
         "BluetoothFindRadioClose");

   if (find_first && get_info && find_close)
   {
      params.dwSize = sizeof(params);
      if ((find = find_first(&params, &radio)))
      {
         memset(&info, 0, sizeof(info));
         info.dwSize = sizeof(info);
         if (get_info(radio, &info) == ERROR_SUCCESS)
         {
            unsigned i;
            for (i = 0; i < 6; i++)
               addr[i] = info.address.rgBytes[5 - i];
            if (name && len)
            {
               *name = '\0';
               WideCharToMultiByte(CP_UTF8, 0, info.szName, -1,
                     name, (int)len, NULL, NULL);
               name[len - 1] = '\0';
            }
            found = true;
         }
         CloseHandle(radio);
         find_close(find);
      }
   }
   FreeLibrary(lib);
   return found;
#else
   return false;
#endif
}

bool input_driver_get_bt_host(unsigned pad, uint8_t *addr)
{
   const input_device_driver_t *joypad = input_driver_st.primary_joypad;
   return joypad && joypad->get_bt_host && joypad->get_bt_host(pad, addr);
}

bool input_driver_set_bt_host(unsigned pad, const uint8_t *addr)
{
   const input_device_driver_t *joypad = input_driver_st.primary_joypad;
   return joypad && joypad->set_bt_host && joypad->set_bt_host(pad, addr);
}

#ifdef ANDROID
bool input_config_get_stylus_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_stylus_enable;
}

bool input_config_get_stylus_require_contact_for_click(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_stylus_require_contact_for_click;
}

bool input_config_get_stylus_hover_moves_pointer(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_stylus_hover_moves_pointer;
}

unsigned input_config_get_stylus_pressure_sensitivity(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->uints.input_stylus_pressure_sensitivity : 0;
}

bool input_config_get_android_disconnect_workaround(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.android_input_disconnect_workaround;
}

/* The physical keyboard the user named, as "vid:pid", or "". */
const char *input_config_get_android_physical_keyboard(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->arrays.input_android_physical_keyboard : "";
}
#endif

unsigned input_config_get_split_joycon(unsigned port)
{
   settings_t *settings = config_get_ptr();
   return (settings && port < MAX_USERS)
      ? settings->uints.input_split_joycon[port] : 0;
}

bool input_config_get_backtouch_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_backtouch_enable;
}

bool input_config_get_backtouch_toggle(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_backtouch_toggle;
}

bool input_config_get_keyboard_gamepad_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_keyboard_gamepad_enable;
}

bool input_config_get_small_keyboard_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.input_small_keyboard_enable;
}

unsigned input_config_get_keyboard_gamepad_mapping_type(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->uints.input_keyboard_gamepad_mapping_type : 0;
}

/* The screensaver is to be kept away. */
bool input_config_get_suspend_screensaver_enable(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.ui_suspend_screensaver_enable;
}

#ifdef GEKKO
unsigned input_config_get_mouse_scale(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->uints.input_mouse_scale : 1;
}
#endif

#ifdef UDEV_TOUCH_SUPPORT
bool input_config_get_touch_vmouse_pointer(void)
{ settings_t *s = config_get_ptr(); return s && s->bools.input_touch_vmouse_pointer; }
bool input_config_get_touch_vmouse_mouse(void)
{ settings_t *s = config_get_ptr(); return s && s->bools.input_touch_vmouse_mouse; }
bool input_config_get_touch_vmouse_touchpad(void)
{ settings_t *s = config_get_ptr(); return s && s->bools.input_touch_vmouse_touchpad; }
bool input_config_get_touch_vmouse_trackball(void)
{ settings_t *s = config_get_ptr(); return s && s->bools.input_touch_vmouse_trackball; }
bool input_config_get_touch_vmouse_gesture(void)
{ settings_t *s = config_get_ptr(); return s && s->bools.input_touch_vmouse_gesture; }
#endif

/* A joypad driver puts a port back on a controller: on the Wii and
 * GameCube, port 1 on the first pad when only one is left. */
void input_config_set_joypad_index(unsigned port, unsigned idx)
{
   settings_t *settings = config_get_ptr();
   input_config_binds_changed();
   if (settings && port < MAX_USERS)
      settings->uints.input_joypad_index[port] = idx;
}

/* An input driver that found no device at all, on the very first
 * start, before there is a configuration file: the configured input
 * driver becomes @ident, so that the next start does not come up with
 * the same driver and nothing to control it with. Returns whether this
 * is such a start and it was done. */
bool input_driver_first_start_fallback(const char *ident)
{
   settings_t *settings = config_get_ptr();
   if (!settings || !settings->bools.menu_show_start_screen || !ident)
      return false;
   strlcpy(settings->arrays.input_driver, ident,
         sizeof(settings->arrays.input_driver));
   return true;
}

/* An overlay is switched on and one is chosen. */
bool input_config_overlay_configured(void)
{
   settings_t *settings = config_get_ptr();
   return     settings
           && settings->bools.input_overlay_enable
           && *settings->paths.path_overlay;
}

/* The joypad driver the user chose, or NULL. */
const char *input_config_get_joypad_driver(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->arrays.input_joypad_driver : NULL;
}

const char *input_config_get_keyboard_layout(void)
{
   settings_t *settings = config_get_ptr();
   return settings ? settings->arrays.input_keyboard_layout : "";
}

/* The directory of controller profiles, or NULL when profiles are
 * switched off or there is none. */
const char *input_config_get_autoconfig_dir(void)
{
   settings_t *settings = config_get_ptr();
   if (     !settings
         || !settings->bools.input_autodetect_enable
         || settings->paths.directory_autoconfig[0] == '\0')
      return NULL;
   return settings->paths.directory_autoconfig;
}

#ifdef HAVE_TEST_DRIVERS
/* The script of the test input driver, or of the test joypad driver. */
const char *input_config_get_test_input_file(bool joypad)
{
   settings_t *settings = config_get_ptr();
   if (!settings)
      return "";
   return joypad ? settings->paths.test_input_file_joypad
                 : settings->paths.test_input_file_general;
}
#endif

/* What a driver may ask the frontend, and tell it, without taking its
 * state: each is one thing, by name. A driver that needs something
 * that is not here gets a call added here, not the state pointer. */

/* The platform's own on-screen keyboard: whether there is one to show,
 * and whether it is up. */
void input_driver_set_native_keyboard_available(bool available)
{
   if (available)
      input_driver_st.flags |=  INP_FLAG_NATIVE_KB_AVAIL;
   else
      input_driver_st.flags &= ~INP_FLAG_NATIVE_KB_AVAIL;
}

void input_driver_set_native_keyboard_shown(bool shown)
{
   if (shown)
      input_driver_st.flags |=  INP_FLAG_NATIVE_KB_SHOWN;
   else
      input_driver_st.flags &= ~INP_FLAG_NATIVE_KB_SHOWN;
}

bool input_driver_native_keyboard_shown(void)
{
   return (input_driver_st.flags & INP_FLAG_NATIVE_KB_SHOWN) != 0;
}

/* A line of text is being typed: the keys go to it and not to the
 * binds. */
bool input_driver_keyboard_mapping_blocked(void)
{
   return (input_driver_st.flags & INP_FLAG_KB_MAPPING_BLOCKED) != 0;
}

bool input_driver_keyboard_line_enabled(void)
{
   return input_driver_st.keyboard_line.enabled;
}

/* The line of text being typed, for whoever draws it: its bytes, or
 * NULL when there is none, and in @cursor where the cursor stands in
 * them, which is never past their end. */
const char *input_driver_keyboard_line_view(size_t *cursor)
{
   const input_keyboard_line_t *line = &input_driver_st.keyboard_line;
   if (cursor)
      *cursor = (line->ptr > line->size) ? line->size : line->ptr;
   return line->buffer;
}

unsigned input_driver_keyboard_line_state(void)
{
   const input_keyboard_line_t *line = &input_driver_st.keyboard_line;
   return (line->select_all ? INPUT_KEYBOARD_LINE_SELECTED : 0)
        | (line->rtl        ? INPUT_KEYBOARD_LINE_RTL      : 0);
}

void input_driver_keyboard_line_changed(void)
{
   input_keyboard_line_t *line = &input_driver_st.keyboard_line;
   line->rtl = line->buffer
      && input_keyboard_text_rtl(line->buffer, line->size);
}

bool input_driver_keyboard_line_selected(void)
{
   return input_driver_st.keyboard_line.select_all;
}

/* The keys go to the text and not to the on-screen keyboard: the text
 * box has the focus (Tab moves it). */
bool input_driver_keyboard_textbox_focus(void)
{
   return input_driver_st.osk_textbox_focus;
}

/* Text is put at the end of the line being typed, as if typed. */
void input_driver_keyboard_line_append(const char *utf8, size_t len)
{
   if (utf8 && len)
      input_keyboard_line_append(&input_driver_st.keyboard_line, utf8, len);
}

/* What the open line is for, kept for the platform keyboards. */
static char input_text_entry_label_buf[256];
static enum input_text_type input_text_entry_type_val;

#if defined(HAVE_COCOATOUCH) || defined(ANDROID)
/* Seed a newly opened line directly in the storage the platform borrows.
 * Set fixed before presenting the keyboard, which may call back into us. */
bool input_keyboard_line_init_native(struct input_keyboard_line *line,
      const char *initial_text)
{
   size_t len;
   char *buffer = (char*)malloc(INPUT_NATIVE_KEYBOARD_BUFFER_SIZE);
   if (!buffer)
      return false;

   len = strlcpy(buffer, initial_text ? initial_text : "",
         INPUT_NATIVE_KEYBOARD_BUFFER_SIZE);
   line->buffer   = buffer;
   line->capacity = INPUT_NATIVE_KEYBOARD_BUFFER_SIZE - 1;
   line->size     = len > line->capacity ? line->capacity : len;
   line->ptr      = line->size;
   line->rtl      = len && input_keyboard_text_rtl(initial_text, len);
   line->fixed    = true;
   return true;
}
#endif

/* A line of text is opened for @cb, after any line that was open is let
 * go. Returns where the line's buffer pointer is kept, which the menu
 * reads its text through. The keys go to the line, not to the binds,
 * from here until it is closed.
 *
 * @label and @type say what the line is for. A platform with a keyboard
 * of its own that edits the line in place - iOS, and Android when its
 * system keyboard is chosen - has it brought up here, with them. The
 * others look at input_driver_keyboard_line_enabled() and ask for the
 * label and type. */
const char **input_driver_text_entry_open(void *userdata,
      input_keyboard_line_complete_t cb,
      const char *label, enum input_text_type type, const char *initial_text)
{
   const char **buffer;

   input_keyboard_line_free(&input_driver_st);
   if (label)
      strlcpy(input_text_entry_label_buf, label,
            sizeof(input_text_entry_label_buf));
   else
      input_text_entry_label_buf[0] = '\0';
   input_text_entry_type_val = type;

   buffer = input_keyboard_start_line(userdata,
         &input_driver_st.keyboard_line, cb);
   input_keyboard_capture_hold(INPUT_KEYBOARD_CAPTURE_TEXT);
#if defined(HAVE_COCOATOUCH)
   if (ios_keyboard_start(&input_driver_st.keyboard_line, label, initial_text))
      return buffer;
#elif defined(ANDROID)
   if (     config_get_ptr()->bools.input_android_system_keyboard
         && android_keyboard_start(&input_driver_st.keyboard_line,
               label, initial_text))
      return buffer;
#endif

   if (!string_is_empty(initial_text))
   {
      input_driver_keyboard_line_append(initial_text, strlen(initial_text));
      input_driver_st.keyboard_line.select_all =
            input_driver_st.keyboard_line.size > 0;
   }
   return buffer;
}

const char *input_driver_text_entry_label(void)
{
   return input_text_entry_label_buf;
}

enum input_text_type input_driver_text_entry_type(void)
{
   return input_text_entry_type_val;
}

/* The line of text is emptied; it stays open. */
void input_driver_keyboard_line_clear(void)
{
   input_keyboard_line_clear(&input_driver_st);
}

/* How long the line of text is, in bytes. */
size_t input_driver_keyboard_line_length(void)
{
   return input_driver_st.keyboard_line.size;
}

/* A key of the on-screen keyboard is pressed: @word goes to the line,
 * or the key changes the page (@osk_idx). */
void input_driver_osk_press(enum osk_type *osk_idx, int ptr,
      bool show_symbol_pages, const char *word, size_t len)
{
   input_event_osk_append(&input_driver_st.keyboard_line, osk_idx,
         &input_driver_st.osk_last_codepoint,
         &input_driver_st.osk_last_codepoint_len,
         ptr, show_symbol_pages, word, len);
}

/* A character typed by a platform's touch keyboard: to the line, and
 * remembered as the last one typed, as the on-screen keyboard's are. */
void input_driver_keyboard_line_type(const char *word, size_t len)
{
   if (input_driver_st.keyboard_line.select_all && len)
      input_driver_st.osk_textbox_focus = true;
   input_keyboard_line_append(&input_driver_st.keyboard_line, word, len);
   osk_update_last_codepoint(&input_driver_st.osk_last_codepoint,
         &input_driver_st.osk_last_codepoint_len, word);
}

void input_driver_set_keyboard_textbox_focus(bool focus)
{
   input_driver_st.osk_textbox_focus = focus;
}

/* Who has the keyboard, when it is not the binds and the hotkeys.
 *
 * "Keyboard mapping blocked" was one flag that three things set and
 * five places cleared: Game Focus, a line of text being typed, and the
 * menu waiting for the key to bind. Whichever ended first cleared it
 * for the others - typing a line with Game Focus on gave the keys back
 * to the binds with Game Focus still on, and turning Game Focus off
 * gave them back in the middle of a line. It is the pointer's capture
 * over again (input_pointer_capture_hold()), and is kept the same way:
 * each holder holds and releases under its own name, and the flag -
 * which is what every reader still tests, at no more cost - is set
 * while anyone holds. */
static uint8_t input_keyboard_capture_reasons;

static void input_keyboard_capture_apply(void)
{
   if (input_keyboard_capture_reasons)
      input_driver_st.flags |=  INP_FLAG_KB_MAPPING_BLOCKED;
   else
      input_driver_st.flags &= ~INP_FLAG_KB_MAPPING_BLOCKED;
}

void input_keyboard_capture_hold(unsigned reasons)
{
   input_keyboard_capture_reasons |= (uint8_t)reasons;
   input_keyboard_capture_apply();
}

void input_keyboard_capture_release(unsigned reasons)
{
   input_keyboard_capture_reasons &= (uint8_t)~reasons;
   input_keyboard_capture_apply();
}

/* A line of text is being typed - and not Game Focus, nor the menu
 * waiting for a key: for a driver that shows a keyboard on screen. */
bool input_driver_text_entry_active(void)
{
   return (input_keyboard_capture_reasons & INPUT_KEYBOARD_CAPTURE_TEXT) != 0;
}

/* The menu is waiting for the key to bind, or is done waiting: the
 * keys are not the binds' and the hotkeys' meanwhile. */
void input_driver_set_keyboard_mapping_blocked(bool blocked)
{
   if (blocked)
      input_keyboard_capture_hold(INPUT_KEYBOARD_CAPTURE_BIND);
   else
      input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_BIND);
}

/* Every key and button is to be let go before input counts again. */
void input_driver_set_wait_input_release(bool wait)
{
   if (wait)
      input_driver_st.flags |=  INP_FLAG_WAIT_INPUT_RELEASE;
   else
      input_driver_st.flags &= ~INP_FLAG_WAIT_INPUT_RELEASE;
}

bool input_driver_waiting_input_release(void)
{
   return (input_driver_st.flags & INP_FLAG_WAIT_INPUT_RELEASE) != 0;
}

/* Each key pressed goes to @cb first, for the capture of a bind; NULL
 * stops it. */
void input_driver_set_keyboard_press_cb(input_keyboard_press_t cb,
      void *data)
{
   input_driver_st.keyboard_press_cb   = cb;
   input_driver_st.keyboard_press_data = data;
}

/* The core's input is blocked, or the hotkeys are not: for the menu,
 * which gives way to the hotkey-enable delay. */
bool input_driver_libretro_input_blocked(void)
{
   return (input_driver_st.flags & INP_FLAG_BLOCK_LIBRETRO_INPUT) != 0;
}

void input_driver_block_libretro_input(bool block)
{
   if (block)
      input_driver_st.flags |=  INP_FLAG_BLOCK_LIBRETRO_INPUT;
   else
      input_driver_st.flags &= ~INP_FLAG_BLOCK_LIBRETRO_INPUT;
}

bool input_driver_hotkey_blocked(void)
{
   return (input_driver_st.flags & INP_FLAG_BLOCK_HOTKEY) != 0;
}

/* The core asked for game focus when it was loaded. */
bool input_driver_game_focus_core_requested(void)
{
   return input_driver_st.game_focus_state.core_requested;
}

/* The buttons the core's ports have down now are kept from the core
 * until each is let go. They are found at the next poll: until then
 * every button is held back, which is at most the frame the menu
 * closed in. */
static void input_driver_hold_core_input(void)
{
   memset(input_driver_st.core_hold_mask, 0xff,
         sizeof(input_driver_st.core_hold_mask));
   memset(input_driver_st.core_hold_keys, 0xff,
         sizeof(input_driver_st.core_hold_keys));
   {
      unsigned port;
      for (port = 0; port < MAX_USERS; port++)
      {
         input_driver_st.core_hold_mouse[port]   = CORE_HOLD_MOUSE_IDS;
         input_driver_st.core_hold_gun[port]     = CORE_HOLD_GUN_IDS;
         input_driver_st.core_hold_pointer[port] = 1;
      }
   }
   input_driver_st.core_hold_armed = true;
   input_core_read_gate_set(&input_driver_st);
}

void input_driver_hold_held_input(void)
{
   input_driver_hold_core_input();
   input_driver_st.held_bits_phase = 1;
}

/* As input_driver_hold_held_input(), for the end of a text entry. The
 * key that ended it can reach the poll a frame after its key event -
 * on Windows with the Qt desktop menu - so what is down is taken on the
 * first frame and again on the next, whatever else is down beside it,
 * and the Return that closed the keyboard does not then press OK in
 * the menu. */
void input_driver_hold_held_input_late(void)
{
   input_driver_hold_core_input();
   input_driver_st.held_bits_phase = 4;
}

void input_driver_hold_clear(void)
{
   memset(input_driver_st.core_hold_mask, 0,
         sizeof(input_driver_st.core_hold_mask));
   memset(input_driver_st.core_hold_keys, 0,
         sizeof(input_driver_st.core_hold_keys));
   memset(input_driver_st.core_hold_mouse, 0,
         sizeof(input_driver_st.core_hold_mouse));
   memset(input_driver_st.core_hold_gun, 0,
         sizeof(input_driver_st.core_hold_gun));
   memset(input_driver_st.core_hold_pointer, 0,
         sizeof(input_driver_st.core_hold_pointer));
   input_driver_st.core_hold_armed = false;
   input_driver_st.held_bits_phase = 0;
   input_core_read_gate_set(&input_driver_st);
}

/* A hotkey that changes the window - fullscreen, with F - fired again
 * when the change was made, with the key still down. Going to
 * fullscreen and back restyles the window or replaces it, and either
 * way it is without the focus for a moment. An input driver that reads
 * no keys without the focus (X11 resets them) gave the key as up for a
 * frame and then as down again, which is a press. Held a little longer
 * than the change takes, the key toggled fullscreen again and again:
 * eight times in a second under a test server.
 *
 * So after such a change nothing counts until the window has been found
 * focused on three checks running - one for the focus, and a poll or
 * two for the keys to be read with it - or half a second has passed
 * for a window that is not going to be; and what is down then is held
 * back until it is let go, as for the menu. The hotkeys and the menu's
 * buttons only: what the core reads is left alone, and a direction
 * held through a restart is still held after it. */
/* The checks in a row that found the window focused, and when the wait
 * for that is given up. Here and not in the input state: they are
 * looked at for a few frames after a change of window and never on any
 * other, and in the state they moved what the poll clears every frame. */
static uint8_t input_held_focused;
static retro_time_t input_held_deadline;

void input_driver_hold_over_window_change(void)
{
   input_driver_st.held_bits_phase = 3;
   input_held_focused              = 0;
   input_held_deadline             = cpu_features_get_time_usec() + 500000;
}

/* Takes the frame's buttons and hotkeys into the hold and out of the
 * frame in one pass, the enabler aside. Only the button words are
 * held: the analog values are not the hold's. */
static bool input_driver_hold_take(input_driver_state_t *input_st,
      input_bits_t *bits)
{
   unsigned w;
   uint32_t any = 0;
   for (w = 0; w < ARRAY_SIZE(bits->data); w++)
   {
      uint32_t held = bits->data[w];
      if (w == (RARCH_ENABLE_HOTKEY >> 5))
         held &= ~(UINT32_C(1) << (RARCH_ENABLE_HOTKEY & 31));
      input_st->held_bits.data[w] = held;
      bits->data[w]              &= ~held;
      any                        |= held;
   }
   return any != 0;
}

/* The first frame takes what is down; after that each bit drops out of
 * the hold as it is let go. The hotkey-enable button is never held
 * back: holding it is how other hotkeys are reached. */
static bool input_driver_hold_bits_apply(input_driver_state_t *input_st,
      input_bits_t *bits)
{
   bool held = false;
   unsigned w, phase, hotkey;

   /* The phase, apart from the hotkey's mark beside it. The mark of
    * this frame is kept as the last frame's, which arms the wait once
    * more; one from the frame before, not made again, goes. */
   hotkey = (input_st->held_bits_phase & INPUT_HELD_HOTKEY)
      ? INPUT_HELD_HOTKEY_WAS : 0;
   phase  = input_st->held_bits_phase & INPUT_HELD_PHASE;
   if (!phase)
   {
      input_st->held_bits_phase = (uint8_t)hotkey;
      return false;
   }
   if (phase == 3)
   {
      /* after a restart: see input_driver_hold_over_window_change() */
      if (video_driver_has_focus())
      {
         if (input_held_focused < 3)
            input_held_focused++;
      }
      else
         input_held_focused = 0;
      if (     input_held_focused < 3
            && input_st->collect_time_us < input_held_deadline)
      {
         bool enabler = BIT256_GET_PTR(bits, RARCH_ENABLE_HOTKEY) != 0;
         BIT256_CLEAR_ALL_PTR(bits);
         if (enabler)
            BIT256_SET_PTR(bits, RARCH_ENABLE_HOTKEY);
         return true;
      }
      phase = 1;
   }
   if (phase == 4)
   {
      /* after a text entry: see input_driver_hold_held_input_late().
       * Held back now, and taken again on the next frame with what has
       * joined it. */
      input_st->held_bits_phase = (uint8_t)(1 | hotkey);
      return input_driver_hold_take(input_st, bits);
   }
   if (phase == 1)
   {
      /* taken as it is held back: nothing more to drop this frame */
      held = input_driver_hold_take(input_st, bits);
      input_st->held_bits_phase = (uint8_t)((held ? 2 : 0) | hotkey);
      return held;
   }
   input_st->held_bits_phase = (uint8_t)(phase | hotkey);
   for (w = 0; w < ARRAY_SIZE(bits->data); w++)
   {
      input_st->held_bits.data[w] &= bits->data[w];
      bits->data[w]               &= ~input_st->held_bits.data[w];
      if (input_st->held_bits.data[w])
         held = true;
   }
   if (!held)
      input_st->held_bits_phase = (uint8_t)hotkey;
   return held;
}

bool input_driver_hold_bits(input_bits_t *bits)
{
   input_driver_state_t *input_st = &input_driver_st;
#ifdef HAVE_COMMAND
   unsigned i;
   input_bits_t was;
#endif
   bool held;

   if (!input_st->held_bits_phase)
      return false;
#ifdef HAVE_COMMAND
   was  = *bits;
#endif
   held = input_driver_hold_bits_apply(input_st, bits);
#ifdef HAVE_COMMAND
   /* Not the commands: held back, each one sent in the half second
    * after a restart was lost, to a window without the focus. */
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
      if (BIT256_GET(was, i) && input_command_presses(input_st, i))
         BIT256_SET_PTR(bits, i);
#endif
   return held;
}

/* Platform requests: done at once on the frontend's thread, where every
 * driver that makes one makes it today; from any other thread a bit in
 * a word the next poll takes whole, with no lock. */
static retro_atomic_int_t input_platform_requests;

static void input_driver_platform_do(enum input_platform_request req)
{
   switch (req)
   {
      case INPUT_PLATFORM_QUIT:
         command_event(CMD_EVENT_QUIT, NULL);
         break;
      case INPUT_PLATFORM_SHUTDOWN:
         retroarch_ctl(RARCH_CTL_SET_SHUTDOWN, NULL);
         break;
      case INPUT_PLATFORM_MENU_TOGGLE:
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
         break;
      case INPUT_PLATFORM_REINIT_VIDEO:
         {
            int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
            command_event(CMD_EVENT_REINIT, &reinit_flags);
         }
         break;
      case INPUT_PLATFORM_FOCUS_LOST:
         if (input_driver_game_focus_enabled())
         {
            enum input_game_focus_cmd_type game_focus_cmd = GAME_FOCUS_CMD_OFF;
            command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &game_focus_cmd);
         }
         if (input_driver_mouse_grabbed())
            command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
         break;
      case INPUT_PLATFORM_PAUSE:
#ifdef HAVE_CHEEVOS
         /* As the Pause hotkey: hardcore allows a pause only so often. */
         if (     rcheevos_hardcore_active()
               && !(runloop_get_flags() & RUNLOOP_FLAG_PAUSED)
               && !rcheevos_is_pause_allowed())
            break;
#endif
         command_event(CMD_EVENT_PAUSE, NULL);
         break;
      case INPUT_PLATFORM_UNPAUSE:
         command_event(CMD_EVENT_UNPAUSE, NULL);
         break;
      default:
         break;
   }
}

void input_driver_platform_request(enum input_platform_request req)
{
   if (req >= INPUT_PLATFORM_REQUEST_LAST)
      return;
#ifdef HAVE_THREADS
   if (!task_is_on_main_thread())
   {
      retro_atomic_fetch_or_int(&input_platform_requests, (int)(1u << req));
      return;
   }
#endif
   input_driver_platform_do(req);
}

/* The poll's: what other threads asked for since the last one. */
static void input_driver_platform_take(void)
{
   unsigned req;
   int pending;
   if (!retro_atomic_load_relaxed_int(&input_platform_requests))
      return;
   pending = retro_atomic_exchange_int(&input_platform_requests, 0);
   for (req = 0; req < INPUT_PLATFORM_REQUEST_LAST; req++)
      if (pending & (int)(1u << req))
         input_driver_platform_do((enum input_platform_request)req);
}

/* Input polled without blocking, for netplay catching up. */
void input_driver_set_nonblocking(bool on)
{
   if (on)
      input_driver_st.flags |=  INP_FLAG_NONBLOCKING;
   else
      input_driver_st.flags &= ~INP_FLAG_NONBLOCKING;
}

/* A core's remaps changed global settings that are put back when the
 * core is unloaded. */
void input_driver_set_remapping_cache_active(void)
{
   input_driver_st.flags |= INP_FLAG_REMAPPING_CACHE_ACTIVE;
}


/* A port's sensor axis map, as read and as set. */
const input_sensor_map_t *input_config_get_sensor_map(unsigned port)
{
   if (port >= MAX_INPUT_DEVICES)
      return NULL;
   return &input_driver_st.input_sensor_map[port];
}

void input_driver_set_sensor_map(unsigned port, const input_sensor_map_t *map)
{
   if (port < MAX_INPUT_DEVICES && map)
      input_driver_st.input_sensor_map[port] = *map;
}


#if defined(HAVE_TRANSLATE) && defined(HAVE_ACCESSIBILITY)
/* The AI service presses RetroPad button @id for user 1, for the next
 * poll. A press is a bit in a word the poll takes whole, so a reply
 * handled on any thread cannot tear or lose one. */
void input_driver_ai_gamepad_press(unsigned id)
{
   if (id < RARCH_FIRST_CUSTOM_BIND)
      retro_atomic_fetch_or_int(&input_driver_st.ai_press_pending,
            (int)(1u << id));
}

/* The RetroPad buttons user 1 holds now, as bound and before remaps:
 * read when a request is sent, not copied every frame. */
uint16_t input_driver_ai_gamepad_held(void)
{
   return (uint16_t)(input_driver_user_controls_bound(0) & 0xffffu);
}
#endif

#ifdef HAVE_OVERLAY
/* An overlay is up. */
bool input_driver_overlay_alive(void)
{
   const input_overlay_t *ol = input_driver_st.overlay_ptr;
   return ol && (ol->flags & INPUT_OVERLAY_ALIVE);
}

/* Where an eight-way area's slopes are kept: the d-pad's or the face
 * buttons', a low and a high one. An overlay's area points at them, so
 * that a change of the setting reaches every area. */
float *input_driver_overlay_eightway_slopes(bool abxy)
{
   return abxy ? input_driver_st.overlay_eightway_abxy_slopes
               : input_driver_st.overlay_eightway_dpad_slopes;
}
/* An overlay is up and has a page showing. */
bool input_driver_overlay_active_page(void)
{
   const input_overlay_t *ol = input_driver_st.overlay_ptr;
   return ol && (ol->flags & INPUT_OVERLAY_ALIVE) && ol->active;
}

bool input_driver_overlay_shown(void)
{
   const input_overlay_t *ol = input_driver_st.overlay_ptr;
   return     ol
           && (ol->flags & (INPUT_OVERLAY_ALIVE | INPUT_OVERLAY_ENABLE))
              == (INPUT_OVERLAY_ALIVE | INPUT_OVERLAY_ENABLE)
           && !(ol->flags & (INPUT_OVERLAY_STYLUS_HIDDEN
                 | INPUT_OVERLAY_GAMEPAD_HIDDEN))
           && ol->active;
}

bool input_driver_overlay_target_secondary(bool prefer_touch, bool *any_display)
{
   uint16_t flags = input_driver_overlay_shown()
      ? input_driver_st.overlay_ptr->active->flags : OVERLAY_PRIMARY_DISPLAY;
   *any_display = (flags & OVERLAY_SECONDARY_DISPLAY) != 0;
   return *any_display || (prefer_touch && !(flags & OVERLAY_PRIMARY_DISPLAY));
}

/* An overlay is up whose page takes input. */
bool input_driver_overlay_takes_input(void)
{
   const input_overlay_t *ol = input_driver_st.overlay_ptr;
   return     ol
           && (ol->flags & INPUT_OVERLAY_ALIVE)
           && ol->active
           && (ol->active->flags & OVERLAY_TAKES_INPUT);
}
#endif

/* The platform's keyboard hands over the whole line as it stands. */
void input_driver_keyboard_line_set(const char *utf8, size_t len)
{
   input_keyboard_line_clear(&input_driver_st);
   if (len)
      input_keyboard_line_append(&input_driver_st.keyboard_line, utf8, len);
}

/* The platform's keyboard is done with the line: it is let go and the
 * binds get the keys again. */
void input_driver_keyboard_line_end(void)
{
   input_keyboard_line_free(&input_driver_st);
   input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_TEXT);
}

bool input_driver_pointer_input_blocked(void)
{
   return (input_driver_st.flags & INP_FLAG_BLOCK_POINTER_INPUT) != 0;
}

bool input_driver_game_focus_enabled(void)
{
   return input_driver_st.game_focus_state.enabled;
}

bool input_driver_mouse_grabbed(void)
{
   return (input_driver_st.flags & INP_FLAG_GRAB_MOUSE_STATE) != 0;
}

/* The input driver's own data, for a joypad driver that is part of it. */
void *input_driver_current_data(void)
{
   return input_driver_st.current_data;
}

/* The platform's own menu button is held, or is not: the Home button
 * of a Wii Remote, the console's reset button on a GameCube, a tap on
 * a 3DS's bottom screen, the menu key of a handheld. It is not one of
 * a controller's buttons and has no bind; held, it counts as the Menu
 * Toggle hotkey held. Called by the driver that reads the button, on
 * the frontend's thread. */
void input_driver_set_platform_menu_button(bool held)
{
   input_driver_st.platform_menu_button = held;
}

/* Reads of the input driver for a consumer that is not the core: the
 * menu, which used to call the driver itself with the driver, its data
 * and the joypads taken out of the input state. It asks here instead,
 * and holds none of them.
 *
 * Whether there is a driver to read at all. */
/* The pointer view is compiled once per poll. */

#ifdef HAVE_OVERLAY
input_overlay_t *input_driver_editor_overlay(const char *path)
{
   input_driver_state_t *st = input_state_get_ptr();
   input_overlay_t *ol = st->overlay_ptr;
   if (ol && (!path || (ol->path && !strcmp(path, ol->path))))
      return ol;
   return st->overlay_cache_ptr;
}
#endif

/* Return whether additional contacts should cancel a Tiles tap. Only an
 * unambiguous second press supplies a position for the two-finger gesture. */
bool input_driver_additional_touch(unsigned device, uint32_t *pos, bool *has_pos)
{
   int count = input_driver_device_state(0, device, 0,
         RETRO_DEVICE_ID_POINTER_COUNT);
   *has_pos = count == 2 && input_driver_device_state(0, device, 1,
         RETRO_DEVICE_ID_POINTER_PRESSED);
   if (*has_pos)
      *pos = input_driver_device_pos(0, device, 1);
   return count >= 2;
}

const input_pointer_view_t *input_driver_pointer_view(void)
{
   static input_pointer_view_t view;
   static unsigned             compiled;
   unsigned idx = 0;
#ifdef HAVE_VIDEO_WINDOWS
   /* the menu's window's touch, and the main window's mouse: their
    * last places */
   static uint32_t             window_pos;
   static uint32_t             mouse_pos;
   unsigned window;
   bool down;
#endif

   if (compiled == input_poll_generation)
      return &view;
   compiled   = input_poll_generation;
   memset(&view, 0, sizeof(view));
   if (!input_driver_has_device_state())
      return &view;

   view.flags   = INPUT_PTR_VIEW_VALID;
   view.mouse_pos = input_driver_device_pos(0, RARCH_DEVICE_MOUSE_SCREEN, 0);
   if (input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
            RETRO_DEVICE_ID_MOUSE_LEFT)
         || (input_pointers.count &&
               (input_pointers.frame[0].buttons & INPUT_POINTER_MENU_CLICK)))
      view.flags |= INPUT_PTR_VIEW_MOUSE_LEFT;
   if (input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
            RETRO_DEVICE_ID_MOUSE_RIGHT))
      view.flags |= INPUT_PTR_VIEW_MOUSE_RIGHT;
   if (input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
            RETRO_DEVICE_ID_MOUSE_WHEELUP))
      view.flags |= INPUT_PTR_VIEW_WHEEL_UP;
   if (input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
            RETRO_DEVICE_ID_MOUSE_WHEELDOWN))
      view.flags |= INPUT_PTR_VIEW_WHEEL_DOWN;
   if (input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
            RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP))
      view.flags |= INPUT_PTR_VIEW_HWHEEL_UP;
   if (input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
            RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN))
      view.flags |= INPUT_PTR_VIEW_HWHEEL_DOWN;

#ifdef HAVE_VIDEO_WINDOWS
   idx            = input_pointer_main_window_touch();
#endif
   view.ptr_pos   = input_driver_device_pos(0, RETRO_DEVICE_POINTER, idx);
   if (input_driver_device_state(0, RETRO_DEVICE_POINTER, idx,
            RETRO_DEVICE_ID_POINTER_PRESSED))
      view.flags |= INPUT_PTR_VIEW_PTR_PRESSED;
   if (input_driver_device_state(0, RETRO_DEVICE_POINTER, idx,
            RARCH_DEVICE_ID_POINTER_BACK))
      view.flags |= INPUT_PTR_VIEW_PTR_BACK;

   view.scr_pos   = input_driver_device_pos(0, RARCH_DEVICE_POINTER_SCREEN,
         idx);
   if (input_driver_device_state(0, RARCH_DEVICE_POINTER_SCREEN, idx,
            RETRO_DEVICE_ID_POINTER_PRESSED))
      view.flags |= INPUT_PTR_VIEW_SCR_PRESSED;
   if (input_driver_device_state(0, RARCH_DEVICE_POINTER_SCREEN, idx,
            RARCH_DEVICE_ID_POINTER_BACK))
      view.flags |= INPUT_PTR_VIEW_SCR_BACK;
#ifdef HAVE_VIDEO_WINDOWS
   /* The menu in a window of its own reads that window's first touch
    * alone: every read above is made all the same, as the driver
    * takes some by reading */
   window = video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU);
   if (window)
   {
      uint32_t pos;
      view.flags    &= INPUT_PTR_VIEW_VALID | INPUT_PTR_VIEW_SCR_BACK;
      view.mouse_pos = mouse_pos;
      view.ptr_pos   = 0;
      if (input_driver_window_touch(window, 0, &pos, &down))
         window_pos  = pos;
      else
         down        = false;
      view.scr_pos   = window_pos;
      if (down)
         view.flags |= INPUT_PTR_VIEW_SCR_PRESSED;
   }
   else
      mouse_pos      = view.mouse_pos;
#endif
   return &view;
}

bool input_driver_has_device_state(void)
{
   return     input_driver_st.current_driver
           && input_driver_st.current_driver->input_state;
}

/* A mouse, a pointer or a key: @device, @idx and @id as libretro has
 * them. No binds go to the driver, so no pad's button is read through
 * its bind. Only while input_driver_has_device_state(). */
uint32_t input_driver_device_pos(unsigned port, unsigned device,
      unsigned idx)
{
   rarch_joypad_info_t joypad_info;
   input_driver_state_t *input_st          = &input_driver_st;
   const input_device_driver_t *joypad;
   bool mouse     = device == RARCH_DEVICE_MOUSE_SCREEN
                 || device == RETRO_DEVICE_MOUSE;
   uint32_t held;
   int x, y;

   /* published by the driver at the poll: one read, no call into it */
   if (input_pointer_frame_pos(port, device, idx, &held))
      return held;

   joypad = INPUT_JOYPAD_FOR_READ(input_st, input_st->primary_joypad);
   joypad_info.joy_idx        = 0;
   joypad_info.auto_binds     = NULL;
   joypad_info.axis_threshold = 0.0f;

   x = input_st->current_driver->input_state(input_st->current_data,
         joypad, &joypad_info, NULL, port, device, idx,
         mouse ? RETRO_DEVICE_ID_MOUSE_X : RETRO_DEVICE_ID_POINTER_X);
   y = input_st->current_driver->input_state(input_st->current_data,
         joypad, &joypad_info, NULL, port, device, idx,
         mouse ? RETRO_DEVICE_ID_MOUSE_Y : RETRO_DEVICE_ID_POINTER_Y);
   return VIDEO_POS_PACK(x, y);
}

int16_t input_driver_device_state(unsigned port,
      unsigned device, unsigned idx, unsigned id)
{
   rarch_joypad_info_t joypad_info;
   input_driver_state_t *input_st          = &input_driver_st;
   const input_device_driver_t *joypad;
   int16_t held;

   if (input_pointer_frame_read(port, device, idx, id, &held))
      return held;

   joypad = INPUT_JOYPAD_FOR_READ(input_st, input_st->primary_joypad);
   joypad_info.joy_idx        = 0;
   joypad_info.auto_binds     = NULL;
   joypad_info.axis_threshold = 0.0f;

   return input_st->current_driver->input_state(
         input_st->current_data,
         joypad, &joypad_info,
         NULL,
         port, device, idx, id);
}

static void input_bind_capture_joypad_info(rarch_joypad_info_t *info,
      unsigned joy_idx)
{
   if (joy_idx >= MAX_USERS)
      joy_idx = 0;
   info->axis_threshold = config_get_ptr()->floats.input_axis_threshold;
   info->joy_idx        = joy_idx;
   info->auto_binds     = input_autoconf_binds[joy_idx];
}

/* The same for the capture of a bind. A mouse is read from the pointer
 * frame first, as input_driver_device_state() does; the driver is asked
 * only where no frame holds it, with the frontend's binds and the pad
 * @joy_idx in hand. Only while input_driver_has_device_state(). */
int16_t input_driver_bind_capture_state(unsigned joy_idx, unsigned port,
      unsigned device, unsigned idx, unsigned id)
{
   rarch_joypad_info_t joypad_info;
   int16_t held;
   input_driver_state_t *input_st          = &input_driver_st;

   /* a driver that publishes its mice does not answer for them */
   if (     device == RETRO_DEVICE_MOUSE
         && input_pointer_frame_read(port, device, idx, id, &held))
      return held;

   if (     device == RETRO_DEVICE_JOYPAD && port < MAX_USERS
         && input_st->current_driver->keys_down)
      return input_joypad_from_keys(input_st->current_driver,
            input_st->current_data,
            (input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED) != 0, port, id);
   if (     device == RETRO_DEVICE_ANALOG && port < MAX_USERS
         && input_st->current_driver->keys_down)
      return input_analog_from_keys(input_st->current_driver,
            input_st->current_data, port, idx, id);

   input_bind_capture_joypad_info(&joypad_info, joy_idx);
   if (port < MAX_USERS)
      joypad_info.axis_threshold = config_get_ptr()->floats.input_player_axis_threshold[port];
   return input_st->current_driver->input_state(
         input_st->current_data,
         input_st->primary_joypad, &joypad_info,
         (const retro_keybind_set *)input_config_binds,
         port, device, idx, id);
}

void input_driver_companion_key(unsigned key, bool down)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (key < RETROK_BACKSPACE || key >= RETROK_LAST)
      return;
   if (down)
   {
      input_st->companion_keys[key >> 5]    |=  (1u << (key & 31));
      input_st->companion_keys_up[key >> 5] &= ~(1u << (key & 31));
   }
   else if (input_st->companion_keys[key >> 5] & (1u << (key & 31)))
      input_st->companion_keys_up[key >> 5] |=  (1u << (key & 31));
}

void input_driver_companion_keys_clear(void)
{
   memset(input_driver_st.companion_keys, 0,
         sizeof(input_driver_st.companion_keys));
   memset(input_driver_st.companion_keys_up, 0,
         sizeof(input_driver_st.companion_keys_up));
}

void input_driver_bind_capture_keys(unsigned joy_idx, uint32_t *down)
{
   static uint16_t keys[RETROK_LAST];
   /* no key is a hotkey's: each is read as the port's own */
   static const uint8_t bind[RETROK_LAST] = {0};
   input_driver_state_t *input_st         = &input_driver_st;
   unsigned b;

   if (input_st->current_driver->keys_down)
   {
      /* bit n is keys[n], so with each key its own number @down is
       * written as it is kept */
      if (!keys[RETROK_LAST - 1])
         for (b = 0; b < RETROK_LAST; b++)
            keys[b] = (uint16_t)b;
      input_st->current_driver->keys_down(input_st->current_data, 0,
            keys, bind, RETROK_LAST, down);
      down[0] &= ~((1u << RETROK_BACKSPACE) - 1);
#ifdef WEBOS
      /* the remote's Back answers only a read of the key by itself */
      if (input_driver_bind_capture_state(joy_idx, 0,
               RETRO_DEVICE_KEYBOARD, 0, RETROK_BACKSPACE))
         down[RETROK_BACKSPACE >> 5] |= (1u << (RETROK_BACKSPACE & 31));
#endif
   }
   else
   {
      rarch_joypad_info_t joypad_info;
      input_bind_capture_joypad_info(&joypad_info, joy_idx);
      for (b = RETROK_BACKSPACE; b < RETROK_LAST; b++)
         if (input_st->current_driver->input_state(input_st->current_data,
                  input_st->primary_joypad, &joypad_info,
                  (const retro_keybind_set *)input_config_binds,
                  0, RETRO_DEVICE_KEYBOARD, 0, b))
            down[b >> 5] |= (1u << (b & 31));
   }

   /* and those held in a companion window, which the driver cannot
    * see; those let go meanwhile are seen this once */
   for (b = 0; b < ARRAY_SIZE(input_st->companion_keys); b++)
   {
      down[b]                       |=  input_st->companion_keys[b];
      input_st->companion_keys[b]   &= ~input_st->companion_keys_up[b];
      input_st->companion_keys_up[b] = 0;
   }
}

/* A controller as the controller has it - its own buttons, axes and
 * hats, not the RetroPad's - for the capture of a bind. The menu read
 * the joypad drivers for this itself, and polled them; it asks here.
 *
 * Each array is filled when it is given: @buttons with whether each
 * is down, @axes with each axis's position, and each of @hats has the
 * mask of its directions held OR-ed in. With @poll the joypad driver
 * is polled first, as the capture does once a frame. */
void input_driver_capture_pad(unsigned pad, bool poll,
      input_bits_t *buttons, unsigned num_buttons,
      int16_t *axes, unsigned num_axes,
      uint16_t *hats, unsigned num_hats)
{
   unsigned i;
   const input_device_driver_t *joypad = input_driver_st.primary_joypad;

#ifdef HAVE_OPENXR
   joypad = input_openxr_joypad(joypad);
#endif
   if (!joypad)
      return;
   {
      const input_pad_view_t *view = NULL;
      bool checked;

      if (poll && joypad->poll)
         joypad->poll();

      /* Borrow only after polling. The menu keeps its readings across
       * polls, so write them straight into the caller's storage. */
      if (joypad->view && pad < MAX_USERS)
      {
         checked = input_snapshot_driver_checked(joypad);
         if (checked)
            view = joypad->view(pad);
      }
      else
         checked = buttons && joypad->get_buttons
               && input_snapshot_driver_checked(joypad);

      if (buttons)
      {
         unsigned words = num_buttons >> 5;
         unsigned bits  = num_buttons & 31;
         if (view && words >= ARRAY_SIZE(buttons->data))
            memcpy(buttons->data, view->buttons.data, sizeof(buttons->data));
         else if (view && num_buttons == 219)
         {
            /* The menu captures six whole words and part of the seventh. */
            memcpy(buttons->data, view->buttons.data,
                  words * sizeof(buttons->data[0]));
            buttons->data[words] = view->buttons.data[words] & ((1u << bits) - 1);
            buttons->data[words + 1] = 0;
         }
         else if (view && num_buttons && num_buttons <= 32)
         {
            buttons->data[0] = num_buttons == 32 ? view->buttons.data[0]
                  : view->buttons.data[0] & ((1u << bits) - 1);
            for (i = 1; i < ARRAY_SIZE(buttons->data); i++)
               buttons->data[i] = 0;
         }
         else if (view || (checked && joypad->get_buttons))
         {
            if (!view)
               joypad->get_buttons(pad, buttons);
            else if (words)
               memcpy(buttons->data, view->buttons.data,
                     words * sizeof(buttons->data[0]));
            i = words;
            if (bits && i < ARRAY_SIZE(buttons->data))
            {
               buttons->data[i] = (view ? view->buttons.data[i] : buttons->data[i])
                     & ((1u << bits) - 1);
               i++;
            }
            for (; i < ARRAY_SIZE(buttons->data); i++)
               buttons->data[i] = 0;
         }
         else
            for (i = 0; i < num_buttons; i++)
               if (joypad->button(pad, (uint16_t)i))
                  BIT256_SET_PTR(buttons, i);
      }

      if (axes)
      {
         i = 0;
         if (view)
         {
            i = num_axes < INPUT_PAD_VIEW_AXES ? num_axes : INPUT_PAD_VIEW_AXES;
            memcpy(axes, view->axes, i * sizeof(*axes));
         }
         for (; i < num_axes; i++)
         {
            axes[i]  = joypad->axis(pad, AXIS_POS(i));
            axes[i] += joypad->axis(pad, AXIS_NEG(i));
         }
      }
      if (hats)
         for (i = 0; i < num_hats; i++)
         {
            if (view && i < INPUT_PAD_VIEW_HATS)
            {
               unsigned dirs = view->hats >> (4 * i);
               if (dirs & 1)
                  hats[i] |= HAT_UP_MASK;
               if (dirs & 2)
                  hats[i] |= HAT_DOWN_MASK;
               if (dirs & 4)
                  hats[i] |= HAT_LEFT_MASK;
               if (dirs & 8)
                  hats[i] |= HAT_RIGHT_MASK;
               continue;
            }
            if (joypad->button(pad, HAT_MAP(i, HAT_UP_MASK)))
               hats[i] |= HAT_UP_MASK;
            if (joypad->button(pad, HAT_MAP(i, HAT_DOWN_MASK)))
               hats[i] |= HAT_DOWN_MASK;
            if (joypad->button(pad, HAT_MAP(i, HAT_LEFT_MASK)))
               hats[i] |= HAT_LEFT_MASK;
            if (joypad->button(pad, HAT_MAP(i, HAT_RIGHT_MASK)))
               hats[i] |= HAT_RIGHT_MASK;
         }
   }
}

/* For the menu's press indicator when controllers share a name.
 * Fold the buttons onto 32 bits and the hat directions onto bits 28-31.
 * Read axes in place on the snapshot bridge, filling any missing axes
 * and hats as other readers do. */
const int16_t *input_driver_pad_held(unsigned s, uint32_t *held,
      int16_t scratch[INPUT_PAD_VIEW_AXES])
{
   unsigned w;
   uint32_t down = 0;
   uint32_t hats = 0;
   const int16_t *axes = scratch;
   const input_device_driver_t *joypad;

   if (s >= MAX_INPUT_DEVICES || !*input_driver_st.input_device_info[s].name)
      return NULL;

   joypad = INPUT_JOYPAD_FOR_READ(&input_driver_st, input_driver_st.primary_joypad);
   if (!joypad)
   {
      *held = 0;
      memset(scratch, 0, INPUT_PAD_VIEW_AXES * sizeof(*scratch));
      return scratch;
   }
   if (joypad == &input_snapshot_bridge.adapter && s < MAX_USERS)
   {
      const input_pad_view_t *view = input_snapshot_view(s);
      input_pad_snapshot_t *snap   = &input_snapshot_bridge.pads[s];
      /* a copy holds the hats and axes read before; a lent view,
       * all */
      if (view == &snap->copy)
      {
         unsigned h;
         for (h = 0; h < INPUT_SNAPSHOT_HATS; h++)
            if (!(snap->hats_known & (1 << h)))
               input_snapshot_fetch_hat(input_snapshot_bridge.real,
                     &snap->copy, s, h);
         for (h = 0; h < INPUT_SNAPSHOT_AXES; h++)
            if (!(snap->axes_known & (1 << h)))
               input_snapshot_fetch_axis(input_snapshot_bridge.real,
                     &snap->copy, s, h);
         snap->hats_known = snap->hats_used =
            (1 << INPUT_SNAPSHOT_HATS) - 1;
         snap->axes_known = snap->axes_used =
            (1 << INPUT_SNAPSHOT_AXES) - 1;
      }
      for (w = 0; w < ARRAY_SIZE(view->buttons.data); w++)
         down |= view->buttons.data[w];
      hats = view->hats;
      axes = view->axes;
   }
   else
   {
      /* as the bind capture reads one: the buttons the menu binds */
      uint16_t pad_hats[INPUT_PAD_VIEW_HATS];
      input_bits_t buttons;
      BIT256_CLEAR_ALL(buttons);
      memset(pad_hats, 0, sizeof(pad_hats));
      input_driver_capture_pad(s, false, &buttons, 219,
            scratch, INPUT_PAD_VIEW_AXES, pad_hats, INPUT_PAD_VIEW_HATS);
      for (w = 0; w < ARRAY_SIZE(buttons.data); w++)
         down |= buttons.data[w];
      for (w = 0; w < INPUT_PAD_VIEW_HATS; w++)
         hats |= (uint32_t)(pad_hats[w] >> HAT_RIGHT_SHIFT) << (w * 4);
   }
   /* every hat onto the same four bits */
   hats   |= hats >> 8;
   hats   |= hats >> 4;
   *held = down | ((hats & 0xf) << 28);
   return axes;
}

/* The device drivers are polled, and nothing else of a poll is done:
 * for a driver restart, which must not act on what was read before
 * it. */
void input_driver_poll_devices(void)
{
   input_driver_state_t *input_st          = &input_driver_st;
   const input_device_driver_t *joypad     = input_st->primary_joypad;

   if (joypad && joypad->poll)
      joypad->poll();
   if (input_st->current_driver && input_st->current_driver->poll)
      input_st->current_driver->poll(input_st->current_data);
   /* what was asked of the driver at the poll before is stale, and
    * nothing is made current here: reads ask until a full poll */
   input_poll_generation++;
   input_keys_ports_at_poll = 0;
}

/* A controller's profile is looked up again, as if it had just been
 * connected: after the menu has saved one for it. */
void input_driver_autoconfigure_pad(unsigned pad)
{
   const input_device_driver_t *joypad = input_driver_st.primary_joypad;

#ifdef HAVE_OPENXR
   /* the headset's own, not the joypad driver's */
   if (input_openxr_autoconfigure(pad))
      return;
#endif
   if (joypad)
      input_autoconfigure_connect(joypad->name(pad),
            NULL, NULL, joypad->ident,
            pad, 0, 0);
}

/* The RetroPad controls a user's controller and keys hold right now, as
 * they are bound: before remaps, turbo and the rest. One bit each, by
 * the control's number: the sixteen buttons, then the sticks'
 * directions (RARCH_ANALOG_LEFT_X_PLUS on), a direction counting once
 * the stick is pushed half way. For the menu, which asks while it is
 * waiting for a press and at no other time; the poll does none of
 * this. */
uint32_t input_driver_user_controls_bound(unsigned user)
{
   unsigned idx;
   uint32_t held;
   rarch_joypad_info_t joypad_info;
   input_driver_state_t *input_st          = &input_driver_st;
   settings_t *settings                    = config_get_ptr();
   const input_device_driver_t *joypad     = INPUT_JOYPAD_FOR_READ(
         input_st, input_st->primary_joypad);

   if (user >= MAX_USERS || !input_st->current_driver)
      return 0;

   joypad_info.axis_threshold = settings->floats.input_player_axis_threshold[user];
   joypad_info.joy_idx        = settings->uints.input_joypad_index[user];
   if (joypad_info.joy_idx >= MAX_USERS)
      joypad_info.joy_idx     = 0;
   joypad_info.auto_binds     = input_autoconf_binds[joypad_info.joy_idx];

   held = (uint32_t)input_state_wrap(input_st->current_driver,
         input_st->current_data,
         joypad, &joypad_info,
         (const retro_keybind_set *)input_config_binds,
         false, user, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_MASK) & 0xFFFF;

   /* the sticks: the controller's, or keys bound to their directions */
   for (idx = 0; idx < 2; idx++)
   {
      unsigned first = RARCH_ANALOG_LEFT_X_PLUS + (idx * 4);
      int16_t x      = 0;
      int16_t y      = 0;

      if (joypad)
         input_joypad_analog_stick(ANALOG_DPAD_NONE,
               input_st->port_deadzone[user < MAX_USERS ? user : 0][0],
               settings->floats.input_player_analog_sensitivity[user],
               joypad, &joypad_info, user, idx,
               input_config_binds[user], &x, &y, NULL);
      if (!x)
         x = (int16_t)input_state_wrap(input_st->current_driver,
               input_st->current_data,
               joypad, &joypad_info,
               (const retro_keybind_set *)input_config_binds,
               false, user, RETRO_DEVICE_ANALOG, idx,
               RETRO_DEVICE_ID_ANALOG_X);
      if (!y)
         y = (int16_t)input_state_wrap(input_st->current_driver,
               input_st->current_data,
               joypad, &joypad_info,
               (const retro_keybind_set *)input_config_binds,
               false, user, RETRO_DEVICE_ANALOG, idx,
               RETRO_DEVICE_ID_ANALOG_Y);

      if (x >  0x4000)
         held |= (1U << first);
      else if (x < -0x4000)
         held |= (1U << (first + 1));
      if (y >  0x4000)
         held |= (1U << (first + 2));
      else if (y < -0x4000)
         held |= (1U << (first + 3));
   }

   return held;
}

/* Whether a user's mapping gives the remap work in the poll anything
 * to do.
 *
 * That work reads the whole pad - every button, the analog buttons,
 * both sticks - and then looks for controls that are mapped to another
 * one. With every control left where it is there are none, the result
 * is always "nothing mapped", and the reads were nine tenths of what a
 * poll cost: for every user, every poll, whether or not anyone had
 * remapped anything. What a core reads of an unmapped control does not
 * come from here; it is read on demand.
 *
 * So: a pad or analog device has work when a button or an axis is
 * mapped away from itself, and a keyboard device when a control has a
 * key. A row that differs only in controls that are switched off is
 * counted as having work, which costs what it always did. */
static bool input_remap_user_has_work(const settings_t *settings,
      const input_driver_state_t *input_st, unsigned user, unsigned device)
{
   unsigned j;

   switch (device)
   {
      case RETRO_DEVICE_JOYPAD:
      case RETRO_DEVICE_ANALOG:
#ifdef HAVE_ACCESSIBILITY
         /* buttons the frontend presses for the user go out
          * through the mapper */
         if (user == 0 && input_st->gamepad_input_override)
            return true;
#endif
         /* kept since the remaps last changed: it was a compare of
          * the user's row with the row that maps nothing, every poll */
         if (!input_remap_kept.valid)
            input_remap_kept_make();
         /* (a macro playing for the user is work too: the same bit) */
         return (input_remap_kept.work >> user) & 1;
      case RETRO_DEVICE_KEYBOARD:
         {
            const unsigned *keys = settings->uints.input_keymapper_ids[user];
            for (j = 0; j < RARCH_CUSTOM_BIND_LIST_END; j++)
               if (keys[j] != RETROK_UNKNOWN)
                  return true;
         }
         return false;
      default:
         break;
   }
   /* no other device is remapped here */
   return false;
}

/* Hardcore mode forbids input from a command: what was held before it
 * began is not applied, and is let go at the next poll. */
static INLINE bool input_cmd_forbidden(void)
{
#ifdef HAVE_CHEEVOS
   return rcheevos_hardcore_active();
#else
   return false;
#endif
}

/* Each pad's lights show the lowest port that reads it, none where no
 * port does. Every pad number is told, a slot with no pad too, so one
 * plugged in there is lit as it starts. */
static void input_player_lights(const input_device_driver_t *joypad,
      const unsigned *index, unsigned max_users)
{
   uint8_t player[MAX_USERS];
   unsigned u;

   if (input_player_lights_tick-- || !joypad || !joypad->set_player)
      return;
   input_player_lights_tick = 31;
   if (     input_player_lights_told
         && input_player_lights_users == max_users
         && !memcmp(input_player_lights_index, index,
            sizeof(input_player_lights_index)))
      return;
   memcpy(input_player_lights_index, index,
         sizeof(input_player_lights_index));
   input_player_lights_users = max_users;
   input_player_lights_told  = true;

   memset(player, 0, sizeof(player));
   for (u = max_users; u-- > 0; )
      if (index[u] < MAX_USERS)
         player[index[u]] = (uint8_t)(u + 1);
   for (u = 0; u < MAX_USERS; u++)
      joypad->set_player(u, player[u]);
}

void input_driver_poll(void)
{
   size_t i, j;
   rarch_joypad_info_t joypad_info[MAX_USERS];
   input_driver_state_t *input_st = &input_driver_st;
   const input_driver_t *input    = (const input_driver_t*)
	      input_st->current_driver;
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t
      *joypad                     = input_st->primary_joypad;
   bool input_remap_binds_enable  = settings->bools.input_remap_binds_enable;
   /* Clamped: the arrays walked below are [MAX_USERS] and the setting
    * comes from the config file. */
   uint8_t max_users              = (settings->uints.input_max_users
         > MAX_USERS) ? MAX_USERS
         : (uint8_t)settings->uints.input_max_users;

   CORE_INSTANCE_PROBE("input_poll", NULL, CORE_INSTANCE_MAIN_SLOT);

#ifdef HAVE_THREADS
   /* a restart of the joypad driver that another thread asked for:
    * before anything of it is polled or read */
   if (joypad_driver_reinit_take())
   {
      joypad                      = input_st->primary_joypad;
   }
#endif

   if (input_st->cmd_input && input_cmd_forbidden())
      input_driver_command_release(MAX_USERS);

#ifdef HAVE_HID
   /* the source beside the joypad driver first: what it finds decides
    * whether the driver is reached through input_beside_joypad */
   input_beside_poll(input_st);
   joypad = input_st->primary_joypad;
#endif

   if (joypad && joypad->poll)
      joypad->poll();
   input_player_lights(joypad, settings->uints.input_joypad_index,
         max_users);
   /* a driver that keeps its mice publishes them in its poll; one that
    * does not is asked for them, as before */
   input_pointer_frames_clear();
   input_touch_contact_count = 0;
   if (input && input->poll)
      input->poll(input_st->current_data);
#ifdef HAVE_OPENXR
   input_openxr_poll(max_users, settings->uints.video_openxr_controllers,
         settings->uints.video_openxr_laser,
         settings->uints.video_openxr_laser_beam,
         settings->uints.video_openxr_touch_hands,
         settings->uints.video_openxr_touch_button,
         settings->bools.video_openxr_touch_passthrough,
         settings->floats.input_player_axis_threshold[0]);
#endif
   if (input_join_stale(settings))
   {
      uint8_t join[MAX_USERS];
      input_join_make(settings, join);
      if (memcmp(join, input_join_to, sizeof(join)))
      {
         input_remapping_update_port_map();
         /* not while netplay or a replay owns the ports */
         if (!input_first_press_blocked())
            input_st->first_press_pending |= INPUT_FIRST_PRESS_ANNOUNCE;
      }
   }
   input_poll_generation++;
   input_port_keys_at_poll(input_st->current_driver,
         input_st->current_data, max_users);

#ifdef HAVE_THREADS
   /* the keys another thread has reported since the last poll */
   input_key_lane_poll();
#endif
   /* and what platforms asked for from other threads */
   input_driver_platform_take();

   /* When the devices were read. The statistics show how old the input
    * a frame was made from is by the time that frame is on screen, and
    * measure from here - wherever the poll mode puts this call: before
    * retro_run, in the core's input_poll, or in its first input_state.
    * Only while the statistics are shown: nothing else reads it, and
    * it is a clock read a frame. */
   input_st->poll_time_us         = settings->bools.video_statistics_show
      ? cpu_features_get_time_usec() : 0;

   /* The real drivers are polled regardless, so their state stays
    * current and nothing is replayed on refocus; everything read
    * below goes through the stand-in while controllers are gated. */
   input_driver_update_joypad_focus(input_st, settings);
   joypad                         = INPUT_JOYPAD_FOR_READ(input_st, joypad);

   /* Invalidate joypad state bitmask cache for the new frame */
   memset(&input_st->frame_valid, 0, sizeof(input_st->frame_valid));

   /* Sensors. Three things can need doing here, and on most polls none
    * does: nothing has asked for sensors, and the poll then pays for
    * one setting, one flag and two rates.
    *
    * - Sensors are turned on or off at the driver when what is wanted
    *   of them changes: a shader that reads them, or a core that asked
    *   for them. The setting gates both.
    * - The accelerometer's rest position is averaged over the frames
    *   after they come on.
    * - A shader that reads sensors is handed a snapshot each poll. It
    *   is the only reader of one, so with no such shader there is none
    *   to make: the six reads and the publish used to run every poll
    *   with the setting on, which is its default. When the shader goes,
    *   noughts are published once and that is the end of it. */
   {
      bool sensors_on  = settings->bools.input_sensors_enable;
      bool shader_uses = sensors_on && retro_atomic_load_acquire_int(
               &input_st->shader_sensor_readers) > 0;
      bool want        = shader_uses
         || (sensors_on && (   input_st->core_accel_rate
                            || input_st->core_gyro_rate));

      if (want != input_st->frontend_sensors_enabled)
      {
         if (want)
         {
            input_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_ENABLE,
                  input_st->core_accel_rate ? input_st->core_accel_rate : 60);
            input_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_ENABLE,
                  input_st->core_gyro_rate ? input_st->core_gyro_rate : 60);
            input_st->frontend_sensors_enabled = true;
            input_sensor_start_rest_capture();
         }
         else
         {
            input_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
            input_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
            input_st->frontend_sensors_enabled = false;
         }
      }

      /* Update accelerometer rest position capture (runs for ~30 frames
       * after the sensors come on, then stops) */
      if (input_st->rest_capturing)
         input_sensor_update_rest_capture(settings);

      if (shader_uses || !input_st->sensor_snap_quiet)
      {
         /* Filled where the video thread will read it */
         float *v = input_sensor_snap_lend(&input_st->sensor_snap);
         if (shader_uses)
         {
            v[INPUT_SENSOR_SNAP_GYRO]      = input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_GYROSCOPE_X);
            v[INPUT_SENSOR_SNAP_GYRO  + 1] = input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_GYROSCOPE_Y);
            v[INPUT_SENSOR_SNAP_GYRO  + 2] = input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_GYROSCOPE_Z);
            v[INPUT_SENSOR_SNAP_ACCEL]     = input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_ACCELEROMETER_X);
            v[INPUT_SENSOR_SNAP_ACCEL + 1] = input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_ACCELEROMETER_Y);
            v[INPUT_SENSOR_SNAP_ACCEL + 2] = input_get_sensor_state_internal(settings, 0, RETRO_SENSOR_ACCELEROMETER_Z);
         }
         else
            memset(v, 0, INPUT_SENSOR_SNAP_REST * sizeof(float));
         memcpy(v + INPUT_SENSOR_SNAP_REST, input_st->sensor_accelerometer_rest,
               sizeof(input_st->sensor_accelerometer_rest));
         input_st->sensor_snap_quiet = !shader_uses;
         input_sensor_snap_commit(&input_st->sensor_snap);
      }
   }

#ifdef HAVE_OVERLAY
   /* What waited for a page queued for the driver last frame */
   input_overlay_reap();
   if (      input_st->overlay_ptr
         && (input_st->overlay_ptr->flags & INPUT_OVERLAY_ALIVE))
   {
      unsigned input_analog_dpad_mode = settings->uints.input_analog_dpad_mode[0];
      float input_overlay_opacity     = (input_st->overlay_ptr->flags & INPUT_OVERLAY_IS_OSK)
         ? settings->floats.input_osk_overlay_opacity
         : settings->floats.input_overlay_opacity;

      {
         unsigned mapped_port   = input_user_port(settings, 0);
         input_analog_dpad_mode = input_analog_dpad_mode_in_effect(
               input_analog_dpad_mode,
               mapped_port < MAX_USERS
               && input_st->analog_requested[mapped_port]);
      }

      /* Under threaded video the pack's textures arrive after the
       * page was first shown; the page moves over to them here. */
      if (input_overlay_promote_textures(input_st->overlay_ptr))
         input_overlay_load_active_geom(
               input_st->overlay_ptr, input_overlay_opacity);
#ifdef HAVE_RPNG
      if (input_st->overlay_ptr->flags & INPUT_OVERLAY_HAS_LOOPS)
         input_overlay_animate(input_st->overlay_ptr, cpu_features_get_time_usec());
#endif
      input_poll_overlay(
            !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED),
            settings,
            input_st->overlay_ptr,
            input_overlay_opacity,
            input_analog_dpad_mode,
            settings->floats.input_player_axis_threshold[0]);
   }
#endif

   input_st->turbo_btns.count++;

   if (input_st->flags & INP_FLAG_BLOCK_LIBRETRO_INPUT)
   {
      for (i = 0; i < max_users; i++)
      {
         input_st->turbo_btns.frame_enable[i] = 0;
         input_st->hold_btns.frame_enable[i]  = 0;
      }
      return;
   }

   /* Fused turbo/hold + remap loop.
    *
    * Previously these were two separate max_users iterations:
    *   1) turbo/hold: init joypad_info[i], call input_state_wrap ×2
    *   2) remap:      reuse joypad_info[i], do remap work
    * Now fused into a single pass to improve cache locality —
    * joypad_info[i], bind arrays, and joypad driver state stay hot
    * in L1 across all per-user work, and the loop overhead is halved. */
   {
      bool turbo_enable              = settings->bools.input_turbo_enable;
      uint16_t turbo_btn_id          = RARCH_TURBO_ENABLE;
      bool kb_blocked                = !!(input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED);
#ifdef HAVE_MENU
      bool menu_alive                = !input_remote_pad_active()
         && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
#else
      bool menu_alive                = false;
#endif
      bool do_remap                  = input_remap_binds_enable && !menu_alive;
      bool first_press_blocked       = input_st->first_press_live
         && input_first_press_blocked();
#ifdef HAVE_OVERLAY
      input_overlay_t *overlay_pointer = (input_overlay_t*)input_st->overlay_ptr;
      bool poll_overlay              = (overlay_pointer &&
            (overlay_pointer->flags & INPUT_OVERLAY_ALIVE));
#endif
      input_mapper_t *handle         = &input_st->mapper;

      if (settings->ints.input_turbo_bind != -1)
         turbo_btn_id = settings->ints.input_turbo_bind;

      for (i = 0; i < max_users; i++)
      {
         float input_analog_sensitivity = settings->floats.input_player_analog_sensitivity[i];
         const input_port_keys_t *pk;
         bool turbo_live;
         bool hold_live;

         /* --- joypad_info init (shared by turbo/hold and remap) --- */
         joypad_info[i].axis_threshold        = settings->floats.input_player_axis_threshold[i];
         joypad_info[i].joy_idx               = settings->uints.input_joypad_index[i];
         if (joypad_info[i].joy_idx >= MAX_USERS)
            joypad_info[i].joy_idx            = 0;
         joypad_info[i].auto_binds            = input_autoconf_binds[joypad_info[i].joy_idx];

         /* Whether the turbo and the hold binds are read at all. They
          * were, for every port at every poll, if the bind was usable -
          * and it is usable, and has nothing behind it, for nearly
          * everyone. What is kept with a port's keys says whether a
          * key, a mouse button or a pad can press a bind; when the
          * poll made that current for this port, a bind of the kind
          * that only those can press (not one of the RetroPad's
          * sixteen, which a remote pad can) is not read if none can. */
         pk         = (i < input_keys_ports_at_poll)
            ? &input_port_keys[i] : NULL;
         turbo_live = (pk && turbo_btn_id >= RARCH_FIRST_CUSTOM_BIND)
            ? ((pk->live[turbo_btn_id >> 5] >> (turbo_btn_id & 31)) & 1)
            : RETRO_KEYBIND_VALID(&input_config_binds[i][turbo_btn_id]);
         hold_live  = pk
            ? ((pk->live[RARCH_HOLD_ENABLE >> 5] >> (RARCH_HOLD_ENABLE & 31)) & 1)
            : RETRO_KEYBIND_VALID(&input_config_binds[i][RARCH_HOLD_ENABLE]);

         /* --- Turbo button state --- */
         input_st->turbo_btns.frame_enable[i] =
                  turbo_live
               && turbo_enable ?
            input_state_wrap(input_st->current_driver,
                  input_st->current_data,
                  joypad, &joypad_info[i],
                  (const retro_keybind_set *)input_config_binds,
                  kb_blocked,
                  (unsigned)i,
                  RETRO_DEVICE_JOYPAD, 0, turbo_btn_id) : 0;

#ifdef HAVE_OVERLAY
         if (     (i == 0)
               && turbo_enable
               && overlay_pointer
               && (overlay_pointer->flags & INPUT_OVERLAY_ALIVE)
               && BIT256_GET(INPUT_OVERLAY_ST(overlay_pointer)->buttons, turbo_btn_id))
            input_st->turbo_btns.frame_enable[i] = true;
#endif

         /* --- Hold button modifier state --- */
         input_st->hold_btns.frame_enable[i] =
                  hold_live ?
            input_state_wrap(input_st->current_driver,
                  input_st->current_data,
                  joypad, &joypad_info[i],
                  (const retro_keybind_set *)input_config_binds,
                  kb_blocked,
                  (unsigned)i,
                  RETRO_DEVICE_JOYPAD, 0, RARCH_HOLD_ENABLE) : 0;

#ifdef HAVE_OVERLAY
         if (     (i == 0)
               && overlay_pointer
               && (overlay_pointer->flags & INPUT_OVERLAY_ALIVE)
               && BIT256_GET(INPUT_OVERLAY_ST(overlay_pointer)->buttons, RARCH_HOLD_ENABLE))
            input_st->hold_btns.frame_enable[i] = true;
#endif

         /* --- First press on a user with no core port --- */
         if (first_press_blocked)
            input_st->first_press_pending = INPUT_FIRST_PRESS_GIVE_UP;
         else if (  input_st->first_press_live
               && !menu_alive
               && input_user_port(settings, (unsigned)i) >= MAX_USERS
               && joypad)
         {
            /* The d-pad does not count: idle axes of some receivers
             * read as a direction. A button counts once it has been
             * seen released, so one that is stuck never does. */
            uint32_t held = (uint32_t)input_state_wrap(
                  input_st->current_driver,
                  input_st->current_data,
                  joypad, &joypad_info[i],
                  (const retro_keybind_set *)input_config_binds,
                  kb_blocked,
                  (unsigned)i, RETRO_DEVICE_JOYPAD,
                  0, RETRO_DEVICE_ID_JOYPAD_MASK)
               & INPUT_FIRST_PRESS_BUTTONS;
            uint32_t edge;
#ifdef HAVE_NETWORKGAMEPAD
            /* a Network RetroPad is the user's controller too */
            uint32_t net  = input_st->remote
               ? ((uint32_t)input_st->remote_st_ptr.buttons[i]
                     & INPUT_FIRST_PRESS_BUTTONS) : 0;
            held         |= net;
#endif
            edge          = held & input_st->first_press_released[i];
            if (edge)
            {
               /* the user's controller, or its keys: both are this
                * user's, and the notification says which it was */
               uint32_t pad = (uint32_t)input_joypad_port_state(joypad,
                     &joypad_info[i], (unsigned)i);
               /* a key: not while the port's controller is there to
                * be pressed, if the keyboard is to wait for it */
#ifdef HAVE_NETWORKGAMEPAD
               pad |= net;
#endif
               /* one playing as another user's player presses for
                * that user */
               if (     (edge & pad)
                     || !settings->uints.input_assign_ports_keyboard
                     || !joypad->query_pad
                     || !joypad->query_pad(joypad_info[i].joy_idx))
                  input_st->first_press_pending |= 1U << (input_join_to[i]
                        ? input_join_to[i] - 1u : (unsigned)i);
            }
            input_st->first_press_released[i] |=
               ~held & INPUT_FIRST_PRESS_BUTTONS;
         }

         /* --- Remap work (conditional) --- */
         if (do_remap)
         {
         input_bits_t current_inputs;
         unsigned mapped_port            = input_user_port(settings, (unsigned)i);
         /* mapped to no core port: nothing to remap */
         unsigned device                 = (mapped_port < MAX_USERS)
            ? (settings->uints.input_libretro_device[mapped_port] & RETRO_DEVICE_MASK)
            : RETRO_DEVICE_NONE;
         input_bits_t *p_new_state       = (input_bits_t*)&current_inputs;
         unsigned input_analog_dpad_mode = settings->uints.input_analog_dpad_mode[i];

         /* Nothing of this user's is mapped to anything else: there
          * is nothing to work out, and the pad is not read for it.
          * What the last poll that did have work left behind is
          * cleared, once. */
         if (!input_remap_user_has_work(settings, input_st,
                  (unsigned)i, device))
         {
            if (input_st->remap_worked & (1U << i))
            {
               BIT256_CLEAR_ALL(handle->buttons[i]);
               for (j = 0; j < 8; j++)
                  handle->analog_value[i][j] = 0;
               input_st->remap_worked &= ~(1U << i);
            }
            continue;
         }
         input_st->remap_worked |= (1U << i);

         /* Clear the whole state up front. The 'mapper' switch below
          * only reads p_new_state for the same device cases that the
          * 'device' switch fills in (KEYBOARD/JOYPAD/ANALOG), so no
          * uninitialised read can occur - but the two switches are
          * separate and the state is reached through p_new_state, so
          * GCC cannot correlate them and warns about a 'maybe
          * uninitialized' current_inputs at the BIT256_GET_PTR() in
          * the mapper switch. Clearing here rather than inside the
          * device switch case leaves the value defined on every path
          * and costs nothing extra for the devices that were already
          * clearing it. */
         BIT256_CLEAR_ALL_PTR(&current_inputs);

         input_analog_dpad_mode = input_analog_dpad_mode_in_effect(
               input_analog_dpad_mode,
               mapped_port < MAX_USERS
               && input_st->analog_requested[mapped_port]);

         switch (device)
         {
            case RETRO_DEVICE_KEYBOARD:
            case RETRO_DEVICE_JOYPAD:
            case RETRO_DEVICE_ANALOG:
               if (joypad)
               {
                  unsigned k;
                  /* What the mapper below reads of the pad besides the
                   * presses: a button's pressure only where it is
                   * remapped (the keyboard mapper takes the presses
                   * alone), a stick's axes only where one is. A
                   * stick nothing reads is not read. */
                  uint16_t remap_pressure = 0;
                  uint8_t  remap_axes     = 0;
                  int32_t ret;

                  if (device == RETRO_DEVICE_KEYBOARD)
                  {
                     const unsigned *keys =
                        settings->uints.input_keymapper_ids[i];
                     for (k = 0; k < 8; k++)
                        if (keys[RARCH_FIRST_CUSTOM_BIND + k] != RETROK_UNKNOWN)
                           remap_axes |= (uint8_t)(1u << k);
                  }
                  else
                  {
                     /* (made already, unless an accessibility
                      * override answered for the work first) */
                     if (!input_remap_kept.valid)
                        input_remap_kept_make();
                     remap_pressure = input_remap_kept.moved16[i];
                     remap_axes     = input_remap_kept.axes_moved[i];
                  }

                  ret = input_state_wrap(
                        input_st->current_driver,
                        input_st->current_data,
                        joypad,
                        &joypad_info[i],
                        (const retro_keybind_set *)input_config_binds,
                        kb_blocked,
                        (unsigned)i, RETRO_DEVICE_JOYPAD,
                        0, RETRO_DEVICE_ID_JOYPAD_MASK);

                  for (k = 0; k < RARCH_FIRST_CUSTOM_BIND; k++)
                  {
                     bool pressed = (ret & (1 << k)) != 0;
                     const struct retro_keybind *bind =
                        &input_config_binds[i][k];

                     if (pressed)
                        BIT256_SET_PTR(p_new_state, k);

                     /* A button bound to an axis (a trigger) has a
                      * pressure before it counts as pressed, which is
                      * past the axis threshold: a remap carries it
                      * from 0, as the button's own read does. */
                     if (     ((remap_pressure >> k) & 1)
                           && RETRO_KEYBIND_VALID(bind)
                           && (pressed
                              || bind->joyaxis != AXIS_NONE
                              || joypad_info[i].auto_binds[k].joyaxis
                                 != AXIS_NONE))
                     {
                        int16_t   val =
                           input_joypad_analog_button(i,
                                 input_st->port_deadzone[i][1],
                                 input_analog_sensitivity,
                                 joypad,
                                 &joypad_info[i],
                                 k,
                                 bind
                                 );
                        if (val)
                           p_new_state->analog_buttons[k] = val;
                     }
                  }

                  /* Process both axes of each analog stick together,
                   * computing radial deadzone magnitude only once
                   * per stick instead of once per axis. */
                  for (k = 0; k < 2; k++)
                  {
                     int16_t stick_x = 0;
                     int16_t stick_y = 0;
                     if (!((remap_axes >> (k * 4)) & 0x0F))
                        continue;
                     if (input_joypad_analog_stick(
                              input_analog_dpad_mode,
                              input_st->port_deadzone[i][0],
                              input_analog_sensitivity,
                              joypad, &joypad_info[i],
                              (unsigned)i, k, input_config_binds[i],
                              &stick_x, &stick_y, NULL))
                     {
                        unsigned off_x = 0 + (k * 4);
                        unsigned off_y = 0 + (k * 4) + 2;
                        if (stick_x >= 0)
                           p_new_state->analogs[off_x]     = stick_x;
                        else
                           p_new_state->analogs[off_x + 1] = stick_x;
                        if (stick_y >= 0)
                           p_new_state->analogs[off_y]     = stick_y;
                        else
                           p_new_state->analogs[off_y + 1] = stick_y;
                     }
                  }
               }
               break;
            default:
               break;
         }

         /* mapper */
         switch (device)
         {
            /* keyboard to gamepad remapping */
            case RETRO_DEVICE_KEYBOARD:
               for (j = 0; j < RARCH_CUSTOM_BIND_LIST_END; j++)
               {
                  unsigned current_button_value;
                  unsigned remap_key =
                        settings->uints.input_keymapper_ids[i][j];

                  if (remap_key == RETROK_UNKNOWN)
                     continue;

                  if (j >= RARCH_FIRST_CUSTOM_BIND && j < RARCH_ANALOG_BIND_LIST_END)
                  {
                     int16_t current_axis_value = p_new_state->analogs[j - RARCH_FIRST_CUSTOM_BIND];
                     current_button_value = abs(current_axis_value) >
                           joypad_info[i].axis_threshold
                            * 32767;
                  }
                  else
                     current_button_value = BIT256_GET_PTR(p_new_state, j);

#ifdef HAVE_OVERLAY
                  if (poll_overlay && i == 0)
                  {
                     input_overlay_state_t *ol_state  = overlay_pointer
                        ? INPUT_OVERLAY_ST(overlay_pointer) : NULL;
                     if (ol_state)
                        current_button_value |= BIT256_GET(ol_state->buttons, j);
                  }
#endif
                  /* Press */
                  if ((current_button_value == 1)
                        && !MAPPER_GET_KEY(handle, remap_key))
                  {
                     handle->key_button[remap_key] = (unsigned)j;

                     MAPPER_SET_KEY(handle, remap_key);
                     input_keyboard_event(true,
                           remap_key,
                           0, 0, RETRO_DEVICE_KEYBOARD);
                  }
                  /* Release */
                  else if ((current_button_value == 0)
                        && MAPPER_GET_KEY(handle, remap_key))
                  {
                     if (handle->key_button[remap_key] != j)
                        continue;

                     input_keyboard_event(false,
                           remap_key,
                           0, 0, RETRO_DEVICE_KEYBOARD);
                     MAPPER_UNSET_KEY(handle, remap_key);
                  }
               }
               break;

               /* gamepad remapping */
            case RETRO_DEVICE_JOYPAD:
            case RETRO_DEVICE_ANALOG:
               /* this loop iterates on all users and all buttons,
                * and checks if a pressed button is assigned to any
                * other button than the default one, then it sets
                * the bit on the mapper input bitmap, later on the
                * original input is cleared in input_state */
               BIT256_CLEAR_ALL(handle->buttons[i]);

               for (j = 0; j < 8; j++)
                  handle->analog_value[i][j] = 0;

               /* a macro playing for this user: its step's buttons,
                * pressed as a remapped button is */
               if (input_macros.users & (1u << i))
                  handle->buttons[i].data[0] |= input_macro_frame((unsigned)i);
               /* the touchpad's halves, pressed in: as remapped buttons */
               if (input_remap_kept.halves & (1u << i))
                  handle->buttons[i].data[0] |= input_touchpad_halves(
                        settings, joypad, joypad_info[i].joy_idx, (unsigned)i);

               for (j = 0; j < RARCH_FIRST_CUSTOM_BIND; j++)
               {
                  bool remap_valid;
                  unsigned remap_button         =
                        settings->uints.input_remap_ids[i][j];
                  unsigned current_button_value =
                        BIT256_GET_PTR(p_new_state, j);

#ifdef HAVE_OVERLAY
                  if (poll_overlay && i == 0)
                  {
                     input_overlay_state_t *ol_state  =
                          overlay_pointer
                        ? INPUT_OVERLAY_ST(overlay_pointer)
                        : NULL;
                     if (ol_state)
                        current_button_value |= BIT256_GET(ol_state->buttons, j);
                  }
#endif
                  /* Pressed, or pressed in part: a trigger short of
                   * the axis threshold has a pressure but no press.
                   * What it is remapped onto gets the pressure - a
                   * button without the press, a stick axis as far as
                   * it is pulled. */
                  remap_valid                   =
                        (     (current_button_value == 1)
                           || p_new_state->analog_buttons[j])
                     && (j != remap_button)
                     && (remap_button != RARCH_UNMAPPED);

#ifdef HAVE_ACCESSIBILITY
                  /* gamepad override */
                  if (     (i == 0)
                        && input_st->gamepad_input_override & (1 << j))
                  {
                     BIT256_SET(handle->buttons[i], j);
                  }
#endif

                  if (remap_valid)
                  {
                     if (remap_button < RARCH_FIRST_CUSTOM_BIND)
                     {
                        /* A press with no pressure reading, e.g. from an
                         * overlay or the keyboard, counts as fully pressed. */
                        uint16_t pressure = p_new_state->analog_buttons[j]
                           ? p_new_state->analog_buttons[j]
                           : 0x7fff;

                        if (current_button_value == 1)
                           BIT256_SET(handle->buttons[i], remap_button);

                        /* If there are multiple physical buttons remapped to
                         * the same virtual button, e.g. A and B on the
                         * controller are both mapped to X, then whichever is
                         * being pressed hardest is what sets the pressure
                         * value for the mapped button. */
                        if (pressure > handle->buttons[i].analog_buttons[remap_button])
                           handle->buttons[i].analog_buttons[remap_button] = pressure;
                     }
                     else
                     {
                        unsigned remap_axis_bind =
                              remap_button - RARCH_FIRST_CUSTOM_BIND;
                        int      invert          = 1;

                        /* Bound: analog_value is int16_t[8].  remap_button
                         * comes from settings->uints.input_remap_ids[][]
                         * which is loaded from .rmp config files;
                         * input_remapping_load_file's config_get_int
                         * accepts any integer, so a malformed .rmp can
                         * supply remap_button anywhere in (RARCH_FIRST_
                         * CUSTOM_BIND, INT_MAX], producing a write at
                         * arbitrary offset past analog_value[i].  Reject
                         * out-of-range targets here. */
                        if (remap_axis_bind >= ARRAY_SIZE(handle->analog_value[i]))
                           continue;

                        if (remap_button % 2 != 0)
                           invert = -1;

                        handle->analog_value[i][remap_axis_bind] =
                              (p_new_state->analog_buttons[j]
                               ? p_new_state->analog_buttons[j]
                               : 32767) * invert;
                     }
                  }
               }

               for (j = 0; j < 8; j++)
               {
                  unsigned k                 = (unsigned)j + RARCH_FIRST_CUSTOM_BIND;
                  int16_t current_axis_value = p_new_state->analogs[j];
                  unsigned remap_axis        = settings->uints.input_remap_ids[i][k];

                  if (
                        (
                            abs(current_axis_value) > 0
                        && (k != remap_axis)
                        && (remap_axis != RARCH_UNMAPPED)
                        )
                     )
                  {
                     if (remap_axis < RARCH_FIRST_CUSTOM_BIND &&
                           abs(current_axis_value) >
                           joypad_info[i].axis_threshold
                            * 32767)
                     {
                        BIT256_SET(handle->buttons[i], remap_axis);
                     }
                     else
                     {
                        unsigned remap_axis_bind =
                           remap_axis - RARCH_FIRST_CUSTOM_BIND;

                        /* Pre-patch this read 'sizeof(handle->analog_value[i])'
                         * which is 16 (bytes), but the array has 8 elements;
                         * any remap_axis_bind in [8, 15] caused an OOB write.
                         * Use ARRAY_SIZE so the check is in elements. */
                        if (remap_axis_bind < ARRAY_SIZE(handle->analog_value[i]))
                        {
                           int invert = 1;
                           if (     (k % 2 == 0 && remap_axis % 2 != 0)
                                 || (k % 2 != 0 && remap_axis % 2 == 0)
                              )
                              invert = -1;

                           handle->analog_value[i][
                              remap_axis_bind] =
                                 current_axis_value * invert;
                        }
                     }
                  }

               }
               break;
            default:
               break;
         }
         } /* if (do_remap) */
      } /* for (i = 0; i < max_users; i++) */
   }

#ifdef HAVE_COMMAND
   command_frame_start();
   /* The interfaces outlive a content load, but the core they would
    * reach does not: what arrives meanwhile waits for it. */
   if (!command_interfaces_held())
   {
      bool command_state_drop       = input_command_state_collected;
      input_command_state_collected = false;
      for (i = 0; i < ARRAY_SIZE(input_st->command)
            && !command_interfaces_held(); i++)
      {
         if (input_st->command[i])
         {
            if (command_state_drop)
               memset(input_st->command[i]->state,
                      0, sizeof(input_st->command[i]->state));

            input_st->command[i]->poll(
               input_st->command[i]);
         }
      }
   }
#endif

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   if (input_st->remote)
      input_remote_poll(input_st, settings, max_users);
#endif
#ifdef HAVE_BSV_MOVIE
   if (BSV_MOVIE_IS_PLAYBACK_ON())
      bsv_movie_poll(input_st);
#endif

   /* The core hold: each button stays held back until it is let go.
    * Only while one is; the read is the core's own view of the port. */
   if (input_st->core_hold_armed)
   {
      unsigned port;
      uint16_t any = 0;
      for (port = 0; port < max_users; port++)
      {
         unsigned id;
         /* the mouse's buttons, the lightgun's, the pointer pressed */
         for (id = 0; id < 32 && input_st->core_hold_mouse[port]; id++)
            if (     (input_st->core_hold_mouse[port] & (1u << id))
                  && !input_state_internal(input_st, settings, port,
                        RETRO_DEVICE_MOUSE, 0, id))
               input_st->core_hold_mouse[port] &= (uint16_t)~(1u << id);
         for (id = 0; id < 32 && input_st->core_hold_gun[port]; id++)
            if (     (input_st->core_hold_gun[port] & (1u << id))
                  && !input_state_internal(input_st, settings, port,
                        RETRO_DEVICE_LIGHTGUN, 0, id))
               input_st->core_hold_gun[port] &= ~(1u << id);
         if (     input_st->core_hold_pointer[port]
               && !input_state_internal(input_st, settings, port,
                     RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED))
            input_st->core_hold_pointer[port] = 0;
         if (     input_st->core_hold_mouse[port]
               || input_st->core_hold_gun[port]
               || input_st->core_hold_pointer[port])
            any |= 1;

         if (!input_st->core_hold_mask[port])
            continue;
         input_st->core_hold_mask[port] &= (uint16_t)input_state_internal(
               input_st, settings, port, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_MASK);
         any |= input_st->core_hold_mask[port];
      }
      for (; port < MAX_USERS; port++)
      {
         input_st->core_hold_mask[port]    = 0;
         input_st->core_hold_mouse[port]   = 0;
         input_st->core_hold_gun[port]     = 0;
         input_st->core_hold_pointer[port] = 0;
      }
      /* the keys: each one still held back is read, a word of them
       * skipped at a time once it is clear */
      {
         unsigned w;
         for (w = 0; w < ARRAY_SIZE(input_st->core_hold_keys); w++)
         {
            uint32_t word = input_st->core_hold_keys[w];
            unsigned b;
            if (!word)
               continue;
            for (b = 0; b < 32; b++)
            {
               unsigned key = w * 32 + b;
               if (!(word & (1u << b)))
                  continue;
               if (     key >= RETROK_LAST
                     || !input_state_internal(input_st, settings, 0,
                           RETRO_DEVICE_KEYBOARD, 0, key))
                  word &= ~(1u << b);
            }
            input_st->core_hold_keys[w] = word;
            any |= (word != 0);
         }
      }
      if (!any)
      {
         input_st->core_hold_armed = false;
         input_core_read_gate_set(input_st);
      }
   }
}

/* The quarter turns to turn a core's directions by: the setting, or
 * with 'Auto' what Video Rotation is set to. */
static unsigned input_rotation_turns(settings_t *settings)
{
   unsigned turns = settings->uints.input_rotation;
   if (turns == INPUT_ROTATION_AUTO)
      turns = settings->uints.video_rotation;
   return turns & 3;
}

/* The D-Pad of @view turned: with the picture a quarter turn round,
 * left on the controller is up in the game, up is right, and so on. */
static int16_t input_rotation_dpad(unsigned turns, int16_t view)
{
   /* clockwise from up, as the controller has them */
   static const uint8_t id[4] = {
      RETRO_DEVICE_ID_JOYPAD_UP,   RETRO_DEVICE_ID_JOYPAD_RIGHT,
      RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT };
   unsigned i;
   unsigned in  = (uint16_t)view;
   unsigned out = in & ~(  (1u << RETRO_DEVICE_ID_JOYPAD_UP)
                         | (1u << RETRO_DEVICE_ID_JOYPAD_DOWN)
                         | (1u << RETRO_DEVICE_ID_JOYPAD_LEFT)
                         | (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT));
   for (i = 0; i < 4; i++)
      if (in & (1u << id[i]))
         out |= 1u << id[(i + turns) & 3];
   return (int16_t)out;
}

/* One axis of a stick turned the same way: @value is the axis asked
 * for, @other the stick's other axis. */
static int16_t input_rotation_axis(unsigned turns, unsigned id,
      int16_t value, int16_t other)
{
   int v;
   switch (turns)
   {
      case 1:
         v = (id == RETRO_DEVICE_ID_ANALOG_X) ? -other : other;
         break;
      case 2:
         v = -value;
         break;
      case 3:
         v = (id == RETRO_DEVICE_ID_ANALOG_X) ? other : -other;
         break;
      default:
         return value;
   }
   return (int16_t)((v > 32767) ? 32767 : v);
}

/* One axis of the D-Pad: @a and @b are its two buttons' bits. Returns
 * the bits to take out of @held. */
static unsigned input_socd_axis(unsigned mode, unsigned held,
      unsigned before, unsigned a, unsigned b, uint8_t *winner)
{
   if ((held & (a | b)) != (a | b))
   {
      *winner = 0;
      return 0;
   }
   switch (mode)
   {
      case INPUT_SOCD_NEUTRAL:
         return a | b;
      case INPUT_SOCD_UP:
         return b;
      case INPUT_SOCD_LAST:
      case INPUT_SOCD_FIRST:
         /* decided when the second one comes down; two that come down
          * together are neutral for as long as both stay held */
         if ((before & (a | b)) == a)
            *winner = (uint8_t)((mode == INPUT_SOCD_LAST) ? b : a);
         else if ((before & (a | b)) == b)
            *winner = (uint8_t)((mode == INPUT_SOCD_LAST) ? a : b);
         return (a | b) & ~(unsigned)*winner;
   }
   return 0;
}

/* The port's buttons as compiled for this frame, with opposite D-Pad
 * directions resolved as the SOCD settings say. */
static int16_t input_socd_clean(input_driver_state_t *input_st,
      unsigned horizontal, unsigned vertical, unsigned port, int16_t view)
{
   const unsigned up     = 1 << RETRO_DEVICE_ID_JOYPAD_UP;
   const unsigned down   = 1 << RETRO_DEVICE_ID_JOYPAD_DOWN;
   const unsigned left   = 1 << RETRO_DEVICE_ID_JOYPAD_LEFT;
   const unsigned right  = 1 << RETRO_DEVICE_ID_JOYPAD_RIGHT;
   unsigned held         = (uint16_t)view & (up | down | left | right);
   unsigned before       = input_st->socd_held[port];
   unsigned drop         = 0;

   if (horizontal)
      drop |= input_socd_axis(horizontal, held, before, left, right,
            &input_st->socd_winner[port][0]);
   if (vertical)
      drop |= input_socd_axis(vertical, held, before, up, down,
            &input_st->socd_winner[port][1]);
   input_st->socd_held[port] = (uint8_t)held;
   return (int16_t)((uint16_t)view & ~drop);
}

static void input_cmd_update(input_driver_state_t *input_st)
{
   unsigned p, a;
   bool     any = false;
   for (p = 0; p < MAX_USERS && !any; p++)
   {
      any = input_st->cmd_buttons[p] != 0;
      for (a = 0; a < 4 && !any; a++)
         any = input_st->cmd_analog[p][a] != 0;
   }
   input_st->cmd_input = any;
}

void input_driver_command_hold(unsigned port, unsigned control,
      int16_t value)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (port >= MAX_USERS || control >= 20)
      return;
   if (control >= 16)
      input_st->cmd_analog[port][control - 16] = value;
   else if (value)
      input_st->cmd_buttons[port] |=  (uint16_t)(1u << control);
   else
      input_st->cmd_buttons[port] &= ~(uint16_t)(1u << control);
   input_cmd_update(input_st);
}

void input_driver_command_release(unsigned port)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (port < MAX_USERS)
   {
      input_st->cmd_buttons[port] = 0;
      memset(input_st->cmd_analog[port], 0,
            sizeof(input_st->cmd_analog[port]));
   }
   else
   {
      memset(input_st->cmd_buttons, 0, sizeof(input_st->cmd_buttons));
      memset(input_st->cmd_analog,  0, sizeof(input_st->cmd_analog));
   }
   input_cmd_update(input_st);
}

bool input_driver_replay_recording(void)
{
#ifdef HAVE_BSV_MOVIE
   input_driver_state_t *input_st = &input_driver_st;
   return BSV_MOVIE_IS_RECORDING();
#else
   return false;
#endif
}

uint16_t input_driver_command_held(unsigned port, int16_t *analog)
{
   input_driver_state_t *input_st = &input_driver_st;
   if (port >= MAX_USERS)
   {
      memset(analog, 0, 4 * sizeof(*analog));
      return 0;
   }
   memcpy(analog, input_st->cmd_analog[port], 4 * sizeof(*analog));
   return input_st->cmd_buttons[port];
}

/* What SET_INPUT holds, over what the port reads */
static int16_t input_cmd_state(input_driver_state_t *input_st,
      unsigned port, unsigned device, unsigned idx, unsigned id,
      int16_t result)
{
   uint16_t held = input_st->cmd_buttons[port];

   switch (device & RETRO_DEVICE_MASK)
   {
      case RETRO_DEVICE_JOYPAD:
         if (idx == 0)
         {
            if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
               return (int16_t)((uint16_t)result | held);
            if (id < 16 && (held & (1u << id)))
               return 1;
         }
         break;
      case RETRO_DEVICE_ANALOG:
         if (idx == RETRO_DEVICE_INDEX_ANALOG_BUTTON)
         {
            if (id < 16 && (held & (1u << id)))
               return 0x7fff;
         }
         else if (   idx <= RETRO_DEVICE_INDEX_ANALOG_RIGHT
                  && id  <= RETRO_DEVICE_ID_ANALOG_Y
                  && input_st->cmd_analog[port][idx * 2 + id])
            return input_st->cmd_analog[port][idx * 2 + id];
         break;
      default:
         break;
   }
   return result;
}

static uint16_t input_enabler_tap_first(input_driver_state_t *input_st);

int16_t input_driver_state_wrapper(unsigned port, unsigned device,
      unsigned idx, unsigned id)
{
   input_driver_state_t
      *input_st                = &input_driver_st;
   /* asked for where it is needed: a button read from the frame's view,
    * which is most reads, needs no setting */
   settings_t *settings        = NULL;
   int16_t result              = 0;

   /* The port comes from the core, and indexes per-port arrays here
    * and below. */
   if (port >= MAX_USERS)
      return 0;

#ifdef HAVE_BSV_MOVIE
   if (BSV_MOVIE_IS_PLAYBACK_ON())
     return bsv_movie_read_state(input_st, port, device, idx, id);
#endif

   /* Read input state.
    *
    * The RetroPad's buttons come from the frame's view of the port: a
    * word holding all sixteen, compiled once through the mask path of
    * input_state_internal().  After that a button or a mask query is
    * a read of that word, however many a core makes and whichever way
    * it asks.
    *
    * A core that reads button by button used to walk the port
    * mapping, remaps, turbo, hold and overlay once per button.  The
    * view is compiled on its second button of the frame, not its
    * first: a core that reads a single button a frame keeps the cost
    * it had, and one that reads more pays for the walk once.  A core
    * that asks for the mask already got its buttons compiled this
    * way.  samples/runloop/frontend_overhead holds the two readings
    * to the same result, frame for frame. */
   if (     (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD
         && idx == 0
         && (   id <  RARCH_FIRST_CUSTOM_BIND
             || id == RETRO_DEVICE_ID_JOYPAD_MASK))
   {
      const uint16_t port_bit = (uint16_t)(1 << port);

      /* Once the view is compiled a query is the read at the bottom:
       * the settings that decide when to compile it are not looked at
       * again for the rest of the frame. */
      if (!(input_st->frame_valid.view & port_bit))
      {
         /* SOCD cleaning needs both directions of an axis, so with it
          * on the view is compiled on the frame's first button too */
         unsigned socd_h;
         unsigned socd_v;
         unsigned turns;

         settings             = config_get_ptr();
         socd_h               = settings->uints.input_socd_horizontal;
         socd_v               = settings->uints.input_socd_vertical;
         /* and turning the D-Pad needs all four */
         turns                = settings->uints.input_rotation
            ? input_rotation_turns(settings) : 0;

         if (     id == RETRO_DEVICE_ID_JOYPAD_MASK
               || (input_st->frame_valid.asked & port_bit)
               || socd_h || socd_v || turns)
         {
            input_st->frame_view_joypad[port] = input_state_internal(
                  input_st, settings, port, RETRO_DEVICE_JOYPAD, 0,
                  RETRO_DEVICE_ID_JOYPAD_MASK);
            /* turned first, cleaned after */
            if (turns)
               input_st->frame_view_joypad[port] = input_rotation_dpad(
                     turns, input_st->frame_view_joypad[port]);
            if (socd_h || socd_v)
               input_st->frame_view_joypad[port] = input_socd_clean(
                     input_st, socd_h, socd_v, port,
                     input_st->frame_view_joypad[port]);
            input_st->frame_valid.view       |= port_bit;
         }
      }

      if (!(input_st->frame_valid.view & port_bit))
      {
         /* the frame's first button for this port */
         input_st->frame_valid.asked |= port_bit;
         result = input_state_internal(input_st, settings,
               port, device, idx, id);
      }
      else if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
         result = input_st->frame_view_joypad[port];
      else
         result = ((uint16_t)input_st->frame_view_joypad[port] >> id) & 1;
   }
   else
   {
      settings = config_get_ptr();
      result = input_state_internal(input_st, settings, port, device, idx, id);
      /* a stick, turned as the D-Pad is: it takes the other axis too */
      if (     settings->uints.input_rotation
            && (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_ANALOG
            && (   idx == RETRO_DEVICE_INDEX_ANALOG_LEFT
                || idx == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
            && (   id  == RETRO_DEVICE_ID_ANALOG_X
                || id  == RETRO_DEVICE_ID_ANALOG_Y))
      {
         unsigned turns = input_rotation_turns(settings);
         if (turns & 1)
            result = input_rotation_axis(turns, id, result,
                  input_state_internal(input_st, settings, port, device, idx,
                     (id == RETRO_DEVICE_ID_ANALOG_X)
                     ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X));
         else if (turns)
            result = input_rotation_axis(turns, id, result, 0);
      }
   }

   /* buttons and keys held back since the menu closed, until let go;
    * and the enabler's game buttons (Hotkey Enable Tap Delay) */
   if (input_st->core_read_gate)
   {
      /* Tap Delay: a press of an idle enabler, polled after the hotkey
       * pass */
      if (     input_enabler_tap.idle_mask
            && port == input_enabler_tap.port
            && (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD
            && idx == 0)
      {
         uint16_t bits = (id == RETRO_DEVICE_ID_JOYPAD_MASK)
            ? (uint16_t)result
            : (id < RARCH_FIRST_CUSTOM_BIND && result)
            ? (uint16_t)(1u << id) : 0;
         if (bits & input_enabler_tap.idle_mask)
         {
            uint16_t first = input_enabler_tap_first(input_st);
            if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
               result = (int16_t)((uint16_t)result & ~first);
            else if (first & bits)
               result = 0;
         }
      }
      if (     input_st->enabler_tap_active
            && port == input_enabler_tap.port
            && (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD
            && idx == 0)
      {
         if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
            result = (int16_t)(((uint16_t)result & ~input_enabler_tap.withhold)
                  | input_enabler_tap.force);
         else if (id < RARCH_FIRST_CUSTOM_BIND)
         {
            if (input_enabler_tap.withhold & (1u << id))
               result = 0;
            if (input_enabler_tap.force & (1u << id))
               result = 1;
         }
      }
      if (     (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD
            && idx == 0)
      {
         uint16_t held_back = input_st->core_hold_mask[port];
         if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
            result = (int16_t)((uint16_t)result & ~held_back);
         else if (id < RARCH_FIRST_CUSTOM_BIND && (held_back & (1u << id)))
            result = 0;
      }
      else if (     (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_KEYBOARD
               && id < RETROK_LAST
               && (input_st->core_hold_keys[id >> 5] & (1u << (id & 31))))
         result = 0;
      else if (port < MAX_USERS)
      {
         switch (device & RETRO_DEVICE_MASK)
         {
            case RETRO_DEVICE_MOUSE:
               if (id < 16 && (input_st->core_hold_mouse[port] & (1u << id)))
                  result = 0;
               break;
            case RETRO_DEVICE_LIGHTGUN:
               if (id < 32 && (input_st->core_hold_gun[port] & (1u << id)))
                  result = 0;
               break;
            case RETRO_DEVICE_POINTER:
               if (     id == RETRO_DEVICE_ID_POINTER_PRESSED
                     && input_st->core_hold_pointer[port])
                  result = 0;
               break;
            default:
               break;
         }
      }
   }

   if (input_st->cmd_input && !input_cmd_forbidden())
      result = input_cmd_state(input_st, port, device, idx, id, result);

   /* Register any analog stick input requests for
    * this 'virtual' (core) port.  The first one switches
    * analog-to-d-pad off for the port, which changes its buttons:
    * the view is compiled again for the queries that follow. */
   /* a core that reads the touchpad has it to itself */
   if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_TOUCHPAD)
      input_st->touchpad_requested[port] = true;

   if (     (device == RETRO_DEVICE_ANALOG)
       && ( (idx    == RETRO_DEVICE_INDEX_ANALOG_LEFT)
       ||   (idx    == RETRO_DEVICE_INDEX_ANALOG_RIGHT))
       && !input_st->analog_requested[port])
   {
      input_st->analog_requested[port] = true;
      input_st->frame_valid.view      &= ~(1 << port);
      input_st->frame_valid.asked     &= ~(1 << port);
   }

#ifdef HAVE_BSV_MOVIE
   if (BSV_MOVIE_IS_RECORDING()
         && !BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle))
#ifdef HAVE_REWIND
      if (!state_manager_frame_is_reversed())
#endif
      bsv_movie_push_input_event(
            input_st->bsv_movie_state_handle,
            port,
            device,
            idx,
            id,
            result);
#endif

#ifdef HAVE_GAME_AI
   if (!settings)
      settings = config_get_ptr();
   if (settings->bools.game_ai_override_p1 && port == 0)
      result |= game_ai_input(port, device, idx, id, result);
   if (settings->bools.game_ai_override_p2 && port == 1)
      result |= game_ai_input(port, device, idx, id, result);
#endif

   return result;
}

#ifdef HAVE_HID
void *hid_driver_get_data(void)
{
   return (void*)input_driver_st.hid_data;
}

/* This is only to be called after we've invoked free() on the
 * HID driver; the memory will have already been freed, so we need to
 * reset the pointer.
 */
void hid_driver_reset_data(void) { input_driver_st.hid_data = NULL; }

/**
 * config_get_hid_driver_options:
 *
 * Get an enumerated list of all HID driver names, separated by '|'.
 *
 * Returns: string listing of all HID driver names, separated by '|'.
 **/
const char* config_get_hid_driver_options(void)
{
   return char_list_new_special(STRING_LIST_INPUT_HID_DRIVERS, NULL);
}

/**
 * input_hid_init_first:
 *
 * Finds first suitable HID driver and initializes.
 *
 * Returns: HID driver if found, otherwise NULL.
 **/
const hid_driver_t *input_hid_init_first(void)
{
   unsigned i;
   input_driver_state_t *input_st = &input_driver_st;

   for (i = 0; hid_drivers[i]; i++)
   {
      input_st->hid_data = hid_drivers[i]->init();

      if (input_st->hid_data)
      {
         RARCH_LOG("[Input] Found HID driver: \"%s\".\n",
               hid_drivers[i]->ident);
         return hid_drivers[i];
      }
   }

   return NULL;
}
#endif

void input_remapping_cache_global_config(void)
{
   unsigned i;
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = &input_driver_st;

   for (i = 0; i < MAX_USERS; i++)
   {
      /* Libretro device type is always set to
       * RETRO_DEVICE_JOYPAD globally *unless*
       * an override has been set via the command
       * line interface */
      unsigned device = RETRO_DEVICE_JOYPAD;

      if (retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_LIBRETRO_DEVICE, &i))
         device = settings->uints.input_libretro_device[i];

      input_st->remapping_cache.analog_dpad_mode[i] = settings->uints.input_analog_dpad_mode[i];
      input_st->remapping_cache.libretro_device[i]  = device;
   }

   input_st->remapping_cache.turbo_enable     = settings->bools.input_turbo_enable;
   input_st->remapping_cache.turbo_allow_dpad = settings->bools.input_turbo_allow_dpad;
   input_st->remapping_cache.turbo_bind       = settings->ints.input_turbo_bind;
   input_st->remapping_cache.turbo_mode       = settings->uints.input_turbo_mode;
   input_st->remapping_cache.turbo_button     = settings->uints.input_turbo_button;
   input_st->remapping_cache.turbo_period     = settings->uints.input_turbo_period;
   input_st->remapping_cache.turbo_duty_cycle = settings->uints.input_turbo_duty_cycle;
}

void input_remapping_restore_global_config(bool clear_cache, bool restore_analog_dpad_mode)
{
   unsigned i;
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = &input_driver_st;

   input_config_binds_changed();

   if (!(input_st->flags & INP_FLAG_REMAPPING_CACHE_ACTIVE))
      goto end;

   for (i = 0; i < MAX_USERS; i++)
   {
      if (restore_analog_dpad_mode)
         configuration_set_uint(settings,
               settings->uints.input_analog_dpad_mode[i],
               input_st->remapping_cache.analog_dpad_mode[i]);

      configuration_set_uint(settings,
            settings->uints.input_libretro_device[i],
            input_st->remapping_cache.libretro_device[i]);
   }

   configuration_set_bool(settings,
         settings->bools.input_turbo_enable,
         input_st->remapping_cache.turbo_enable);

   configuration_set_bool(settings,
         settings->bools.input_turbo_allow_dpad,
         input_st->remapping_cache.turbo_allow_dpad);

   configuration_set_int(settings,
         settings->ints.input_turbo_bind,
         input_st->remapping_cache.turbo_bind);

   configuration_set_uint(settings,
         settings->uints.input_turbo_mode,
         input_st->remapping_cache.turbo_mode);

   configuration_set_uint(settings,
         settings->uints.input_turbo_button,
         input_st->remapping_cache.turbo_button);

   configuration_set_uint(settings,
         settings->uints.input_turbo_period,
         input_st->remapping_cache.turbo_period);

   configuration_set_uint(settings,
         settings->uints.input_turbo_duty_cycle,
         input_st->remapping_cache.turbo_duty_cycle);

end:
   if (clear_cache)
      input_st->flags &= ~INP_FLAG_REMAPPING_CACHE_ACTIVE;
}

/* Netplay's ports are the session's, and a replay has to see the
 * ports it was recorded with. */
static bool input_first_press_blocked(void)
{
#ifdef HAVE_BSV_MOVIE
   if (input_driver_st.bsv_movie_state.flags & (
              BSV_FLAG_MOVIE_START_RECORDING
            | BSV_FLAG_MOVIE_START_PLAYBACK
            | BSV_FLAG_MOVIE_RECORDING
            | BSV_FLAG_MOVIE_PLAYBACK))
      return true;
#endif
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      return true;
#endif
   return false;
}

bool input_first_press_enabled(void)
{
   return config_get_ptr()->bools.input_assign_ports_on_button_press
      && !input_first_press_blocked();
}

bool input_first_press_assigned(unsigned user)
{
   return user < MAX_USERS
      && (input_driver_st.first_press_assigned & (1U << user)) != 0;
}

void input_first_press_set_by_hand(unsigned user)
{
   if (user < MAX_USERS)
      input_driver_st.first_press_assigned &= ~(1U << user);
}

/* Whichever was pressed, the user's controller and its keys go to
 * the core port together, so the notification names both. */
size_t input_first_press_describe(unsigned user, unsigned port,
      char *s, size_t len)
{
   unsigned k;
   settings_t *settings = config_get_ptr();
   const input_device_driver_t *joypad = input_driver_st.primary_joypad;
   unsigned joy_idx     = settings->uints.input_joypad_index[user];
   const char *name     = NULL;
   bool keys            = false;

#ifdef HAVE_OPENXR
   joypad = input_openxr_joypad(joypad);
#endif
   if (joypad && joypad->query_pad && joypad->query_pad(joy_idx))
   {
      name = input_config_get_device_display_name(joy_idx);
      if (!name || !*name)
         name = input_config_get_device_name(joy_idx);
   }
   for (k = 0; k < RARCH_FIRST_CUSTOM_BIND && !keys; k++)
      keys = RETRO_KEYBIND_KEY(&input_config_binds[user][k]) != RETROK_UNKNOWN;

   if (name && *name)
      return snprintf(s, len, msg_hash_to_str(keys
               ? MSG_DEVICE_AND_KEYBOARD_ASSIGNED_TO_CORE_PORT_NR
               : MSG_DEVICE_ASSIGNED_TO_CORE_PORT_NR),
            name, port + 1);
   if (keys)
      return snprintf(s, len,
            msg_hash_to_str(MSG_KEYBOARD_ASSIGNED_TO_CORE_PORT_NR),
            port + 1);
   {
      char who[32];
      snprintf(who, sizeof(who), "%s %u",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PORT), user + 1);
      return snprintf(s, len,
            msg_hash_to_str(MSG_DEVICE_ASSIGNED_TO_CORE_PORT_NR),
            who, port + 1);
   }
}

void input_first_press_apply(void)
{
   unsigned user, port;
   input_driver_state_t *input_st = &input_driver_st;
   settings_t *settings           = config_get_ptr();
   uint32_t pending               = input_st->first_press_pending;
   unsigned max_users             = settings->uints.input_max_users;
   bool mapped                    = false;

   input_st->first_press_pending  = 0;
   if (max_users > MAX_USERS)
      max_users                   = MAX_USERS;

   /* netplay or a replay began with users still unmapped: each gets
    * its own port, and the policy is off until content starts again */
   if (pending & INPUT_FIRST_PRESS_GIVE_UP)
   {
      for (user = 0; user < MAX_USERS; user++)
         if (settings->uints.input_remap_ports[user] >= MAX_USERS)
            settings->uints.input_remap_ports[user] = user;
      input_st->first_press_on = false;
      input_remapping_update_port_map();
      command_event(CMD_EVENT_CONTROLLER_INIT, NULL);
      return;
   }

   for (user = 0; user < max_users; user++)
   {
      char msg[256];
      size_t _len;

      if (     !(pending & (1U << user))
            || settings->uints.input_remap_ports[user] < MAX_USERS)
         continue;
      /* the lowest core port no user feeds */
      for (port = 0; port < max_users; port++)
         if (settings->uints.input_remap_port_map[port][0] >= MAX_USERS)
            break;
      if (port >= max_users)
         break;

      settings->uints.input_remap_ports[user] = port;
      input_st->first_press_assigned         |= (1U << user);
      input_remapping_update_port_map();
      mapped = true;

      _len = input_first_press_describe(user, port, msg, sizeof(msg));
      RARCH_LOG("[Input] %s.\n", msg);
      if (settings->bools.notification_show_autoconfig)
         runloop_msg_queue_push(msg, _len, 1, 100, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   /* the core is told the port's device, which the setting keeps; not
    * for a join once netplay or a replay owns the ports */
   if (     mapped
         || (   (pending & INPUT_FIRST_PRESS_ANNOUNCE)
             && !input_first_press_blocked()))
      command_event(CMD_EVENT_CONTROLLER_INIT, NULL);
}

unsigned input_remapping_user_port(unsigned user)
{
   if (user >= MAX_USERS)
      return MAX_USERS;
   return input_user_port(config_get_ptr(), user);
}

void input_remapping_update_port_map(void)
{
   unsigned i, j;
   settings_t *settings               = config_get_ptr();
   unsigned port_map_index[MAX_USERS] = {0};
   input_driver_state_t *input_st     = &input_driver_st;
   bool unmapped                      = false;

   input_config_binds_changed();
   input_join_make(settings, input_join_to);

   /* First pass: 'reset' port map */
   for (i = 0; i < MAX_USERS; i++)
      for (j = 0; j < (MAX_USERS + 1); j++)
         settings->uints.input_remap_port_map[i][j] = MAX_USERS;

   /* Second pass: assign port indices from
    * 'input_remap_ports' */
   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned remap_port = input_remapping_user_port(i);

      if (remap_port < MAX_USERS)
      {
         /* 'input_remap_port_map' provides a list of
          * 'physical' ports for each 'virtual' port
          * sampled in input_state().
          * (Note: in the following explanation, port
          * index starts from 0, rather than the frontend
          * display convention of 1)
          * For example - the following remap configuration
          * will map input devices 0+1 to port 0, and input
          * device 2 to port 1
          * > input_remap_ports[0] = 0;
          *   input_remap_ports[1] = 0;
          *   input_remap_ports[2] = 1;
          * This gives a port map of:
          * > input_remap_port_map[0] = { 0, 1, MAX_USERS, ... };
          *   input_remap_port_map[1] = { 2, MAX_USERS, ... }
          *   input_remap_port_map[2] = { MAX_USERS, ... }
          *   ...
          * A port map value of MAX_USERS indicates the end
          * of the 'physical' port list */
         settings->uints.input_remap_port_map[remap_port]
               [port_map_index[remap_port]] = i;
         port_map_index[remap_port]++;
         input_st->first_press_released[i] = 0;
      }
      else
         unmapped = true;
   }

   /* the poll looks for a first press only while there is a user
    * with no core port */
   input_st->first_press_live = unmapped && input_st->first_press_on;
}

/* The users on @user's core port, as bits, @user among them; @user
 * alone on None, but for user 1, with core port 1's users. */
static uint32_t input_port_sharers(const settings_t *settings,
      unsigned user);

/* The user the hotkeys are read on, as
 * input_driver_collect_system_input() works it out: user 1, or with
 * Hotkeys Follow Player 1 the first user on core port 1. */
static unsigned input_hotkey_user(const settings_t *settings)
{
   unsigned user;
   if (!settings->bools.input_hotkey_follows_player1)
      return 0;
   user = settings->uints.input_remap_port_map[0][0];
   return (user < MAX_USERS) ? user : 0;
}

unsigned input_config_hotkey_user(void)
{
   return input_hotkey_user(config_get_ptr());
}

/* As input_port_sharers(), by the join the poll will make: the menu
 * shows a change before any core runs. */
static uint32_t input_port_sharers_live(const settings_t *settings,
      unsigned user)
{
   unsigned u;
   uint32_t users        = 0;
   const unsigned *ports = settings->uints.input_remap_ports;
   unsigned port         = ports[input_config_user_player(user)];
   if (port >= MAX_USERS && !user)
      port = 0;
   if (port < MAX_USERS)
      for (u = 0; u < MAX_USERS; u++)
         if (ports[input_config_user_player(u)] == port)
            users |= 1U << u;
   return users | (1U << user);
}

uint32_t input_config_hotkey_listen_slots(void)
{
   unsigned u;
   uint32_t slots             = 0;
   const settings_t *settings = config_get_ptr();
   unsigned max_users         = settings->uints.input_max_users;
   /* who fires the hotkeys: the users on the hotkey user's core port */
   uint32_t users             = input_port_sharers_live(settings,
         input_hotkey_user(settings));

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   for (u = 1; u < max_users; u++)
   {
      unsigned s = settings->uints.input_joypad_index[u];
      if (     (users & (1U << u))
            && s < MAX_INPUT_DEVICES
            && s != settings->uints.input_joypad_index[0])
         slots |= 1U << s;
   }
   return slots;
}

bool input_config_hotkey_bind_own(unsigned slot, unsigned id)
{
   uint16_t joykey;
   uint32_t joyaxis;
   const settings_t *settings = config_get_ptr();

   /* a RetroPad bind is always its user's, in the set */
   if (id < RARCH_FIRST_META_KEY || id >= RARCH_BIND_LIST_END)
      return false;
   input_config_plays_as_hotkey(slot, id, &joykey, &joyaxis);
   if (joykey != NO_BTN || joyaxis != AXIS_NONE)
      return true;
   return slot != settings->uints.input_joypad_index[0]
      && slot != settings->uints.input_joypad_index[
            input_hotkey_user(settings)];
}

static uint32_t input_port_sharers(const settings_t *settings,
      unsigned user)
{
   unsigned port;
   uint32_t first = 0;
   for (port = 0; port < MAX_USERS; port++)
   {
      const unsigned *u = settings->uints.input_remap_port_map[port];
      uint32_t users    = 0;
      for (; *u < MAX_USERS; u++)
         users |= 1U << *u;
      if (users & (1U << user))
         return users;
      if (!port && !user)
         first = users;
   }
   return first | (1U << user);
}

void input_remapping_deinit(bool save_remap)
{
   runloop_state_t *runloop_st  = runloop_state_get_ptr();
   if (runloop_st->name.remapfile)
   {
      if (     save_remap
            && (  path_is_unanswered(runloop_st->name.remapfile)
               || !input_remapping_save_file(runloop_st->name.remapfile)))
         runloop_msg_save_failed(runloop_st->name.remapfile);

      free(runloop_st->name.remapfile);
   }
   runloop_st->name.remapfile   = NULL;
   runloop_st->flags           &= ~(RUNLOOP_FLAG_REMAPS_CORE_ACTIVE
                               |    RUNLOOP_FLAG_REMAPS_CONTENT_DIR_ACTIVE
                               |    RUNLOOP_FLAG_REMAPS_GAME_ACTIVE);
}

/* The defaults of what a remap changes, written into @settings and
 * nowhere else: every button and axis as itself, no key mapped, every
 * port its own (or none yet, under first-press assignment). @settings
 * may be the settings in use, or a copy being filled with the defaults
 * only to be compared against - the configuration does that to save
 * what differs - and filling a copy must not reset what is in use. */
void input_remapping_defaults_into(settings_t *settings)
{
   unsigned i, j;
   bool first_press = input_first_press_enabled();

   for (i = 0; i < MAX_USERS; i++)
   {
      /* Button, analog stick and keyboard remaps */
      for (j = 0; j < RARCH_ANALOG_BIND_LIST_END; j++)
      {
         configuration_set_uint(settings,
               settings->uints.input_remap_ids[i][j], j);

         configuration_set_uint(settings,
               settings->uints.input_keymapper_ids[i][j], RETROK_UNKNOWN);
      }

      /* Controller port remaps: none under first-press assignment */
      configuration_set_uint(settings,
            settings->uints.input_remap_ports[i],
            first_press ? MAX_USERS : i);
   }
}

bool input_remapping_user_changed(unsigned user)
{
   unsigned i;
   const settings_t *settings           = config_get_ptr();
   const input_driver_state_t *input_st = &input_driver_st;
   unsigned port                        = settings->uints.input_remap_ports[user];

   for (i = 0; i < RARCH_ANALOG_BIND_LIST_END; i++)
      if (     settings->uints.input_remap_ids[user][i]     != i
            || settings->uints.input_keymapper_ids[user][i] != RETROK_UNKNOWN)
         return true;
   if (     port != (input_st->first_press_on ? MAX_USERS : user)
         && !input_first_press_assigned(user))
      return true;
   return settings->uints.input_libretro_device[user]
            != input_st->remapping_cache.libretro_device[user]
       || settings->uints.input_analog_dpad_mode[user]
            != input_st->remapping_cache.analog_dpad_mode[user];
}

void input_remapping_set_defaults(bool clear_cache)
{
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = &input_driver_st;
   bool first_press               = input_first_press_enabled();

   input_config_binds_changed();

   input_remapping_defaults_into(settings);

   /* first-press assignment starts over; the setting is looked at
    * here, so changing it applies from the next content start */
   memset(input_st->first_press_released, 0,
         sizeof(input_st->first_press_released));
   input_st->first_press_pending  = 0;
   input_st->first_press_assigned = 0;
   input_st->first_press_on       = first_press;

   /* Need to call 'input_remapping_update_port_map()'
    * whenever 'settings->uints.input_remap_ports'
    * is modified */
   input_remapping_update_port_map();

   /* Restore 'global' settings that were cached on
    * the last core init
    * > Prevents remap changes from 'bleeding through'
    *   into the main config file */
   input_remapping_restore_global_config(clear_cache, true);
}

#ifdef HAVE_MENU
/* The D-pad's four are numbered up, down, left, right, which is what
 * lets a direction be worked out from the axis and the way. */
typedef char input_menu_dpad_ids_in_a_row[(
         RETRO_DEVICE_ID_JOYPAD_DOWN  == RETRO_DEVICE_ID_JOYPAD_UP   + 1
      && RETRO_DEVICE_ID_JOYPAD_LEFT  == RETRO_DEVICE_ID_JOYPAD_UP   + 2
      && RETRO_DEVICE_ID_JOYPAD_RIGHT == RETRO_DEVICE_ID_JOYPAD_LEFT + 1) ? 1 : -1];
#endif

/* What there is to do for entries on a frame that has any: a capture's
 * frame, the entries, and the commands they gave - carried out last,
 * since one may start the drivers again. Out of line, so that the
 * frame's input pass holds one call for all of it. */
INPUT_NOINLINE static void input_entries_work_frame(
      input_driver_state_t *input_st,
      const input_device_driver_t *joypad,
      unsigned hotkey_port, bool device_merge,
      input_bits_t *current_bits, retro_time_t now_us)
{
   /* (one being assigned by pressing takes the pad's buttons first:
    * on an empty row there can be one with no entries yet) */
   if (input_entries.work & 2)
      input_entry_capture_frame(current_bits, now_us);
   if (input_entries.work & 1)
   {
      input_entries_frame(input_st, joypad, hotkey_port,
            device_merge, current_bits, now_us);
      if (input_entries.command_count)
         input_entries_commands();
   }
}

/* Of @users, each one's RetroPad buttons on its own enabler's button */
static uint16_t input_enabler_tap_sharers(uint32_t users)
{
   uint16_t mask = 0;
   for (; users; users &= users - 1)
   {
      rarch_joypad_info_t info;
      const input_share_hot_t *t;
      uint16_t en;
      unsigned id;
      unsigned user = (unsigned)compat_ctz(users);
      input_user_joypad_info(&info, user);
      t  = input_share_hot_get(user, info.auto_binds);
      en = t->key[RARCH_ENABLE_HOTKEY - RARCH_FIRST_META_KEY];
      if (en == NO_BTN)
         continue;
      for (id = 0; id < RARCH_FIRST_CUSTOM_BIND; id++)
      {
         const struct retro_keybind *b = &input_config_binds[user][id];
         if ((b->joykey != NO_BTN ? b->joykey : info.auto_binds[id].joykey) == en)
            mask |= (uint16_t)(1u << id);
      }
   }
   return mask;
}

/* The hotkey port's RetroPad buttons sharing the enabler's button or key */
INPUT_NOINLINE static void input_enabler_tap_mask(unsigned hotkey_port)
{
   settings_t *settings                 = config_get_ptr();
   unsigned gen                         = input_config_binds_generation() + 1;
   unsigned joy                         = settings->uints.input_joypad_index[hotkey_port];
   const struct retro_keybind *autob    = input_autoconf_binds[joy < MAX_USERS ? joy : 0];
   const struct retro_keybind *en       = INPUT_CONFIG_BIND(hotkey_port, RARCH_ENABLE_HOTKEY);
   uint16_t en_pad = en->joykey != NO_BTN ? en->joykey : autob[RARCH_ENABLE_HOTKEY].joykey;
   unsigned en_key = RETRO_KEYBIND_KEY(en);
   uint16_t mask   = 0;
   unsigned id, c;

   for (id = 0; id < RARCH_FIRST_CUSTOM_BIND; id++)
   {
      const struct retro_keybind *b = &input_config_binds[hotkey_port][id];
      uint16_t pad = b->joykey != NO_BTN ? b->joykey : autob[id].joykey;
      if (     (en_pad != NO_BTN && pad == en_pad)
            || (en_key != RETROK_UNKNOWN && RETRO_KEYBIND_KEY(b) == en_key))
         mask |= (uint16_t)(1u << id);
   }
   /* the core port the hotkeys' port is read on */
   input_enabler_tap.port = (uint8_t)hotkey_port;
   for (c = 0; c < MAX_USERS; c++)
      if (settings->uints.input_remap_port_map[c][0] == hotkey_port)
      {
         input_enabler_tap.port = (uint8_t)c;
         break;
      }
   input_enabler_tap.mask = mask;
   input_enabler_tap.gen  = gen;
}

static void input_enabler_tap_idle(input_driver_state_t *input_st)
{
   memset(input_enabler_tap.user, 0, sizeof(input_enabler_tap.user));
   BIT256_CLEAR_ALL(input_enabler_tap.solo);
   input_enabler_tap.busy       = input_enabler_tap.pass  = 0;
   input_enabler_tap.withhold   = input_enabler_tap.force = 0;
   input_enabler_tap.idle       = input_enabler_tap.idle_mask = 0;
   input_st->enabler_tap_active = false;
   input_st->enabler_tap_idle   = false;
   input_core_read_gate_set(input_st);
}

/* The core's poll comes after the hotkey pass, so it has an enabler's
 * press a frame before the tap does: of the idle users, the enabler
 * buttons of those it has holding theirs. */
INPUT_NOINLINE static uint16_t input_enabler_tap_first(
      input_driver_state_t *input_st)
{
   const input_device_driver_t *joypad = INPUT_JOYPAD_FOR_READ(
         input_st, input_st->primary_joypad);
   uint32_t users       = input_enabler_tap.idle;
   uint16_t first       = 0;
   for (; users; users &= users - 1)
   {
      rarch_joypad_info_t info;
      unsigned user = (unsigned)compat_ctz(users);
      input_user_joypad_info(&info, user);
      if (user != input_enabler_tap.hotkey_port)
      {
         if (input_hotkey_share_pad(joypad, &info, user,
                  RARCH_ENABLE_HOTKEY))
            first |= input_enabler_tap_sharers(1U << user);
      }
      else if (input_state_wrap(input_st->current_driver,
               input_st->current_data, joypad, &info,
               (const retro_keybind_set *)input_config_binds,
               (input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED) != 0,
               user, RETRO_DEVICE_JOYPAD, 0, RARCH_ENABLE_HOTKEY))
         first |= input_enabler_tap.mask;
   }
   return first & input_enabler_tap.idle_mask;
}

INPUT_NOINLINE static void input_enabler_tap_frame(
      input_driver_state_t *input_st, unsigned delay_ms,
      unsigned hotkey_port, bool menu_alive, const input_bits_t *bits,
      retro_time_t now_us)
{
   uint32_t down     = input_enabler_tap.down;
   uint32_t hot      = input_enabler_tap.hot;
   uint32_t read     = input_enabler_tap.read;
   uint32_t busy     = 0;
   uint32_t pass     = 0;
   uint32_t todo;
   uint16_t withhold = 0;
   uint16_t force    = 0;
   uint16_t passing  = 0;
   unsigned w;

   input_enabler_tap.down = 0;
   input_enabler_tap.hot  = 0;
   input_enabler_tap.read = 0;
   if (     !menu_alive
         && input_enabler_tap.gen != input_config_binds_generation() + 1)
      input_enabler_tap_mask(hotkey_port);
   if (menu_alive)
   {
      input_enabler_tap_idle(input_st);
      return;
   }
   /* the hotkey port's: any hotkey other than the enabler */
   for (w = RARCH_FIRST_META_KEY >> 5; w < ARRAY_SIZE(bits->data); w++)
   {
      uint32_t word = bits->data[w] & ~input_enabler_tap.solo.data[w];
      if (w == (RARCH_FIRST_META_KEY >> 5))
         word &= ~((1u << (RARCH_FIRST_META_KEY & 31)) - 1);
      if (w == (RARCH_ENABLE_HOTKEY >> 5))
         word &= ~(1u << (RARCH_ENABLE_HOTKEY & 31));
      if (word)
         hot |= 1U << hotkey_port;
   }
   BIT256_CLEAR_ALL(input_enabler_tap.solo);

   for (todo = down | input_enabler_tap.busy; todo; todo &= todo - 1)
   {
      unsigned user               = (unsigned)compat_ctz(todo);
      uint32_t bit                = 1U << user;
      input_enabler_tap_user_t *t = &input_enabler_tap.user[user];
      uint16_t mask               = 0;

      switch (t->state)
      {
         case ENABLER_TAP_PLAY:
            if (t->frames && --t->frames)
               break;
            t->state = ENABLER_TAP_IDLE;
            /* fall through: a new press as it ends */
         case ENABLER_TAP_IDLE:
            if (down & bit)
            {
               t->state  = ENABLER_TAP_HELD;
               t->since  = now_us;
               t->frames = 1;
            }
            break;
         case ENABLER_TAP_HELD:
            if (hot & bit)
               t->state = ENABLER_TAP_SWALLOW;
            else if (!(down & bit))
            {
               /* two frames at least, for a core that polls late */
               t->state  = ENABLER_TAP_PLAY;
               if (t->frames < 2)
                  t->frames = 2;
            }
            else
            {
               if (t->frames < 0xffff)
                  t->frames++;
               if (now_us - t->since
                     >= (retro_time_t)delay_ms * 1000)
                  t->state = ENABLER_TAP_PASS;
            }
            break;
         case ENABLER_TAP_PASS:
            if (!(down & bit))
               t->state = ENABLER_TAP_IDLE;
            else if (hot & bit)
               t->state = ENABLER_TAP_SWALLOW;
            break;
         case ENABLER_TAP_SWALLOW:
            if (!(down & bit))
               t->state = ENABLER_TAP_IDLE;
            break;
      }

      if (t->state)
      {
         mask = (user == hotkey_port) ? input_enabler_tap.mask
            : input_enabler_tap_sharers(bit);
         if (!mask)
            t->state = ENABLER_TAP_IDLE;
      }
      switch (t->state)
      {
         case ENABLER_TAP_HELD:
         case ENABLER_TAP_SWALLOW:
            withhold |= mask;
            break;
         case ENABLER_TAP_PLAY:
            force    |= mask;
            break;
         case ENABLER_TAP_PASS:
            passing  |= mask;
            pass     |= bit;
            break;
      }
      if (t->state)
         busy |= bit;
   }

   input_enabler_tap.busy       = busy;
   input_enabler_tap.pass       = pass;
   /* a button another controller's hold has made the game's */
   input_enabler_tap.withhold   = withhold & ~passing;
   input_enabler_tap.force      = force;
   input_st->enabler_tap_active = (withhold | force) != 0;
   input_enabler_tap.hotkey_port = (uint8_t)hotkey_port;
   input_enabler_tap.idle       = read & ~busy;
   input_enabler_tap.idle_mask  = (uint16_t)(~passing
      & (  ((input_enabler_tap.idle & (1U << hotkey_port))
            ? input_enabler_tap.mask : 0)
         | input_enabler_tap_sharers(
            input_enabler_tap.idle & ~(1U << hotkey_port))));
   input_st->enabler_tap_idle   = input_enabler_tap.idle_mask != 0;
   input_core_read_gate_set(input_st);
}

#ifdef HAVE_MENU
/* @id is down this frame and is held back, as a control held across a
 * transition is (input_driver_hold_bits()), until it is let go. It is
 * marked down in @bits so the hold, whatever its phase, takes it out of
 * this frame as well. */
static void input_driver_hold_control(input_driver_state_t *input_st,
      input_bits_t *bits, unsigned id)
{
   unsigned phase = input_st->held_bits_phase & INPUT_HELD_PHASE;
   BIT256_SET_PTR(bits, id);
   if (!phase)
   {
      BIT256_CLEAR_ALL(input_st->held_bits);
      phase = 2;
   }
   if (phase == 2)
      BIT256_SET(input_st->held_bits, id);
   input_st->held_bits_phase = (uint8_t)(phase
         | (input_st->held_bits_phase & ~INPUT_HELD_PHASE));
}
#endif

#ifdef HAVE_MENU
/* Use the menu's combined keyboard and pad directions, but keep the
 * preview history separate from the core's per-port SOCD state. */
static void input_menu_socd_preview(struct menu_state *menu,
      const settings_t *settings, input_bits_t *bits, retro_time_t now)
{
   bool vertical = menu->stick_preview.id == MENU_ENUM_LABEL_INPUT_SOCD_VERTICAL;
   unsigned a = 1u << (vertical ? RETRO_DEVICE_ID_JOYPAD_UP : RETRO_DEVICE_ID_JOYPAD_LEFT);
   unsigned b = 1u << (vertical ? RETRO_DEVICE_ID_JOYPAD_DOWN : RETRO_DEVICE_ID_JOYPAD_RIGHT);
   unsigned mode = vertical ? settings->uints.input_socd_vertical
                            : settings->uints.input_socd_horizontal;
   unsigned held = bits->data[0] & (a | b);
   unsigned before = menu->socd_preview.held;
   unsigned drop;
   retro_time_t idle = now - menu->socd_preview.idle_since;

   /* Do not replay the navigation press that entered this row. */
   if (!menu->socd_preview.ready)
   {
      if (held)
         return;
      menu->socd_preview.ready = true;
   }
   if (held)
   {
      if (menu->socd_preview.demo)
      {
         before = 0;
         menu->socd_preview.winner = 0;
      }
      menu->socd_preview.demo = false;
      menu->socd_preview.idle_since = now;
      /* A single tap navigates on release. Once both are down,
       * consume the whole chord, including staggered releases. */
      if (!before)
         menu->socd_preview.pending = (uint8_t)held;
      if (held == (a | b))
         menu->socd_preview.pending = 0;
      bits->data[0] &= ~(a | b);
   }
   else if (!menu->socd_preview.demo && before)
   {
      bits->data[0] |= menu->socd_preview.pending;
      menu->socd_preview.pending = 0;
      menu->socd_preview.idle_since = now;
   }
   else if (idle >= 1500000)
   {
      unsigned step = (unsigned)((idle - 1500000) / 650000 % 10);
      unsigned first = step < 5 ? a : b;
      unsigned second = step < 5 ? b : a;
      step %= 5;
      menu->socd_preview.demo = true;
      held = step == 0 ? first : step <= 2 ? a | b : step == 3 ? second : 0;
      /* Reconstruct the first press even after a skipped frame. */
      before = first;
   }
   drop = input_socd_axis(mode, held, before, a, b, &menu->socd_preview.winner);
   menu->socd_preview.held = (uint8_t)held;
   menu->socd_preview.output = (uint8_t)(held & ~drop);
}

/* Sample even a port that cannot navigate the menu. Keep the two
 * positions from the same axis reads, including below the deadzone. */
static unsigned input_menu_stick_preview(input_driver_state_t *st,
      const settings_t *settings, const input_device_driver_t *joypad)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *rows = MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu, 0);
   const menu_file_list_cbs_t *cbs = rows && menu->selection_ptr < rows->size
         ? (const menu_file_list_cbs_t*)rows->list[menu->selection_ptr].actiondata : NULL;
   enum msg_hash_enums selected = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
   rarch_joypad_info_t info;
   unsigned port, i;
   if (menu_setting_is_socd(selected))
   {
      if (menu->stick_preview.id != selected)
      {
         memset(&menu->socd_preview, 0, sizeof(menu->socd_preview));
         menu->socd_preview.idle_since = st->collect_time_us - 1500000;
         menu->stick_preview.id = selected;
      }
      return MAX_USERS;
   }
   menu->stick_preview.id = MSG_UNKNOWN;
   if (!menu_setting_has_input_preview(selected))
      return MAX_USERS;
   memset(&menu->stick_preview, 0, sizeof(menu->stick_preview));
   menu->stick_preview.id = selected;
   port = menu_analog_port(selected);
   switch (menu_analog_label(selected))
   {
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:
         menu->stick_preview.zone = st->port_deadzone[port][0];
         break;
      case MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE:
         menu->stick_preview.zone = st->port_deadzone[port][1];
         break;
      case MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE:
         menu->stick_preview.zone = st->stick_outer[port];
         break;
      case MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE:
         menu->stick_preview.zone = st->stick_anti[port];
         break;
      default:
         break;
   }
   info.joy_idx = settings->uints.input_joypad_index[port];
   if (!joypad || info.joy_idx >= MAX_USERS || port >= settings->uints.input_max_users)
      return MAX_USERS;
   info.axis_threshold = settings->floats.input_player_axis_threshold[port];
   info.auto_binds = input_autoconf_binds[info.joy_idx];
   if (menu_analog_label(selected) == MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE)
   {
      input_preview_triggers(st, settings, joypad, &info, port,
            menu->stick_preview.triggers);
      return MAX_USERS;
   }
   for (i = 0; i < 2; i++)
   {
      unsigned id = RETRO_DEVICE_ID_JOYPAD_L3 + i;
      uint16_t key = input_config_binds[port][id].joykey;
      if (key == NO_BTN)
         key = info.auto_binds[id].joykey;
      menu->stick_preview.clicked[i] = joypad->button
            && input_analog_button_key(joypad, info.joy_idx, key);
      input_joypad_analog_stick(ANALOG_DPAD_NONE, st->port_deadzone[port][0],
            settings->floats.input_player_analog_sensitivity[port], joypad,
            &info, port, i, input_config_binds[port],
            &menu->stick_preview.output[i][0], &menu->stick_preview.output[i][1],
            menu->stick_preview.raw[i]);
   }
   return port;
}
#endif

void input_driver_collect_system_input(input_driver_state_t *input_st,
      settings_t *settings, input_bits_t *current_bits)
{
   rarch_joypad_info_t joypad_info;
   input_driver_t *input               = input_st->current_driver;
   const input_device_driver_t *joypad = NULL;
   unsigned block_delay                = settings->uints.input_hotkey_block_delay;
   /* Both of the arrays indexed below are [MAX_USERS]; the setting is
    * read from the config file and is not guaranteed to respect that. */
   uint8_t max_users                   = (settings->uints.input_max_users
         > MAX_USERS) ? MAX_USERS
         : (uint8_t)settings->uints.input_max_users;
   uint8_t port                        = 0;
   uint8_t hotkey_port                 = 0;
   uint32_t hotkey_share;
#ifdef HAVE_MENU
   uint32_t menu_users                 = 0;
   uint32_t guide_ports                = 0;
   unsigned preview_port               = MAX_USERS;
   bool all_users_control_menu         = settings->bools.input_all_users_control_menu;
   bool display_kb                     = menu_input_dialog_get_display_kb();
   bool menu_is_alive                  = !input_remote_pad_active()
         && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE);
   bool menu_input_active              = menu_is_alive &&
         !(settings->bools.menu_unified_controls && !display_kb);
#endif

   input_st->system_buttons_not_overlay = 0;
   /* The iteration's one clock reading: what is timed here, and the
    * hold after it, go by it instead of reading the clock again */
   input_st->collect_time_us            = runloop_state_get_ptr()->iter_time;

#ifdef HAVE_MENU
   /* While the menu is open its settings write binds, remaps and
    * device assignments through pointers they hold. They are counted
    * here, each frame it is open, where nothing else would count them. */
   if (menu_is_alive)
      input_config_binds_changed();
#endif

   /* Hotkeys and menu navigation read the controllers through the
    * stand-in while they are gated, the same as the core does. */
   input_driver_update_joypad_focus(input_st, settings);
   joypad                              = INPUT_JOYPAD_FOR_READ(
         input_st, input_st->primary_joypad);

   /* Gather input from each (enabled) joypad */
   /* The port the hotkeys are read on: the first, or with "Hotkeys
    * Follow Player 1" the one that player (the first user mapped to
    * core port 0) is mapped from. Worked out here once; it was worked
    * out again at each port. A move is a change to what a hotkey's
    * bind is for two ports, and is counted as a change to the binds. */
   /* (With the setting off and the hotkeys on the first port, as they
    * were last frame, there is nothing to work out or to compare: one
    * test, where there were two.) */
   if (settings->bools.input_hotkey_follows_player1 | input_hotkey_port_seen)
   {
      if (settings->bools.input_hotkey_follows_player1)
      {
         hotkey_port = settings->uints.input_remap_port_map[0][0];
         if (hotkey_port >= MAX_USERS)
            hotkey_port = 0;
      }
      if (hotkey_port != input_hotkey_port_seen)
      {
         input_hotkey_port_seen = hotkey_port;
         input_config_binds_changed();
      }
   }

   {
      /* the hotkey port's controller's own hotkey buttons */
      int own = input_plays_as_own(
            settings->uints.input_joypad_index[hotkey_port]);
      if (own != input_hotkey_port_own)
      {
         input_hotkey_port_own = own;
         input_config_binds_changed();
      }
   }

   /* the other users on the hotkey user's core port fire their
    * controllers' hotkeys */
   hotkey_share = input_port_sharers(settings, hotkey_port)
      & ~(1U << hotkey_port) & ((1U << max_users) - 1);
   input_hotkey_share_only = false;
#ifdef HAVE_MENU
   if (menu_is_alive && !display_kb)
      preview_port = input_menu_stick_preview(input_st, settings, joypad);
   else if (menu_is_alive)
      menu_state_get_ptr()->stick_preview.id = MSG_UNKNOWN;
   if (menu_is_alive && !all_users_control_menu)
      menu_users = input_port_sharers(settings, 0);
#ifdef HAVE_OVERLAY
   if (menu_is_alive)
   {
      struct menu_state *menu = menu_state_get_ptr();
      memset(menu->overlay_stick_axes, 0, sizeof(menu->overlay_stick_axes));
   }
#endif
#endif

   for (port = 0; port < (int)max_users; port++)
   {
#ifdef HAVE_MENU
      /* the menu is user 1's and its core port's, unless every user
       * controls it */
      if (     menu_is_alive
            && !all_users_control_menu
            && !(menu_users & (1U << port)))
         continue;
#endif
      joypad_info.axis_threshold             = settings->floats.input_player_axis_threshold[port];
      joypad_info.joy_idx                    = settings->uints.input_joypad_index[port];
      /* input_autoconf_binds is [MAX_USERS] and joy_idx comes from the
       * config file, so it can point past the end - the same bound the
       * rumble and autoconfig paths already apply. Fall back to the
       * first slot rather than skipping the port, so a bad index
       * degrades to the wrong binds instead of no input at all. */
      if (joypad_info.joy_idx >= MAX_USERS)
         joypad_info.joy_idx                 = 0;
      joypad_info.auto_binds                 = input_autoconf_binds[joypad_info.joy_idx];

#ifdef HAVE_MENU
      if (menu_is_alive && joypad)
      {
         uint8_t s;
         uint8_t a;
         int stick_below;
         int stick_above;
         int16_t stick_xy[2];
         uint16_t directions = 0;
         struct menu_state *guide = menu_state_get_ptr();

         if (settings->uints.input_joypad_index[port] < MAX_USERS
               && input_st->input_device_info[joypad_info.joy_idx].name[0])
            guide_ports |= 1U << port;

         input_stick_limits(joypad_info.axis_threshold, false,
               &stick_below, &stick_above);

         /* Keep the D-pad available while testing full stick travel. */
         for (s = RETRO_DEVICE_INDEX_ANALOG_LEFT;
              port != preview_port && s <= RETRO_DEVICE_INDEX_ANALOG_RIGHT; s++)
         {
            if (     (settings->bools.menu_disable_left_analog  && s == RETRO_DEVICE_INDEX_ANALOG_LEFT)
                  || (settings->bools.menu_disable_right_analog && s == RETRO_DEVICE_INDEX_ANALOG_RIGHT))
               continue;

            /* the stick read whole: its two axes were each read on
             * their own, the pad's four axes behind them twice over */
            stick_xy[0] = 0;
            stick_xy[1] = 0;
            input_joypad_analog_stick(
                  ANALOG_DPAD_NONE,
                  input_st->port_deadzone[port < MAX_USERS ? port : 0][0],
                  settings->floats.input_player_analog_sensitivity[port],
                  joypad,
                  &joypad_info,
                  port,
                  s,
                  input_config_binds[port],
                  &stick_xy[0], &stick_xy[1], NULL);

            for (a = RETRO_DEVICE_ID_ANALOG_X; a <= RETRO_DEVICE_ID_ANALOG_Y; a++)
            {
               int16_t ret = stick_xy[a];
#ifdef HAVE_OVERLAY
               if (!port)
                  guide->overlay_stick_axes[s][a] = ret;
#endif

               if (ret)
               {
                  bool playlist = false;

                  /* Keep the right stick separate for thumbnail cycling and grid zoom. */
                  if (s == RETRO_DEVICE_INDEX_ANALOG_RIGHT)
                  {
                     /* the list's first entry says what list it is */
                     struct menu_state *menu_st = menu_state_get_ptr();
                     menu_rows_t *list          =
                        MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu_st, 0);

                     switch ((list && list->size) ? list->list[0].type : 0)
                     {
                        case FILE_TYPE_RPL_ENTRY:
                        case FILE_TYPE_PLAYLIST_ENTRY:
                        case FILE_TYPE_PLAIN:
                        case FILE_TYPE_RDB:
                           playlist = true;
                           break;
#if defined(HAVE_RGUI) || defined(HAVE_PIX16) || defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI)
                        case FILE_TYPE_CORE_CATEGORY:
                        case FILE_TYPE_CORE_BACK:
                           playlist = menu_core_grid_selection_visible();
                           break;
#endif
                        default:
                           break;
                     }
                  }

                  /* Past the threshold one way or the other: the
                   * direction of the D-pad, or in a playlist the right
                   * stick's own bind for that way. X maps to LEFT/RIGHT
                   * (6/7), Y to UP/DOWN (4/5). */
                  if (ret <= stick_below || ret >= stick_above)
                  {
                     unsigned neg = (ret <= stick_below) ? 1 : 0;
                     directions |= 1U << (s * 4 + a * 2 + neg);
                     BIT256_SET_PTR(current_bits, playlist
                           ? (unsigned)INPUT_ANALOG_AXIS_BIND(
                                 RETRO_DEVICE_INDEX_ANALOG_RIGHT, a) + neg
                           : (unsigned)(RETRO_DEVICE_ID_JOYPAD_LEFT - 2 * a) + !neg);
                  }
               }
            }
         }
         if (directions & ~guide->legend_sticks[port])
         {
            guide->legend_port = port;
            guide->legend_keyboard = false;
            guide->legend_pointer = false;
         }
         guide->legend_sticks[port] = directions;
      }
#endif /* HAVE_MENU */

      input_keys_pressed(
            port,
            hotkey_port,
#ifdef HAVE_MENU
            menu_is_alive,
#else
            false,
#endif
            settings->uints.input_libretro_device[port],
            block_delay,
            settings->uints.input_hotkey_direct,
            current_bits,
            (const retro_keybind_set *)input_config_binds,
            joypad,
            &joypad_info,
            (port == hotkey_port) ? hotkey_share : 0,
            settings->bools.input_hotkey_device_merge);
   }

#ifdef HAVE_MENU
   if (menu_is_alive)
   {
      struct menu_state *guide = menu_state_get_ptr();
      unsigned source = guide->legend_port;
      unsigned pad_port = source;
      if ((guide_ports || source) && !(guide_ports & (1U << source)))
      {
         pad_port = guide_ports ? (unsigned)compat_ctz(guide_ports) : 0;
         /* A keyboard user need not have a pad. Keep that user's
          * unified binds until another source acts or access changes. */
         if (!guide->legend_keyboard || !settings->bools.menu_unified_controls
               || source >= max_users
               || (!all_users_control_menu && !(menu_users & (1U << source))))
            guide->legend_port = pad_port;
      }
      guide->legend_pad = guide_ports
            ? settings->uints.input_joypad_index[pad_port] : MAX_USERS;
   }
   if (menu_input_active)
   {
      /* Gather keyboard input, if enabled
       * Note: Keyboard input always read from
       * port 0 */
      if (!display_kb && input && input->input_state)
      {
         /* The menu's own keys, and the hotkeys read here regardless
          * of 'enable_hotkey'. Swapped OK/Cancel swaps A and B. */
         static const uint16_t menu_keys[] =
         {
            RETROK_RETURN, RETROK_BACKSPACE, RETROK_DELETE, RETROK_SLASH,
            RETROK_SPACE,  RETROK_RSHIFT,    RETROK_UP,     RETROK_DOWN,
            RETROK_LEFT,   RETROK_RIGHT,     RETROK_PAGEUP, RETROK_PAGEDOWN,
            RETROK_HOME,   RETROK_END
         };
         static const uint8_t menu_key_ids[] =
         {
            RETRO_DEVICE_ID_JOYPAD_A,     RETRO_DEVICE_ID_JOYPAD_B,
            RETRO_DEVICE_ID_JOYPAD_Y,     RETRO_DEVICE_ID_JOYPAD_X,
            RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_SELECT,
            RETRO_DEVICE_ID_JOYPAD_UP,    RETRO_DEVICE_ID_JOYPAD_DOWN,
            RETRO_DEVICE_ID_JOYPAD_LEFT,  RETRO_DEVICE_ID_JOYPAD_RIGHT,
            RETRO_DEVICE_ID_JOYPAD_L,     RETRO_DEVICE_ID_JOYPAD_R,
            RETRO_DEVICE_ID_JOYPAD_L3,    RETRO_DEVICE_ID_JOYPAD_R3
         };
         static const uint8_t menu_hotkey_ids[] =
         {
            RARCH_QUIT_KEY, RARCH_FULLSCREEN_TOGGLE_KEY,
            RARCH_UI_COMPANION_TOGGLE, RARCH_FPS_TOGGLE,
            RARCH_NETPLAY_HOST_TOGGLE
         };
         struct menu_state *menu_st  = menu_state_get_ptr();
         bool swap_ok_cancel_buttons = settings->bools.input_menu_swap_ok_cancel_buttons;
         /* Escape cancels dialogs */
         bool menu_dialog            = menu_st && menu_st->driver_data
               && *MENU_STATE_TEXT(menu_st->driver_data);
         /* Escape is read once, however many of these it is */
         int menu_escape_down        = -1;
         uint16_t keys               = 0;
         unsigned i;

         for (i = 0; i < ARRAY_SIZE(menu_keys); i++)
         {
            unsigned id = menu_key_ids[i];
            if (!input->input_state(
                     input_st->current_data,
                     joypad,
                     &joypad_info,
                     (const retro_keybind_set *)input_config_binds,
                     0,
                     RETRO_DEVICE_KEYBOARD, 0, menu_keys[i]))
               continue;
            if (swap_ok_cancel_buttons)
            {
               if (id == RETRO_DEVICE_ID_JOYPAD_A)
                  id = RETRO_DEVICE_ID_JOYPAD_B;
               else if (id == RETRO_DEVICE_ID_JOYPAD_B)
                  id = RETRO_DEVICE_ID_JOYPAD_A;
            }
            keys |= 1U << id;
            BIT256_SET_PTR(current_bits, id);
         }
         if (keys & ~menu_st->legend_keys)
         {
            menu_st->legend_keyboard = true;
            menu_st->legend_pointer = false;
         }
         menu_st->legend_keys = keys;

         for (i = 0; i < ARRAY_SIZE(menu_hotkey_ids); i++)
         {
            unsigned id  = menu_hotkey_ids[i];
            unsigned key = RETRO_KEYBIND_KEY(&input_config_binds[0][id]);
            bool down;
            if (!key)
               continue;
            if (key == RETROK_ESCAPE)
            {
               if (menu_escape_down < 0)
                  menu_escape_down = input->input_state(
                        input_st->current_data,
                        joypad,
                        &joypad_info,
                        (const retro_keybind_set *)input_config_binds,
                        0,
                        RETRO_DEVICE_KEYBOARD, 0, RETROK_ESCAPE) ? 1 : 0;
               down = menu_escape_down != 0;
               /* an Escape that answers a dialog is no quit press */
               if (menu_dialog && id == RARCH_QUIT_KEY)
                  continue;
            }
            else
               down = input->input_state(
                     input_st->current_data,
                     joypad,
                     &joypad_info,
                     (const retro_keybind_set *)input_config_binds,
                     0,
                     RETRO_DEVICE_KEYBOARD, 0, key) != 0;
            if (down)
               BIT256_SET_PTR(current_bits, id);
         }

         if (menu_dialog)
         {
            if (menu_escape_down < 0)
               menu_escape_down = input->input_state(
                     input_st->current_data,
                     joypad,
                     &joypad_info,
                     (const retro_keybind_set *)input_config_binds,
                     0,
                     RETRO_DEVICE_KEYBOARD, 0, RETROK_ESCAPE) ? 1 : 0;
            if (menu_escape_down)
            {
               BIT256_SET_PTR(current_bits, (swap_ok_cancel_buttons)
                     ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B);
               /* Escape answers the dialog and is the dialog's alone:
                * when it is also the quit key, quit is held back until
                * Escape is let go, past the frame the dialog closes. */
               if (RETRO_KEYBIND_KEY(&input_config_binds[0][RARCH_QUIT_KEY])
                     == RETROK_ESCAPE)
                  input_driver_hold_control(input_st, current_bits,
                        RARCH_QUIT_KEY);
            }
         }
      }
      else if (display_kb && input && input->input_state)
      {
         /* OSK grid navigation from keyboard / TV remote D-pad, plus
          * page switches and Escape to clear/close. Return and LCTRL/RCTRL
          * confirm the highlighted OSK character (same as menu OK);
          * swapped OK/Cancel makes them B. */
         static const uint16_t osk_keys[] =
         {
            RETROK_RETURN, RETROK_LCTRL,  RETROK_RCTRL,  RETROK_UP,
            RETROK_DOWN,   RETROK_LEFT,   RETROK_RIGHT,  RETROK_PAGEUP,
            RETROK_PAGEDOWN, RETROK_ESCAPE
         };
         static const uint8_t osk_key_ids[] =
         {
            RETRO_DEVICE_ID_JOYPAD_A,    RETRO_DEVICE_ID_JOYPAD_A,
            RETRO_DEVICE_ID_JOYPAD_A,    RETRO_DEVICE_ID_JOYPAD_UP,
            RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT,
            RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_L,
            RETRO_DEVICE_ID_JOYPAD_R,    RETRO_DEVICE_ID_JOYPAD_SELECT
         };
         unsigned i;
         bool swap_ok_cancel_buttons = settings->bools.input_menu_swap_ok_cancel_buttons;

         for (i = 0; i < ARRAY_SIZE(osk_keys); i++)
         {
            unsigned id = osk_key_ids[i];

            if (     input_st->osk_textbox_focus
                  && id != RETRO_DEVICE_ID_JOYPAD_L
                  && id != RETRO_DEVICE_ID_JOYPAD_R
                  && id != RETRO_DEVICE_ID_JOYPAD_SELECT)
               continue;

            if (input->input_state(
                     input_st->current_data,
                     joypad,
                     &joypad_info,
                     (const retro_keybind_set *)input_config_binds,
                     0,
                     RETRO_DEVICE_KEYBOARD, 0, osk_keys[i]))
            {
               /* A held clipboard modifier must not enter the highlighted
                * character before the hex editor receives C or V. */
               if ((osk_keys[i] == RETROK_LCTRL || osk_keys[i] == RETROK_RCTRL)
                     && menu_picker_active())
                  continue;
               BIT256_SET_PTR(current_bits,
                     (swap_ok_cancel_buttons && id == RETRO_DEVICE_ID_JOYPAD_A)
                     ? RETRO_DEVICE_ID_JOYPAD_B : id);
            }
         }
      }
   }
   else
#endif /* HAVE_MENU */
   {
#if defined(HAVE_ACCESSIBILITY) && defined(HAVE_TRANSLATE)
      if (settings->bools.ai_service_enable)
      {
         /* the AI service's presses, for this poll only */
         input_st->gamepad_input_override = (unsigned)(uint16_t)
            retro_atomic_exchange_int(&input_st->ai_press_pending, 0);
      }
#endif /* defined(HAVE_ACCESSIBILITY) && defined(HAVE_TRANSLATE) */
   }

   /* The menu's and the quit controller combinations, if either is
    * set: one test a frame when neither is. */
   {
      unsigned quit_combo = settings->uints.input_quit_gamepad_combo;
#ifdef HAVE_MENU
      unsigned menu_combo = settings->uints.input_menu_toggle_gamepad_combo;
#else
      unsigned menu_combo = INPUT_COMBO_NONE;
#endif
      if (menu_combo | quit_combo)
      {
         /* Looked at closer only when one's buttons are all down, or
          * it is one of the two that are a button held for a time:
          * with a combination set and nothing of it held, which is
          * nearly every frame, this is all there is. */
         unsigned held  = current_bits->data[0];
         unsigned mp    = (menu_combo < INPUT_COMBO_LAST)
            ? input_combo_pad[menu_combo] : 0;
         unsigned qp    = (quit_combo < INPUT_COMBO_LAST)
            ? input_combo_pad[quit_combo] : 0;
         bool timed     =    menu_combo == INPUT_COMBO_HOLD_START
                          || menu_combo == INPUT_COMBO_HOLD_SELECT
                          || quit_combo == INPUT_COMBO_HOLD_START
                          || quit_combo == INPUT_COMBO_HOLD_SELECT;
         if (     timed
               || (mp && (held & mp) == mp)
               || (qp && (held & qp) == qp))
            input_combos_frame(input_st, menu_combo, quit_combo,
                  current_bits, input_st->collect_time_us);
      }
   }

   /* What the entries add - hotkeys reached another way, and commands
    * - with the ports gone through; and the commands carried out, last
    * of all, since one may start the drivers again. One test a frame
    * when there are none. */
   if (input_entries.work)
      input_entries_work_frame(input_st, joypad, hotkey_port,
            settings->bools.input_hotkey_device_merge, current_bits,
            input_st->collect_time_us);

   if (settings->uints.input_hotkey_tap_delay)
      input_enabler_tap_frame(input_st, settings->uints.input_hotkey_tap_delay,
            hotkey_port,
#ifdef HAVE_MENU
            menu_is_alive,
#else
            false,
#endif
            current_bits, input_st->collect_time_us);
   else
   {
      /* nothing kept for when it is turned on */
      input_enabler_tap.down = input_enabler_tap.hot = 0;
      input_enabler_tap.read = input_enabler_tap.idle_mask = 0;
      input_st->enabler_tap_idle = false;
      input_core_read_gate_set(input_st);
      BIT256_CLEAR_ALL(input_enabler_tap.solo);
      if (input_enabler_tap.busy)
         input_enabler_tap_idle(input_st);
   }

#ifdef HAVE_MENU
   if (menu_is_alive && !display_kb && menu_setting_is_socd(menu_state_get_ptr()->stick_preview.id))
      input_menu_socd_preview(menu_state_get_ptr(), settings, current_bits,
            input_st->collect_time_us);
#endif
#ifdef HAVE_COMMAND
   input_command_state_collected = true;
#endif
}

#if defined(HAVE_MENU) && defined(HAVE_ACCESSIBILITY)
static const char *accessibility_lut_name(char key)
{
   switch (key)
   {
      case '`':
         return "tilde";
      case '!':
         return "exclamation point";
      case '@':
         return "at sign";
      case '#':
         return "hash sign";
      case '$':
         return "dollar sign";
      case '%':
         return "percent sign";
      case '^':
         return "carrot";
      case '&':
         return "ampersand";
      case '*':
         return "asterisk";
      case '(':
         return "left bracket";
      case ')':
         return "right bracket";
      case '-':
         return "minus";
      case '_':
         return "underscore";
      case '=':
         return "equals";
      case '+':
         return "plus";
      case '[':
         return "left square bracket";
      case '{':
         return "left curl bracket";
      case ']':
         return "right square bracket";
      case '}':
         return "right curl bracket";
      case '\\':
         return "back slash";
      case '|':
         return "pipe";
      case ';':
         return "semicolon";
      case ':':
         return "colon";
      case '\'':
         return "single quote";
      case '\"':
         return "double quote";
      case ',':
         return "comma";
      case '<':
         return "left angle bracket";
      case '.':
         return "period";
      case '>':
         return "right angle bracket";
      case '/':
         return "front slash";
      case '?':
         return "question mark";
      case ' ':
         return "space";
      default:
         break;
   }
   return NULL;
}
#endif

/* Keyboard events from a thread that is not the frontend's.
 *
 * input_keyboard_event() reaches into the menu, the on-screen
 * keyboard, the frontend's own key handling, and calls the core's
 * keyboard callback. All of that belongs to the thread the frontend
 * and the core run on. Most drivers report their keys from the poll,
 * on that thread. Some report them from where the window's messages
 * are handled, and with threaded video that is the video thread: the
 * Windows window procedure (every Windows input driver but raw input,
 * which reads at the poll) and X11's event loop. A key pressed there
 * used to run all of the above on the video thread, the core's
 * callback included, while the core ran its frame on the other.
 *
 * An event that comes on another thread is put in a queue instead, and
 * the next input_driver_poll() - on the frontend's thread - takes the
 * queue in order and does with each what would have been done at once.
 * The window's thread hands its keys over once a frame as it is, so
 * the poll that takes them is the first that could have seen them.
 *
 * One reader, the poll, and any number of writers - in practice the
 * video thread - with no lock between them: see input_key_lane.h, which
 * also says what a full lane does with a press and with a release. */
static void input_keyboard_event_now(bool down, unsigned code,
      uint32_t character, uint16_t mod, unsigned device);

#ifdef HAVE_THREADS
static input_key_lane_t input_key_lane;
static bool input_key_lane_warned;
#else
/* the keys given out down, as the lane keeps them with threads */
#define INPUT_KEY_LANE_WORDS ((RETROK_LAST + 31) / 32)
static uint32_t input_keys_down[INPUT_KEY_LANE_WORDS];
#endif

#ifdef HAVE_THREADS

/* The poll's: the events that came since the last one, then the kept
 * releases whose presses have been given out. */
static void input_key_lane_poll(void)
{
   input_key_lane_take(&input_key_lane, input_keyboard_event_now);

   if (     !input_key_lane_warned
         && retro_atomic_load_relaxed_int(&input_key_lane.dropped))
   {
      input_key_lane_warned = true;
      RARCH_WARN("[Input] More than %d keyboard events came between two"
            " polls: key presses past that were dropped, releases"
            " kept.\n", INPUT_KEY_LANE_SIZE);
   }
}

unsigned input_driver_key_events_dropped(void)
{
   return (unsigned)retro_atomic_load_relaxed_int(&input_key_lane.dropped);
}
#endif

void input_keyboard_event(bool down, unsigned code,
      uint32_t character, uint16_t mod, unsigned device)
{
#ifdef HAVE_THREADS
   if (!task_is_on_main_thread())
   {
      input_key_lane_push(&input_key_lane, down, code, character, mod,
            device);
      return;
   }
   input_key_lane_dispatch(&input_key_lane, down, code, character, mod,
         device, input_keyboard_event_now);
#else
   input_keyboard_event_now(down, code, character, mod, device);
#endif
}

static void input_keyboard_event_now_act(bool down, unsigned code,
      uint32_t character, uint16_t mod, unsigned device);

#ifdef HAVE_OVERLAY
/* Handle repeats synchronously while the frontend owns the line. A
 * queued key could otherwise reach the core after the dialog closes. */
static void input_overlay_repeat_edit(input_driver_state_t *input_st,
      input_overlay_t *ol, const input_overlay_state_t *now,
      const input_overlay_state_t *prev)
{
   unsigned key;
#ifdef HAVE_THREADS
   if (!task_is_on_main_thread())
   {
      ol->edit_repeat_key = 0;
      return;
   }
#endif
   if (   !input_st->keyboard_line.enabled
       || input_st->keyboard_line.fixed
       || input_st->keyboard_press_cb
       || (input_st->flags & INP_FLAG_DEFERRED_WAIT_KEYS)
       || input_osk_native_active())
   {
      ol->edit_repeat_key = 0;
      return;
   }
   key = input_overlay_edit_repeat(ol, now, prev,
         input_st->osk_textbox_focus, cpu_features_get_time_usec());
   if (key)
      input_keyboard_event_now_act(true, key,
            key == RETROK_BACKSPACE ? '\b' : 0,
            ol->keyboard_locks, RETRO_DEVICE_POINTER);
}
#endif

static void input_keyboard_text_take(uint32_t mark);

/* Every key event is acted on here, on the frontend's thread; the keys
 * it last saw go down are kept for the key lane's releases. A text
 * mark is no key: its text goes to the line. */
static void input_keyboard_event_now(bool down, unsigned code,
      uint32_t character, uint16_t mod, unsigned device)
{
   if (INPUT_TEXT_IS_MARK(character))
   {
      input_keyboard_text_take(character);
      return;
   }
#ifdef HAVE_THREADS
   input_key_lane_note(&input_key_lane, down, code, false);
#else
   if (code < RETROK_LAST)
   {
      if (down)
         input_keys_down[code >> 5] |=  (1u << (code & 31));
      else
         input_keys_down[code >> 5] &= ~(1u << (code & 31));
   }
#endif
   input_keyboard_event_now_act(down, code, character, mod, device);
}

/* The text slots: what an IME commits, on its way from the window's
 * thread (input_text_slots.h). */
static input_text_slots_t input_text_slots;

/* @units of UTF-16 into the line at the cursor, in place of the
 * composition shown there: converted to UTF-8 where it goes, room made
 * for it first, the text after the cursor moved once. */
static void input_keyboard_line_text(input_driver_state_t *input_st,
      const uint16_t *text, size_t units)
{
   input_keyboard_line_t *line = &input_st->keyboard_line;
   size_t cut                  = 0;
   size_t n                    = 0;
   char *dst                   = NULL;

#ifdef HAVE_LANGEXTRA
   if (line->size == 0 || line->select_all)
      input_keyboard_composition = 0;
   cut                         = input_keyboard_composition_cut(line);
   input_keyboard_composition  = 0;
#endif

   utf16_conv_utf8(NULL, &n, text, units);
   if (n && (dst = input_keyboard_line_room(line, cut, n)))
   {
      utf16_conv_utf8((uint8_t*)dst, &n, text, units);
      if (!line->rtl)
         line->rtl = input_keyboard_text_rtl(dst, n);
   }
   else if (cut)
      input_keyboard_line_room(line, cut, 0);

   if (line->buffer)
      osk_update_last_codepoint_of_line(
            &input_st->osk_last_codepoint,
            &input_st->osk_last_codepoint_len,
            line->buffer, line->size);
}

/* A text mark, on the frontend's thread: its text goes where a typed
 * character would - the line, if one is open and nothing else has the
 * keys - and its slot is free again either way. */
static void input_keyboard_text_take(uint32_t mark)
{
   input_driver_state_t *input_st = &input_driver_st;
   unsigned slot                  = INPUT_TEXT_MARK_SLOT(mark);
   size_t units                   = INPUT_TEXT_MARK_UNITS(mark);
#ifdef HAVE_MENU
   struct menu_state *menu_st     = menu_state_get_ptr();

   /* as a key would: it wakes the screensaver and is not typed */
   if (menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
   {
      menu_st->flags             &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
      menu_st->input_last_time_us = menu_st->current_time_us;
      if (menu_st->driver_ctx->environ_cb)
         menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
               NULL, menu_st->userdata);
      units = 0;
   }
   else
      menu_st->input_last_time_us = menu_st->current_time_us;
#endif

   if (     units
         && units <= INPUT_TEXT_SLOT_UNITS
         && input_st->keyboard_line.enabled
         && !input_st->keyboard_press_cb
         && !(input_st->flags & INP_FLAG_DEFERRED_WAIT_KEYS))
   {
      if (input_st->keyboard_line.select_all)
         input_st->osk_textbox_focus = true;
      input_keyboard_line_text(input_st, input_text_slots.text[slot],
            units);
   }
   input_text_slots_free(&input_text_slots, slot);
}

uint16_t *input_keyboard_text_claim(unsigned *slot)
{
   return input_text_slots_claim(&input_text_slots, slot);
}

void input_keyboard_text_commit(unsigned slot, size_t units)
{
   uint32_t mark;

   if (!units || units > INPUT_TEXT_SLOT_UNITS)
   {
      input_text_slots_free(&input_text_slots, slot);
      return;
   }
   mark = INPUT_TEXT_MARK_OF(slot, units);

#ifdef HAVE_THREADS
   /* On the frontend's thread, behind nothing: now. As
    * input_key_lane_dispatch(), the keys on their way go first. */
   if (task_is_on_main_thread())
   {
      if (input_key_lane.head != input_key_lane_load(&input_key_lane.tail))
         input_key_lane_take(&input_key_lane, input_keyboard_event_now);
      if (input_key_lane.head == input_key_lane_load(&input_key_lane.tail))
      {
         input_keyboard_text_take(mark);
         return;
      }
   }
   /* Through the key lane, among the keys. A down event: a full lane
    * keeps nothing of it, and the text is dropped with it. */
   if (!input_key_lane_push(&input_key_lane, true, RETROK_UNKNOWN, mark,
            0, RETRO_DEVICE_KEYBOARD))
      input_text_slots_free(&input_text_slots, slot);
#else
   input_keyboard_text_take(mark);
#endif
}

/* The input driver has gone, and with it the releases of the keys it
 * gave out down: the core's keyboard callback and the menu are given
 * them here, after what was still on its way. */
static void input_keys_let_go(void)
{
   unsigned w, b;
#ifdef HAVE_THREADS
   uint32_t *down = input_key_lane.keys_down;
   input_key_lane_poll();
#else
   uint32_t *down = input_keys_down;
#endif
   for (w = 0; w < INPUT_KEY_LANE_WORDS; w++)
      for (b = 0; down[w] && b < 32; b++)
         if (down[w] & (1u << b))
            input_keyboard_event_now(false, w * 32 + b, 0, 0,
                  RETRO_DEVICE_KEYBOARD);
}

/* ===== BEGIN input core key event ===== */
/* A key for the core's keyboard callback, and for run-ahead's second
 * instance, which polls on frames the running core does not and sees
 * the key when it arrives there.
 *
 * While a replay plays, the core is given the recorded keys only:
 * bsv_movie_poll() hands them over with @replayed set, and the input
 * driver's keys are not passed on. A recording keeps what reaches the
 * core here, after the frontend has taken its own, so on playback the
 * keys go straight back to the core without passing that filter
 * again. */
void input_keyboard_event_core(bool down, unsigned code,
      uint32_t character, uint16_t mod, bool replayed)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef HAVE_BSV_MOVIE
   input_driver_state_t *input_st = input_state_get_ptr();
   if (BSV_MOVIE_IS_PLAYBACK_ON())
   {
      if (!replayed)
         return;
   }
   else if (BSV_MOVIE_IS_RECORDING()
         && !BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle)
#ifdef HAVE_REWIND
         && !state_manager_frame_is_reversed()
#endif
         )
      bsv_movie_push_key_event(input_st->bsv_movie_state_handle,
            down, mod, code, character);
#endif
   if (!runloop_st->frontend_key_event)
      return;
   runloop_st->frontend_key_event(down, code, character, mod);
   if (runloop_st->secondary_key_event)
      runloop_st->secondary_key_event(down, code, character, mod);
}
/* ===== END input core key event ===== */

static void input_keyboard_event_now_act(bool down, unsigned code,
      uint32_t character, uint16_t mod, unsigned device)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   retro_keyboard_event_t
      *key_event               = &runloop_st->key_event;
   input_driver_state_t
      *input_st                = &input_driver_st;
#ifdef HAVE_ACCESSIBILITY
   access_state_t *access_st   = access_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   bool accessibility_enable   = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed
                               = settings->uints.accessibility_narrator_speech_speed;
#endif
#ifdef HAVE_MENU
   struct menu_state *menu_st  = menu_state_get_ptr();

   /* If screensaver is active, then it should be
    * disabled if:
    * - Key is down AND
    * - OSK is active, OR:
    * - Key is *not* mapped to RetroPad input (these
    *   inputs are handled in menu_event() - if we
    *   allow mapped RetroPad keys to toggle off
    *   the screensaver, then we end up with a 'duplicate'
    *   input that will trigger unwanted menu action)
    * - For extra amusement, a number of keyboard keys
    *   are hard-coded to RetroPad inputs (while the menu
    *   is running) in such a way that they cannot be
    *   detected via the regular 'keyboard_mapping_bits'
    *   record. We therefore have to check each of these
    *   explicitly...
    * Otherwise, input is ignored whenever screensaver
    * is active */
   if (menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
   {
      if (   (down)
          && (code != RETROK_UNKNOWN)
          && (menu_input_dialog_get_display_kb()
          || !((code == RETROK_SPACE)       /* RETRO_DEVICE_ID_JOYPAD_START */
          ||   (code == RETROK_SLASH)       /* RETRO_DEVICE_ID_JOYPAD_X */
          ||   (code == RETROK_RSHIFT)      /* RETRO_DEVICE_ID_JOYPAD_SELECT */
          ||   (code == RETROK_RIGHT)       /* RETRO_DEVICE_ID_JOYPAD_RIGHT */
          ||   (code == RETROK_LEFT)        /* RETRO_DEVICE_ID_JOYPAD_LEFT */
          ||   (code == RETROK_DOWN)        /* RETRO_DEVICE_ID_JOYPAD_DOWN */
          ||   (code == RETROK_UP)          /* RETRO_DEVICE_ID_JOYPAD_UP */
          ||   (code == RETROK_PAGEUP)      /* RETRO_DEVICE_ID_JOYPAD_L */
          ||   (code == RETROK_PAGEDOWN)    /* RETRO_DEVICE_ID_JOYPAD_R */
          ||   (code == RETROK_BACKSPACE)   /* RETRO_DEVICE_ID_JOYPAD_B */
          ||   (code == RETROK_RETURN)      /* RETRO_DEVICE_ID_JOYPAD_A */
          ||   (code == RETROK_DELETE)      /* RETRO_DEVICE_ID_JOYPAD_Y */
          ||   (BIT512_GET(input_st->keyboard_mapping_bits, code)))))
      {
         menu_st->flags             &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
         menu_st->input_last_time_us = menu_st->current_time_us;
         if (menu_st->driver_ctx->environ_cb)
            menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
                  NULL, menu_st->userdata);
      }
      return;
   }

   if (down)
      menu_st->input_last_time_us = menu_st->current_time_us;

#ifdef HAVE_ACCESSIBILITY
   if (     menu_input_dialog_get_display_kb()
         && down
         && is_accessibility_enabled(accessibility_enable,
            access_st->enabled))
   {
      if (code != 303 && code != 0)
      {
         char say_char[2];
         char c      = (char)character;
         say_char[0] = c;
         say_char[1] = '\0';

         if (character == 127 || character == 8)
            accessibility_speak_priority(accessibility_enable,
                  accessibility_narrator_speech_speed, "backspace", 10);
         else
         {
            const char *lut_name = accessibility_lut_name(c);
            if (lut_name)
               accessibility_speak_priority(
                     accessibility_enable,
                     accessibility_narrator_speech_speed,
                     lut_name, 10);
            else if (character != 0)
               accessibility_speak_priority(
                     accessibility_enable,
                     accessibility_narrator_speech_speed,
                     say_char, 10);
         }
      }
   }
#endif
#endif

   if (input_st->flags & INP_FLAG_DEFERRED_WAIT_KEYS)
   {
      if (down)
         return;
      input_st->keyboard_press_cb    = NULL;
      input_st->keyboard_press_data  = NULL;
      input_st->flags               &= ~INP_FLAG_DEFERRED_WAIT_KEYS;
      /* the key the menu waited for has come and gone */
      input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_BIND);
   }
   else if (input_st->keyboard_press_cb)
   {
      if (!down || code == RETROK_UNKNOWN)
         return;
      if (input_st->keyboard_press_cb(input_st->keyboard_press_data, code))
         return;
      input_st->flags               |= INP_FLAG_DEFERRED_WAIT_KEYS;
   }
   else if (input_st->keyboard_line.enabled)
   {
      input_keyboard_line_t *line = &input_st->keyboard_line;

      if (!down)
         return;

      if (input_keyboard_command_modifier(mod))
      {
         if (code == RETROK_a && !input_osk_native_active())
         {
            line->select_all = line->size != 0;
            input_st->osk_textbox_focus = true;
            return;
         }
         if ((code == RETROK_c || code == RETROK_v) && !input_osk_native_active())
         {
            input_keyboard_line_clipboard(input_st, code == RETROK_v);
            return;
         }
      }

      if (code == RETROK_TAB)
      {
         input_st->osk_textbox_focus = !input_st->osk_textbox_focus;
         return;
      }

      if (line->select_all
            && (code == RETROK_LEFT || code == RETROK_RIGHT
               || (character >= 0x20 && character != 0x7f)))
         input_st->osk_textbox_focus = true;

      if (input_st->osk_textbox_focus)
      {
         switch (code)
         {
            case RETROK_LEFT:
               if (line->select_all)
               {
                  line->select_all = false;
                  line->ptr = 0;
                  return;
               }
               if (line->ptr && line->buffer)
               {
                  line->ptr--;
                  while (line->ptr && IS_UTF8_CONTINUATION(line->buffer[line->ptr]))
                     line->ptr--;

                  if (mod & RETROKMOD_CTRL)
                     while (line->ptr &&
                           (ISSPACE(line->buffer[line->ptr]) || !ISSPACE(line->buffer[line->ptr - 1])))
                        line->ptr--;
               }
               return;
            case RETROK_RIGHT:
               if (line->select_all)
               {
                  line->select_all = false;
                  line->ptr = line->size;
                  return;
               }
               if (line->buffer && line->ptr < line->size)
               {
                  line->ptr++;
                  while (line->ptr < line->size && IS_UTF8_CONTINUATION(line->buffer[line->ptr]))
                     line->ptr++;

                  if (mod & RETROKMOD_CTRL)
                     while (line->ptr < line->size &&
                           (ISSPACE(line->buffer[line->ptr]) || !ISSPACE(line->buffer[line->ptr - 1])))
                        line->ptr++;
               }
               return;
            case RETROK_UP:
               line->select_all = false;
               line->ptr = 0;
               return;
            case RETROK_DOWN:
               line->select_all = false;
               line->ptr = line->size;
               return;
            default:
               break;
         }
      }

      if (!input_keyboard_line_event(input_st, line, character))
         return;

      /* Line is complete, can free it now. */
      input_keyboard_line_free(input_st);

      /* The line has the keyboard no longer. */
      input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_TEXT);
   }
   else
   {
#ifdef HAVE_MENU
#ifdef HAVE_RQR
      if (menu_qr_key(down, code, input_keyboard_command_modifier(mod),
               (mod & RETROKMOD_SHIFT) != 0))
         return;
#endif
#ifdef HAVE_OVERLAY
#ifdef HAVE_GFX_WIDGETS
#ifdef HAVE_HOME_PLACEMENT
      if (menu_grid_placement_key(down, code))
         return;
#endif
      if ((code == RETROK_z || code == RETROK_y) &&
            menu_media_placement_history(down, code, input_keyboard_command_modifier(mod),
               (mod & RETROKMOD_SHIFT) != 0))
         return;
      if (code == RETROK_DELETE && menu_media_placement_delete(down))
         return;
#endif
      if ((code == RETROK_c || code == RETROK_v || code == RETROK_z
               || code == RETROK_y || code == RETROK_t || code == RETROK_r
               || code == RETROK_b)
            && menu_overlay_canvas_key(down, code,
               input_keyboard_command_modifier(mod), (mod & RETROKMOD_SHIFT) != 0))
         return;
#endif
      if (down && (code == RETROK_c || code == RETROK_v)
            && input_keyboard_command_modifier(mod))
      {
         if (!(mod & RETROKMOD_SHIFT) && menu_core_transfer_shortcut(code == RETROK_v))
            return;
         if (code == RETROK_c && !(mod & RETROKMOD_SHIFT) && menu_driver_copy_viewer_image())
            return;
         if (code == RETROK_v && menu_driver_paste_load_content())
            return;
         if (!(mod & RETROKMOD_SHIFT)
               && (menu_picker_clipboard_shortcut(code == RETROK_v)
                  || menu_path_clipboard_shortcut(code == RETROK_v)))
            return;
      }
#endif
      if (code == RETROK_UNKNOWN)
         return;

      /* Check if keyboard events should be blocked when
       * pressing hotkeys and RetroPad binds, but
       * - not with Game Focus
       * - not from keyboard device type mappings
       * - not from overlay keyboard input
       * - with 'enable_hotkey' modifier set and unpressed.
       *
       * Also do not block key up events, because keys will
       * get stuck if Game Focus key is also pressing a key. */
      if (     down
            && !input_st->game_focus_state.enabled
            && BIT512_GET(input_st->keyboard_mapping_bits, code)
            && device != RETRO_DEVICE_POINTER)
      {
         unsigned j;
         settings_t *settings        = config_get_ptr();
         unsigned max_users          = settings->uints.input_max_users;
         bool hotkey_pressed         = (input_st->input_hotkey_block_counter > 0);
         bool block_key_event        = false;

         /* Loop enabled ports for keycode dupes. */
         for (j = 0; j < max_users; j++)
         {
            unsigned k;
            unsigned hotkey_code = RETRO_KEYBIND_KEY(&input_config_binds[0][RARCH_ENABLE_HOTKEY]);

            /* Block hotkey key events based on 'enable_hotkey' modifier,
             * and only when modifier is a keyboard key. */
            if (     j == 0
                  && !block_key_event
                  && !( !hotkey_pressed
                  &&     hotkey_code != RETROK_UNKNOWN
                  &&     hotkey_code != code))
            {
               for (k = RARCH_FIRST_META_KEY; k < RARCH_BIND_LIST_END; k++)
               {
                  if (RETRO_KEYBIND_KEY(&input_config_binds[j][k]) == code)
                  {
                     block_key_event = true;
                     break;
                  }
               }
            }

            /* RetroPad blocking needed only when emulated
             * device type is active. */
            if (     input_config_get_device(j)
                  && !block_key_event)
            {
               for (k = 0; k < RARCH_FIRST_META_KEY; k++)
               {
                  if (RETRO_KEYBIND_KEY(&input_config_binds[j][k]) == code)
                  {
                     block_key_event = true;
                     break;
                  }
               }
            }
         }

         /* No blocking when event comes from emulated keyboard device type */
         if (MAPPER_GET_KEY(&input_st->mapper, code))
            block_key_event = false;

         if (block_key_event)
            return;
      }

      if (*key_event)
      {
         if (*key_event == runloop_st->frontend_key_event)
            input_keyboard_event_core(down, code, character, mod, false);
         else
            (*key_event)(down, code, character, mod);
      }
   }
}
