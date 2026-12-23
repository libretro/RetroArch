/* The Security Warning is the menu's confirm box with named buttons.
 *
 * Links the shipping RetroArch objects with only main() replaced (the
 * load_content_filter pattern), core_signature.c built with the public
 * test key so the trust store is active, and boots the menu on the
 * null drivers, with a config and trust store of its own. Keys go in
 * through menu_driver_iterate(), the path a pad's input takes. Then:
 *  - the box says what the warning says and offers the request's
 *    choices, Cancel first and highlighted, and pushes no screen;
 *  - Left and Right move the highlight and stop at the ends; Up, Down
 *    and Select do nothing; OK presses the highlighted button; Back
 *    and Info are Cancel; the box is down before the callback runs
 *    and the list under it stays;
 *  - a press on a box an older request put up chooses nothing, and the
 *    box shows the newer request from Cancel;
 *  - a request answered elsewhere takes the box down; a stack flush
 *    leaves it up; a driver that shows nothing never gets it;
 *  - an open Cancel/OK confirm is answered first, keeps Cancel and OK
 *    with nothing highlighted, and ignores Left and Right; its OK's
 *    command still runs; one set while the box is up takes over;
 *  - an entry capture or the on-screen keyboard is answered first;
 *  - with narration on, the box is spoken when it comes up or is
 *    replaced, and so is the button the highlight moves to;
 *  - a command interface's buttons and MENU requests and the network
 *    pad neither answer nor move the box, and still drive the menu
 *    with nothing pending;
 *  - a tap on a button presses it and a tap anywhere else is Cancel,
 *    through RGUI drawing the box under a scripted mouse; a click that
 *    wakes the screensaver presses nothing, and so does one pressed
 *    on a box a newer request replaced;
 *  - RGUI centres the box on the screen with its buttons, the warnings'
 *    and a classic confirm's alike (lane_centred);
 *  - RGUI rules off the Security Warning's and the missing firmware
 *    box's heading, in the blank line under it or a row added there,
 *    only while the box fits the screen with it (lane_heading_rule);
 *  - Settings > Core > Check Core Signatures: Off asks even with
 *    confirmations off and Back keeps the checks; On and Start ask
 *    nothing; a read-only store changes nothing; an inactive one hides
 *    the row;
 *  - a load from outside the menu while the box is up is refused and
 *    says to answer first; the request and the paths stay as they were,
 *    and LOAD_CONTENT's core is not probed;
 *  - Manage Cores > a core > Core Trust says why the core loads without
 *    a warning; selecting Trusted by you stops trusting it, and nothing
 *    else changes anything; the row hides with the checks off or the
 *    store inactive;
 *  - Manage Cores > a core > Delete core takes its hash off the trusted
 *    list;
 *  - a store that couldn't be read, or that a newer RetroArch saved:
 *    the box says why trusted cores ask again, Untrust says it lasts
 *    for this session, and Check Core Signatures names the newer one;
 *    with no store at all the box says neither;
 *  - a store whose saves fail: Untrust says it lasts for this session,
 *    and its own failed save adds nothing.
 *
 * Requires a completed non-Qt build:
 *
 *   ./configure --disable-qt && make
 *   samples/menu/core_warning/build.sh
 *   samples/menu/core_warning/core_warning_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include "../../../menu/menu_rows.h"
#include <time/rtime.h>
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#include <libretro.h>

#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../command.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../frontend/frontend.h"
#include "../../../gfx/bitmapfont.h"
#include "../../../gfx/gfx_animation.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/video_driver.h"
#include "../../../input/input_driver.h"
#include "../../../menu/menu_cbs.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_entries.h"
#include "../../../msg_hash.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../core_trust_runtime.h"
#include "../../../core_load_check.h"
#include "../../../paths.h"
#include "../../../tasks/task_content.h"

static unsigned failures = 0;

#define CHECK(cond, what) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what); \
         failures++; \
      } \
   } while (0)

#define NO_ROW ((size_t)-1)

static void pump(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
}

/* The confirm box as the drivers see it */
static menu_dialog_buttons_t box(void)
{
   menu_dialog_buttons_t b;
   menu_dialog_get_buttons(menu_state_get_ptr(), &b);
   return b;
}

/* The Security Warning's box is up */
static bool shown(void)
{
   menu_dialog_buttons_t b = box();
   return b.count && !b.classic;
}

/* The box offers exactly these, left to right */
static bool offers(unsigned n, const enum msg_hash_enums *want)
{
   menu_dialog_buttons_t b = box();
   unsigned i;
   if (b.count != n || b.classic)
      return false;
   for (i = 0; i < n; i++)
      if (b.label[i] != (unsigned)want[i])
         return false;
   return true;
}

/* The pad icon on each of the box's n buttons, left to right */
static bool icons(unsigned n, unsigned i0, unsigned i1, unsigned i2)
{
   menu_dialog_buttons_t b = box();
   unsigned want[3];
   unsigned i;
   want[0] = i0;
   want[1] = i1;
   want[2] = i2;
   if (b.count != n)
      return false;
   for (i = 0; i < n; i++)
      if (b.icon[i] != want[i])
         return false;
   return true;
}

/* The box's text, as the last frame composed it, holds msg */
static bool box_says(enum msg_hash_enums msg)
{
   menu_handle_t *menu = menu_state_get_ptr()->driver_data;
   return menu && strstr(MENU_STATE_TEXT(menu), msg_hash_to_str(msg));
}

/* The menu's own input: what a pad's button press becomes */
static void answer(enum menu_action action)
{
   menu_driver_iterate(menu_state_get_ptr(), disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), action, cpu_features_get_time_usec());
   pump(3);
}

static void push_core_settings(void)
{
   generic_action_ok_displaylist_push("", NULL, "", 0, 0, 0,
         ACTION_OK_DL_CORE_SETTINGS_LIST);
   pump(3);
}

static menu_rows_t *selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

/* The row a choice is on, in the list as it is now */
static size_t row(enum msg_hash_enums label)
{
   menu_rows_t *buf = selection_buf();
   const char *want = msg_hash_to_str(label);
   size_t i;
   for (i = 0; buf && i < buf->size; i++)
      if (buf->list[i].label && string_is_equal(buf->list[i].label, want))
         return i;
   return NO_ROW;
}

static size_t stack_size(void)
{
   menu_list_t *menu_list = menu_state_get_ptr()->entries.list;
   return menu_list ? MENU_LIST_GET(menu_list, 0)->size : 0;
}

/* The entry as menu_driver_iterate() fetches it for an action */
static void act_on(size_t i, enum menu_action action)
{
   char entry_path_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   if (i == NO_ROW)
      return;
   menu_state_get_ptr()->selection_ptr = i;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = entry_path_text;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, i, NULL, false);
   menu_entry_action(&entry, i, action);
}

static void ok_on(size_t i)
{
   act_on(i, MENU_ACTION_OK);
}

struct seen
{
   enum core_warning_choice choice;
   unsigned calls;
   /* The box was still up when the callback ran */
   bool on_top;
};

static struct seen seen_a, seen_b;

static void warn_cb(enum core_warning_choice choice,
      const struct core_check *c, const char *core_path, void *userdata)
{
   struct seen *s = (struct seen*)userdata;
   s->calls++;
   s->choice = choice;
   s->on_top = shown();
}

static void fake_check(struct core_check *c, const char *name,
      uint8_t byte, enum core_check_result result)
{
   memset(c, 0, sizeof(*c));
   strlcpy(c->rec.name, name, sizeof(c->rec.name));
   memset(c->rec.sha256, byte, CORE_SHA256_LEN);
   c->result = result;
}

static const enum msg_hash_enums install_buttons[] = {
   MENU_ENUM_LABEL_VALUE_CORE_WARNING_CANCEL,
   MENU_ENUM_LABEL_VALUE_CORE_WARNING_INSTALL_TRUST
};
static const enum msg_hash_enums load_buttons[] = {
   MENU_ENUM_LABEL_VALUE_CORE_WARNING_CANCEL,
   MENU_ENUM_LABEL_VALUE_CORE_WARNING_LOAD_ONCE,
   MENU_ENUM_LABEL_VALUE_CORE_WARNING_ALWAYS_TRUST
};
static const enum msg_hash_enums cancel_only[] = {
   MENU_ENUM_LABEL_VALUE_CORE_WARNING_CANCEL
};

static void push(struct seen *s, enum core_warning_kind kind,
      uint8_t byte, enum core_check_result result)
{
   struct core_check c;
   memset(s, 0, sizeof(*s));
   fake_check(&c, "a_libretro.so", byte, result);
   CHECK(core_warning_push(&c, kind, "/cores/a_libretro.so", warn_cb, s),
         "fixture: push refused");
}

/* What the box says and offers, and that it is no screen of its own */
static void lane_open(void)
{
   size_t depth;
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   depth = stack_size();

   push(&seen_a, CORE_WARNING_INSTALL, 0x40, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(shown(), "open: the box is not up");
   CHECK(stack_size() == depth, "open: the warning pushed a screen");
   CHECK(offers(2, install_buttons),
         "open: an install doesn't offer Cancel, Install and Trust");
   CHECK(box().highlight == 0, "open: Cancel isn't highlighted");
   CHECK(   box_says(MENU_ENUM_LABEL_VALUE_CORE_WARNING)
         && box_says(MSG_CORE_WARNING_UNSIGNED)
         && box_says(MSG_CORE_WARNING_FULL_ACCESS)
         && box_says(MSG_CORE_WARNING_TURN_OFF),
         "open: the box text lacks a part");
   CHECK(   !box_says(MSG_CORE_WARNING_STORE_UNREADABLE)
         && !box_says(MSG_CORE_WARNING_STORE_NEWER),
         "open: the box blames a store that loaded");
   /* English is about 344 B of the 1024; a translation twice the bytes
    * still fits whole */
   CHECK(strlen(MENU_STATE_TEXT(menu_state_get_ptr()->driver_data)) < 512,
         "open: the box text is near the buffer size");
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1, "fixture: Back didn't answer");

   push(&seen_a, CORE_WARNING_LOAD, 0x41, CORE_CHECK_OLDER);
   pump(3);
   CHECK(offers(3, load_buttons),
         "open: a load doesn't offer Cancel, Load Once, Always Trust");
   CHECK(box_says(MSG_CORE_WARNING_OLDER),
         "open: the box doesn't give the reason");
   answer(MENU_ACTION_CANCEL);

   push(&seen_a, CORE_WARNING_LOAD, 0x42, CORE_CHECK_ERROR);
   pump(3);
   CHECK(offers(1, cancel_only),
         "open: a core that couldn't be read offers more than Cancel");
   CHECK(icons(1, MENU_DIALOG_ICON_CANCEL, 0, 0),
         "open: Cancel alone lacks its icon");
   answer(MENU_ACTION_CANCEL);
   CHECK(!shown() && seen_a.calls == 1, "open: Back left the box up");
}

/* Left/Up and Right/Down stop at the ends, Select does nothing, OK
 * presses the highlighted button with the box down first, and the list
 * under the box stays */
static void lane_keys(void)
{
   size_t depth;
   push_core_settings();
   depth = stack_size();

   push(&seen_a, CORE_WARNING_LOAD, 0x43, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_LEFT);
   CHECK(box().highlight == 0, "keys: Left at Cancel moved");
   /* Cancel always shows its icon, the others OK's, dimmed unless
    * highlighted */
   CHECK(icons(3, MENU_DIALOG_ICON_CANCEL, MENU_DIALOG_ICON_OK_DIM,
         MENU_DIALOG_ICON_OK_DIM),
         "keys: with Cancel highlighted, the others' OK icons aren't dimmed");
   answer(MENU_ACTION_RIGHT);
   CHECK(box().highlight == 1, "keys: Right didn't move to Load Once");
   CHECK(icons(3, MENU_DIALOG_ICON_CANCEL, MENU_DIALOG_ICON_OK,
         MENU_DIALOG_ICON_OK_DIM),
         "keys: OK's full icon isn't on Load Once alone with Cancel's kept");
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_RIGHT);
   CHECK(box().highlight == 2, "keys: Right didn't stop at the last button");
   CHECK(icons(3, MENU_DIALOG_ICON_CANCEL, MENU_DIALOG_ICON_OK_DIM,
         MENU_DIALOG_ICON_OK),
         "keys: OK's full icon didn't follow the highlight to the last button");
   answer(MENU_ACTION_DOWN);
   CHECK(box().highlight == 2, "keys: Down didn't stop at the last button");
   answer(MENU_ACTION_UP);
   CHECK(box().highlight == 1, "keys: Up didn't move back");
   answer(MENU_ACTION_DOWN);
   CHECK(box().highlight == 2, "keys: Down didn't move on");
   answer(MENU_ACTION_SELECT);
   CHECK(box().highlight == 2 && shown() && seen_a.calls == 0,
         "keys: Up, Down or Select pressed a button");
   answer(MENU_ACTION_LEFT);
   CHECK(box().highlight == 1, "keys: Left didn't move back");
   answer(MENU_ACTION_OK);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_LOAD_ONCE,
         "keys: OK didn't press the highlighted button");
   CHECK(!seen_a.on_top, "keys: the callback ran under the box");
   CHECK(!shown(), "keys: the box stayed after OK");
   CHECK(stack_size() == depth, "keys: answering popped the list under the box");

   push(&seen_a, CORE_WARNING_LOAD, 0x44, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_OK);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_ALWAYS_TRUST,
         "keys: OK on the last button didn't press it");

   push(&seen_a, CORE_WARNING_INSTALL, 0x45, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_RIGHT);
   CHECK(box().highlight == 1, "keys: Right went past Install and Trust");
   answer(MENU_ACTION_OK);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_INSTALL_AND_TRUST,
         "keys: OK on Install and Trust didn't press it");
   CHECK(stack_size() == depth, "keys: the list under the box went away");
}

/* Back and Info are Cancel, whatever is highlighted */
static void lane_back(void)
{
   size_t depth = stack_size();
   push(&seen_a, CORE_WARNING_LOAD, 0x46, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "back: Back didn't cancel");
   CHECK(!seen_a.on_top, "back: the callback ran under the box");
   CHECK(!shown(), "back: the box stayed after Back");

   push(&seen_a, CORE_WARNING_LOAD, 0x47, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_INFO);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "back: Info didn't cancel");
   CHECK(stack_size() == depth, "back: Info put a screen up");
}

/* B is pushed while A's box is up; the next frame's input lands on A's
 * box before the box catches up: it chooses nothing, and the box shows
 * B from Cancel */
static void lane_newer(enum menu_action action, const char *name)
{
   char what[160];
   push(&seen_a, CORE_WARNING_INSTALL, 0x48, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   push(&seen_b, CORE_WARNING_LOAD, 0x49, CORE_CHECK_MODIFIED);
   menu_driver_iterate(menu_state_get_ptr(), disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), action, cpu_features_get_time_usec());
   sprintf(what, "%s on the older box: A wasn't cancelled exactly once", name);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL, what);
   sprintf(what, "%s on the older box answered B", name);
   CHECK(seen_b.calls == 0 && core_warning_pending(NULL, NULL), what);
   sprintf(what, "%s on the older box: the box doesn't show B from Cancel",
         name);
   CHECK(offers(3, load_buttons) && box().highlight == 0, what);
   pump(3);
   answer(MENU_ACTION_CANCEL);
   sprintf(what, "%s: Back on B's box didn't answer B", name);
   CHECK(seen_b.calls == 1 && seen_b.choice == CORE_WARNING_CANCEL, what);
}

/* A request answered away from the box takes the box down */
static void lane_gone(void)
{
   push(&seen_a, CORE_WARNING_INSTALL, 0x4a, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(shown(), "gone: the box is not up");
   CHECK(core_warning_choose(CORE_WARNING_CANCEL), "fixture: choose refused");
   pump(3);
   CHECK(!shown() && box().count == 0,
         "gone: the box stayed with nothing pending");

   /* The same with no menu handle at that moment */
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_handle_t *handle;
      push(&seen_a, CORE_WARNING_INSTALL, 0x66, CORE_CHECK_UNSIGNED);
      pump(3);
      CHECK(shown(), "gone: the second box is not up");
      handle              = menu_st->driver_data;
      menu_st->driver_data = NULL;
      core_warning_choose(CORE_WARNING_CANCEL);
      menu_core_warning_iterate(menu_st);
      menu_st->driver_data = handle;
      CHECK(box().count == 0,
            "gone: a box with no menu handle stayed after its request went");
      pump(3);
   }
}

/* A tab switch flushes the menu stack; the box isn't on it */
static void lane_flush(void)
{
   push(&seen_a, CORE_WARNING_INSTALL, 0x4b, CORE_CHECK_UNSIGNED);
   pump(3);
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   CHECK(shown() && seen_a.calls == 0, "flush: the box went with the stack");
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "flush: Back didn't answer");
}

/* A driver that shows nothing (null): no new request, and the box for
 * a pending one neither comes up nor takes the frame */
static void lane_null(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   const menu_ctx_driver_t *real;
   menu_ctx_driver_t null_ctx;
   struct core_check b;
   unsigned i;
   push(&seen_a, CORE_WARNING_LOAD, 0x4c, CORE_CHECK_UNSIGNED);
   memset(&seen_b, 0, sizeof(seen_b));
   fake_check(&b, "b_libretro.so", 0x4d, CORE_CHECK_UNSIGNED);

   real                = menu_st->driver_ctx;
   null_ctx            = *real;
   null_ctx.ident      = "null";
   menu_st->driver_ctx = &null_ctx;
   CHECK(!core_warning_push(&b, CORE_WARNING_LOAD, "/cores/b_libretro.so",
            warn_cb, &seen_b), "null: a push was taken");
   CHECK(seen_a.calls == 0 && seen_b.calls == 0,
         "null: a refused push ran a callback");
   for (i = 0; i < 3; i++)
      CHECK(!menu_core_warning_iterate(menu_st),
            "null: a box that can't come up took the frame");
   CHECK(!shown(), "null: the box came up on a driver that shows nothing");
   menu_st->driver_ctx = real;

   pump(3);
   CHECK(shown(), "null: the box didn't come up with a real driver");
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "null: Back didn't answer");
}

/* Synthetic input: a command interface (its buttons and MENU requests)
 * and the network pad. The pad's poll reads no socket with every user
 * off, so remote_st_ptr holds what the frame sees. */
#ifdef HAVE_COMMAND
static command_t syn_cmd;
static int syn_slot = -1;
static unsigned syn_cmd_press;
static char syn_reply[160];

static void syn_cmd_poll(command_t *cmd)
{
   unsigned i;
   for (i = 0; i < 16; i++)
      if (syn_cmd_press & (1u << i))
         cmd->state[i] = true;
   syn_cmd_press = 0;
}

static void syn_cmd_reply(command_t *cmd, const char *data, size_t len)
{
   (void)cmd;
   if (len >= sizeof(syn_reply))
      len = sizeof(syn_reply) - 1;
   memcpy(syn_reply, data, len);
   syn_reply[len] = '\0';
}
#endif

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
static char syn_remote;
static bool syn_remote_users[MAX_USERS];
#endif

static void synthetic_install(void)
{
   input_driver_state_t *input_st = input_state_get_ptr();
#ifdef HAVE_COMMAND
   int j;
   memset(&syn_cmd, 0, sizeof(syn_cmd));
   syn_cmd.poll    = syn_cmd_poll;
   syn_cmd.replier = syn_cmd_reply;
   for (j = 0; j < MAX_CMD_DRIVERS && syn_slot < 0; j++)
      if (!input_st->command[j])
         syn_slot = j;
   CHECK(syn_slot >= 0, "fixture: no free command slot");
   if (syn_slot >= 0)
      input_st->command[syn_slot] = &syn_cmd;
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   {
      settings_t *settings = config_get_ptr();
      unsigned i;
      for (i = 0; i < MAX_USERS; i++)
      {
         syn_remote_users[i] = settings->bools.network_remote_enable_user[i];
         settings->bools.network_remote_enable_user[i] = false;
      }
      CHECK(!input_st->remote, "fixture: a network pad is open");
      input_st->remote = (input_remote_t*)&syn_remote;
   }
#endif
   (void)input_st;
}

static void synthetic_remove(void)
{
   input_driver_state_t *input_st = input_state_get_ptr();
#ifdef HAVE_COMMAND
   if (syn_slot >= 0)
      input_st->command[syn_slot] = NULL;
   syn_slot = -1;
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   {
      settings_t *settings = config_get_ptr();
      unsigned i;
      input_st->remote = NULL;
      for (i = 0; i < MAX_USERS; i++)
         settings->bools.network_remote_enable_user[i] = syn_remote_users[i];
   }
#endif
   (void)input_st;
}

/* A frame with buttons down on the command interface, then frames
 * with them up */
static void press_cmd(unsigned buttons)
{
#ifdef HAVE_COMMAND
   syn_cmd_press = buttons;
#endif
   pump(1);
   pump(3);
}

static void press_remote(unsigned buttons)
{
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   input_driver_state_t *input_st = input_state_get_ptr();
   input_st->remote_st_ptr.buttons[0] = buttons;
   pump(1);
   input_st->remote_st_ptr.buttons[0] = 0;
#endif
   pump(3);
}

/* A MENU request; true when it was refused */
static bool menu_request(const char *arg)
{
#ifdef HAVE_COMMAND
   syn_reply[0] = '\0';
   command_menu(&syn_cmd, arg);
   pump(4);
   return string_starts_with(syn_reply, "MENU ERROR");
#else
   return true;
#endif
}

#define BUTTON(id) (1u << (id))

static void lane_synthetic(void)
{
   static const unsigned dir[2] = {
      RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_LEFT
   };
   struct menu_state *menu_st = menu_state_get_ptr();
   char what[160];
   unsigned i;
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   push(&seen_a, CORE_WARNING_LOAD, 0x4f, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(shown(), "synthetic: the box is not up");
   answer(MENU_ACTION_RIGHT);
   CHECK(box().highlight == 1, "fixture: the user's Right didn't move");
   press_cmd(BUTTON(RETRO_DEVICE_ID_JOYPAD_A));
   CHECK(seen_a.calls == 0, "synthetic: a command's A answered the warning");
   press_remote(BUTTON(RETRO_DEVICE_ID_JOYPAD_A));
   CHECK(seen_a.calls == 0,
         "synthetic: the network pad's A answered the warning");
   CHECK(menu_request("a"), "synthetic: a MENU request wasn't refused");
   CHECK(seen_a.calls == 0, "synthetic: a MENU request answered the warning");
   /* Right and Left from each source; the user's keys put the highlight
    * back, so one leak fails one line */
   for (i = 0; i < 4; i++)
   {
      if (i < 2)
         press_cmd(BUTTON(dir[i]));
      else
         press_remote(BUTTON(dir[i - 2]));
      sprintf(what, "synthetic: %s's %s moved the highlight",
            i < 2 ? "a command" : "the network pad",
            (i & 1) ? "Left" : "Right");
      CHECK(box().highlight == 1, what);
      if (box().highlight > 1)
         answer(MENU_ACTION_LEFT);
      else if (box().highlight < 1)
         answer(MENU_ACTION_RIGHT);
   }
   CHECK(menu_request("right"), "synthetic: MENU right wasn't refused");
   CHECK(box().highlight == 1, "synthetic: MENU right moved the highlight");
   CHECK(shown() && seen_a.calls == 0, "synthetic: the box went away");
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "synthetic: the user's Back didn't answer");

   /* Nothing pending: the same input drives the menu */
   CHECK(!shown(), "synthetic: the box stayed after Back");
   menu_st->selection_ptr = 0;
   press_cmd(BUTTON(RETRO_DEVICE_ID_JOYPAD_DOWN));
#ifdef HAVE_COMMAND
   CHECK(menu_st->selection_ptr == 1, "synthetic: a command's Down did nothing");
   CHECK(!menu_request("down"), "synthetic: MENU down was refused");
   CHECK(menu_st->selection_ptr == 2, "synthetic: MENU down did nothing");
#endif
   menu_st->selection_ptr = 0;
   press_remote(BUTTON(RETRO_DEVICE_ID_JOYPAD_DOWN));
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   CHECK(menu_st->selection_ptr == 1,
         "synthetic: the network pad's Down did nothing");
#endif
}

/* The row is an On/Off switch showing value; false with no row */
static bool setting_shows(enum msg_hash_enums value)
{
   char entry_value_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   size_t i = row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK);
   if (i == NO_ROW)
      return false;
   MENU_ENTRY_INITIALIZE(entry);
   entry.value_buffer = entry_value_text;
   entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, i, NULL, true);
   return   entry.setting_type == ST_BOOL
         && string_is_equal(entry.value, msg_hash_to_str(value));
}

/* A scripted mouse and a video driver that has RGUI draw, as
 * samples/menu/mouse_click has them: RGUI reads the pointer as it draws
 * the box, which is where a button learns it is under it */
struct mouse
{
   int16_t x, y;
   bool    left;
};

static struct mouse held;
static struct mouse latched;
/* and port 0's pad, one bit per RetroPad button */
static uint16_t pad_held;
static uint16_t pad_latched;
static input_driver_t scripted;
static input_driver_t *real_input;
static video_driver_t scripted_video;
static video_driver_t *real_video;
static bool (*null_frame)(void *, const void *, unsigned, uint64_t,
      unsigned, const char *, video_frame_info_t *);

static void scripted_poll(void *data)
{
   (void)data;
   latched     = held;
   pad_latched = pad_held;
}

static int16_t scripted_input_state(
      void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   (void)data; (void)joypad; (void)joypad_info; (void)binds; (void)idx;
   if (port != 0)
      return 0;
   if (device == RARCH_DEVICE_MOUSE_SCREEN)
   {
      if (id == RETRO_DEVICE_ID_MOUSE_X)
         return latched.x;
      if (id == RETRO_DEVICE_ID_MOUSE_Y)
         return latched.y;
   }
   else if (device == RETRO_DEVICE_MOUSE && id == RETRO_DEVICE_ID_MOUSE_LEFT)
      return latched.left;
   else if (device == RETRO_DEVICE_JOYPAD)
   {
      if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
         return (int16_t)pad_latched;
      return id < 16 && (pad_latched & (1u << id));
   }
   return 0;
}

static void scripted_viewport_info(void *data, struct video_viewport *vp)
{
   (void)data;
   memset(vp, 0, sizeof(*vp));
   vp->dims = disp_get_ptr()->framebuf_dims;
}

static bool scripted_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   if (video_info)
      menu_driver_frame(
            (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0,
            video_info);
   return null_frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

static void scripted_install(void)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   memset(&held, 0, sizeof(held));
   pad_held                       = 0;
   real_input                     = input_st->current_driver;
   scripted                       = *real_input;
   scripted.poll                  = scripted_poll;
   scripted.input_state           = scripted_input_state;
   scripted.keys_down             = NULL;
   input_st->current_driver       = &scripted;
   real_video                     = video_st->current_video;
   scripted_video                 = *real_video;
   null_frame                     = scripted_video.frame;
   scripted_video.frame           = scripted_frame;
   scripted_video.viewport_info   = scripted_viewport_info;
   video_st->current_video        = &scripted_video;
}

static void scripted_remove(void)
{
   input_state_get_ptr()->current_driver = real_input;
   video_state_get_ptr()->current_video  = real_video;
}

/* Moves the mouse until the box reports button idx under it */
static bool point_at_button(int idx)
{
   unsigned w = VIDEO_SCALE_W(disp_get_ptr()->framebuf_dims);
   unsigned h = VIDEO_SCALE_H(disp_get_ptr()->framebuf_dims);
   unsigned x, y;
   for (y = h / 3; y < h; y += 2)
      for (x = 1; x < w; x += 3)
      {
         held.x = (int16_t)x;
         held.y = (int16_t)y;
         pump(2);
         if (box().hover == idx)
            return true;
      }
   return false;
}

/* A left click where the mouse is, as short as a tap */
static void click(void)
{
   unsigned i;
   held.left = true;
   for (i = 0; i < 3; i++)
   {
      pump(1);
      retro_sleep(17);
   }
   held.left = false;
   for (i = 0; i < 10; i++)
   {
      pump(1);
      retro_sleep(17);
   }
}

/* RGUI's frame as it hands it to the video driver */
static video_poke_interface_t shot_poke;
static const video_poke_interface_t *real_poke;
static uint16_t *shot_px;
static size_t shot_cap;
static unsigned shot_w, shot_h;
static unsigned under_w, under_h;
static bool shot_timedate;
static bool shot_filler;

static void shot_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims, float alpha)
{
   size_t n = (size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims);
   (void)data;
   (void)alpha;
   if (rgb32 || !frame || !n)
      return;
   if (n > shot_cap)
   {
      free(shot_px);
      shot_px  = (uint16_t*)malloc(n * sizeof(uint16_t));
      shot_cap = shot_px ? n : 0;
      if (!shot_px)
         return;
   }
   memcpy(shot_px, frame, n * sizeof(uint16_t));
   shot_w = VIDEO_SCALE_W(dims);
   shot_h = VIDEO_SCALE_H(dims);
}

/* A fresh frame, copied: the one a box will come up over */
static uint16_t *shot_under(void)
{
   uint16_t *under;
   disp_get_ptr()->flags |= GFX_DISP_FLAG_FB_DIRTY;
   pump(3);
   if (!(under = (uint16_t*)malloc((size_t)shot_w * shot_h
         * sizeof(uint16_t))))
      return NULL;
   memcpy(under, shot_px, (size_t)shot_w * shot_h * sizeof(uint16_t));
   under_w = shot_w;
   under_h = shot_h;
   return under;
}

/* The box: the rows and columns that differ from the frame under it */
struct shot_box
{
   int top, bottom, left, right;
};

static bool box_find(const uint16_t *under, struct shot_box *b)
{
   unsigned x, y;
   b->top    = -1;
   b->bottom = -1;
   b->left   = -1;
   b->right  = -1;
   if (shot_w != under_w || shot_h != under_h)
      return false;
   for (y = 0; y < shot_h; y++)
      for (x = 0; x < shot_w; x++)
         if (shot_px[y * shot_w + x] != under[y * shot_w + x])
         {
            if (b->top < 0)
               b->top  = (int)y;
            b->bottom  = (int)y;
            if (b->left < 0 || (int)x < b->left)
               b->left = (int)x;
            if ((int)x > b->right)
               b->right = (int)x;
         }
   return b->top >= 0;
}

/* The rows a box covers are centred on the screen, within a row */
static void box_centred(const uint16_t *under, const char *name)
{
   struct shot_box b;
   char what[160];
   CHECK(shot_w == under_w && shot_h == under_h,
         "centred: the frame changed size under the box");
   if (shot_w != under_w || shot_h != under_h)
      return;
   box_find(under, &b);
   sprintf(what, "centred: the %s box %d..%d isn't centred on %u rows",
         name, b.top, b.bottom, shot_h);
   CHECK(b.top >= 0 && b.bottom < (int)shot_h
         && abs(b.top + b.bottom - ((int)shot_h - 1)) <= 2, what);
   fprintf(stderr, "[info] %s box rows %d..%d of %u\n", name, b.top,
         b.bottom, shot_h);
}

/* A warning comes up over a fresh frame; that frame, or NULL */
static uint16_t *warning_up(enum core_warning_kind kind,
      enum core_check_result result)
{
   uint16_t *under = shot_under();
   if (!under)
      return NULL;
   push(&seen_a, kind, 0x7a, result);
   pump(3);
   CHECK(shown(), "fixture: the warning didn't come up");
   return under;
}

static void centred(enum core_warning_kind kind,
      enum core_check_result result, const char *name)
{
   uint16_t *under = warning_up(kind, result);
   if (!under)
      return;
   box_centred(under, name);
   answer(MENU_ACTION_CANCEL);
   pump(3);
   free(under);
}

/* Check Core Signatures: Off's Cancel/OK confirm comes up over a fresh
 * frame; that frame, or NULL */
static uint16_t *turnoff_up(void)
{
   uint16_t *under;
   size_t i;
   if (!core_trust_runtime_checks_on())
      core_trust_runtime_set_checks(true);
   push_core_settings();
   i = row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK);
   CHECK(i != NO_ROW, "fixture: no Check Core Signatures row");
   if (i == NO_ROW)
      return NULL;
   /* Selected first, so only the box differs between the frames */
   menu_state_get_ptr()->selection_ptr = i;
   if (!(under = shot_under()))
      return NULL;
   ok_on(i);
   pump(3);
   CHECK(box().classic && box().count == 2,
         "fixture: the turn-off confirm didn't come up");
   return under;
}

/* RGUI's frames go to the shot, with no clock so only a box differs
 * between two frames, and no border filler, whose rows a box's border
 * can match; false if RGUI hands over none */
static bool shot_begin(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   shot_timedate                  = settings->bools.menu_timedate_enable;
   shot_filler                    = settings->bools.menu_rgui_border_filler_enable;
   configuration_set_bool(settings, settings->bools.menu_timedate_enable,
         false);
   configuration_set_bool(settings,
         settings->bools.menu_rgui_border_filler_enable, false);
   scripted_install();
   real_poke                     = video_st->poke;
   memset(&shot_poke, 0, sizeof(shot_poke));
   if (real_poke)
      shot_poke                  = *real_poke;
   shot_poke.set_texture_frame   = shot_set_texture_frame;
   video_st->poke                = &shot_poke;
   disp_get_ptr()->flags        |= GFX_DISP_FLAG_FB_DIRTY;
   pump(3);
   return shot_px && shot_w && shot_h;
}

static void shot_end(void)
{
   settings_t *settings        = config_get_ptr();
   video_state_get_ptr()->poke = real_poke;
   scripted_remove();
   free(shot_px);
   shot_px  = NULL;
   shot_cap = 0;
   configuration_set_bool(settings, settings->bools.menu_timedate_enable,
         shot_timedate);
   configuration_set_bool(settings,
         settings->bools.menu_rgui_border_filler_enable, shot_filler);
}

/* RGUI centres the box with its buttons, not its text alone */
static void lane_centred(void)
{
   uint16_t *under;
   bool shot = shot_begin();
   CHECK(shot, "centred: RGUI handed over no frame");
   if (shot)
   {
      centred(CORE_WARNING_INSTALL, CORE_CHECK_UNSIGNED, "install");
      centred(CORE_WARNING_LOAD, CORE_CHECK_OLDER, "load");

      /* A classic Cancel/OK confirm: Check Core Signatures Off */
      if ((under = turnoff_up()))
      {
         box_centred(under, "classic confirm");
         answer(MENU_ACTION_CANCEL);
         free(under);
      }
      CHECK(core_trust_runtime_checks_on(),
            "centred: Back turned the checks off");
   }
   shot_end();
}

/* The box's background: what its padding under the top border holds */
static unsigned box_bg(const uint16_t *frame, const struct shot_box *b,
      uint16_t *bg)
{
   unsigned n = 0;
   int x, y;
   for (y = b->top + 4; y < b->top + 8; y++)
      for (x = b->left + 3; x <= b->right - 3; x++)
      {
         uint16_t px = frame[y * shot_w + x];
         unsigned k;
         for (k = 0; k < n && bg[k] != px; k++);
         if (k == n && n < 4)
            bg[n++] = px;
      }
   return n;
}

/* Ink (anything but the background) in row y between the box's
 * borders: how many pixels, and the first and last of them */
static int row_ink(const uint16_t *frame, const struct shot_box *b,
      const uint16_t *bg, unsigned bg_n, int y, int *first, int *last)
{
   int n = 0;
   int x;
   *first = -1;
   *last  = -1;
   for (x = b->left + 3; x <= b->right - 3; x++)
   {
      uint16_t px = frame[y * shot_w + x];
      unsigned k;
      for (k = 0; k < bg_n && bg[k] != px; k++);
      if (k < bg_n)
         continue;
      if (*first < 0)
         *first = x;
      *last = x;
      n++;
   }
   return n;
}

/* Row y holds one unbroken run of ink from the box's left border + 8
 * to its right border - 8, within 2 px */
static bool rule_at(const uint16_t *frame, const struct shot_box *b,
      const uint16_t *bg, unsigned bg_n, int y)
{
   int first, last;
   int n = row_ink(frame, b, bg, bg_n, y, &first, &last);
   return n && n == last - first + 1
         && abs(first - (b->left  + 8)) <= 2
         && abs(last  - (b->right - 8)) <= 2;
}

/* The first of two rows in a row inside the box's borders that each
 * hold a rule; -1 for none. No text row or 1 px path underline does. */
static int rule_row(const uint16_t *frame, const struct shot_box *b)
{
   uint16_t bg[4];
   unsigned bg_n = box_bg(frame, b, bg);
   int y;
   for (y = b->top + 2; y + 1 <= b->bottom - 2; y++)
      if (     rule_at(frame, b, bg, bg_n, y)
            && rule_at(frame, b, bg, bg_n, y + 1))
         return y;
   return -1;
}

/* The box up over under has a rule right under its heading's lines,
 * clear of the text above and below it; none when lines is 0 */
static void heading_rule(const uint16_t *under, const char *name,
      unsigned lines)
{
   struct shot_box b;
   uint16_t bg[4];
   unsigned bg_n;
   unsigned bands = 0;
   bool inked     = false;
   int r, y, first, last;
   char what[200];
   if (!box_find(under, &b))
   {
      sprintf(what, "heading: no %s box", name);
      CHECK(false, what);
      return;
   }
   r = rule_row(shot_px, &b);
   fprintf(stderr, "[info] %s box rows %d..%d, rule at row %d\n", name,
         b.top, b.bottom, r);
   if (!lines)
   {
      sprintf(what, "heading: the %s box has a rule at row %d", name, r);
      CHECK(r < 0, what);
      return;
   }
   sprintf(what, "heading: the %s box has no rule", name);
   CHECK(r >= 0, what);
   if (r < 0)
      return;
   bg_n = box_bg(shot_px, &b, bg);
   for (y = b.top + 2; y < r; y++)
   {
      bool ink = row_ink(shot_px, &b, bg, bg_n, y, &first, &last) > 0;
      if (ink && !inked)
         bands++;
      inked = ink;
   }
   sprintf(what, "heading: the %s box's rule is under %u line(s), want %u",
         name, bands, lines);
   CHECK(bands == lines, what);
   for (y = r + 3; y <= b.bottom - 2
         && !row_ink(shot_px, &b, bg, bg_n, y, &first, &last); y++);
   sprintf(what, "heading: the %s box's rule at row %d touches the text or "
         "has none under it", name, r);
   CHECK(   !row_ink(shot_px, &b, bg, bg_n, r - 1, &first, &last)
         && !row_ink(shot_px, &b, bg, bg_n, r + 2, &first, &last)
         && y <= b.bottom - 2, what);
}

/* A Cancel/OK confirm, msg, shows text over a fresh frame; that frame,
 * or NULL */
static uint16_t *text_box_up(unsigned msg, unsigned cmd, const char *text)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   uint16_t *under            = shot_under();
   if (!under)
      return NULL;
   menu_dialog_confirm_set(menu_st, msg, cmd);
   menu_st->dialog_st.confirm_text = text;
   pump(1);
   CHECK(box().classic && box().count == 2,
         "fixture: the confirm didn't come up");
   return under;
}

static void text_box_down(uint16_t *under)
{
   menu_dialog_confirm_clear(menu_state_get_ptr());
   pump(3);
   free(under);
}

/* The Security Warning and the missing firmware box have a rule under
 * their heading, in the blank line under it or a row added there, only
 * while the box fits the screen with it; other boxes have none */
static void lane_heading_rule(void)
{
   static char text[640];
   static const char *body = "\n\n1. tos.img\n"
         "[This firmware must be supplied manually.]\n"
         "tos.img (TOS 1.02 US aka Mega TOS)";
   struct shot_box plain = { -1, -1, -1, -1 };
   struct shot_box ruled;
   uint16_t *under;
   size_t n = 0;
   bool shot = shot_begin();
   CHECK(shot, "heading: RGUI handed over no frame");
   if (shot)
   {
      /* A row added under the heading */
      if ((under = warning_up(CORE_WARNING_INSTALL, CORE_CHECK_UNSIGNED)))
      {
         heading_rule(under, "install", 1);
         box_centred(under, "install with its rule");
         answer(MENU_ACTION_CANCEL);
         pump(3);
         free(under);
      }
      /* It fills the screen already: no room for the row, no rule */
      if ((under = warning_up(CORE_WARNING_LOAD, CORE_CHECK_OLDER)))
      {
         heading_rule(under, "load", 0);
         answer(MENU_ACTION_CANCEL);
         pump(3);
         free(under);
      }
      if ((under = turnoff_up()))
      {
         heading_rule(under, "classic confirm", 0);
         answer(MENU_ACTION_CANCEL);
         free(under);
      }

      /* In the blank line under the heading: no taller than the same
       * text in a box without one */
      strlcpy(text, "Required firmware is missing:", sizeof(text));
      strlcat(text, body, sizeof(text));
      if ((under = text_box_up(MSG_CORE_SIGNATURE_CHECK_OFF_CONFIRM,
            CMD_EVENT_CORE_SIGNATURE_CHECK_OFF, text)))
      {
         heading_rule(under, "unheaded firmware text", 0);
         box_find(under, &plain);
         text_box_down(under);
      }
      if ((under = text_box_up(MSG_CORE_FIRMWARE_MISSING,
            CMD_EVENT_CORE_FIRMWARE_DOWNLOAD, text)))
      {
         heading_rule(under, "firmware", 1);
         if (box_find(under, &ruled) && plain.top >= 0)
            CHECK(ruled.top == plain.top && ruled.bottom == plain.bottom,
                  "heading: the firmware box grew for its rule");
         text_box_down(under);
      }

      /* A heading half as long again as one of RGUI's lines (the frame
       * less 16 px a side): the rule under both its lines */
      text[0] = '\0';
      do
         n = strlcat(text, "Missing firmware ", sizeof(text));
      while (     n < (shot_w - 32) / FONT_WIDTH_STRIDE * 3 / 2
            && n < sizeof(text) / 2);
      text[n - 1] = ':';
      strlcat(text, body, sizeof(text));
      if ((under = text_box_up(MSG_CORE_FIRMWARE_MISSING,
            CMD_EVENT_CORE_FIRMWARE_DOWNLOAD, text)))
      {
         heading_rule(under, "wrapped heading", 2);
         text_box_down(under);
      }
   }
   shot_end();
}

/* A tap on a button presses it, anywhere else is Cancel whatever is
 * highlighted; a classic confirm's OK still confirms */
static void lane_pointer(void)
{
   static const int pick[3] = { 1, 2, 0 };
   static const enum core_warning_choice want[3] = {
      CORE_WARNING_LOAD_ONCE, CORE_WARNING_ALWAYS_TRUST, CORE_WARNING_CANCEL
   };
   settings_t *settings = config_get_ptr();
   char what[160];
   size_t depth;
   unsigned i;

   configuration_set_bool(settings, settings->bools.menu_mouse_enable, true);
   scripted_install();
   /* The mouse is the menu's pointer once it moves */
   held.x = 1;
   held.y = 1;
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_MOUSE,
         "fixture: the menu has no mouse");

   for (i = 0; i < 3; i++)
   {
      push(&seen_a, CORE_WARNING_LOAD, (uint8_t)(0x50 + i),
            CORE_CHECK_UNSIGNED);
      pump(3);
      sprintf(what, "pointer: no point is over button %d", pick[i]);
      CHECK(point_at_button(pick[i]), what);
      click();
      sprintf(what, "pointer: a tap on button %d didn't press it", pick[i]);
      CHECK(seen_a.calls == 1 && seen_a.choice == want[i], what);
      CHECK(!shown(), "pointer: the box stayed after a tap");
   }

   push(&seen_a, CORE_WARNING_LOAD, 0x53, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_RIGHT);
   held.x = 2;
   held.y = 2;
   pump(2);
   CHECK(box().hover == -1, "fixture: a button is under the corner");
   click();
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "pointer: a tap off the buttons didn't cancel");

   /* A click that wakes the screensaver over the box is no tap, and
    * its release is no OK on the highlighted button */
   push(&seen_a, CORE_WARNING_LOAD, 0x55, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_RIGHT);
   answer(MENU_ACTION_RIGHT);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_SCREENSAVER_ACTIVE;
   click();
   CHECK(shown() && seen_a.calls == 0,
         "pointer: a click that woke the screensaver pressed a button");
   answer(MENU_ACTION_CANCEL);

   /* A tap on the box takes nothing off the stack, not even an info
    * box under it (a classic confirm's tap pops its info screen) */
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   depth = stack_size();
   act_on(0, MENU_ACTION_INFO);
   pump(3);
   CHECK(stack_size() == depth + 1, "fixture: Info opened no info box");
   push(&seen_a, CORE_WARNING_INSTALL, 0x54, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(point_at_button(0), "pointer: no point is over Cancel");
   click();
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "pointer: a tap on Cancel didn't cancel");
   CHECK(stack_size() == depth + 1,
         "pointer: a tap on the box popped the screen under it");
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);

   if (!core_trust_runtime_checks_on())
      core_trust_runtime_set_checks(true);
   push_core_settings();
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   CHECK(point_at_button(1), "pointer: no point is over the confirm's OK");
   click();
   CHECK(!core_trust_runtime_checks_on(),
         "pointer: a tap on the confirm's OK didn't confirm");
   core_trust_runtime_set_checks(true);

   scripted_remove();
   configuration_set_bool(settings, settings->bools.menu_mouse_enable, false);
   held.x = 0;
   held.y = 0;
}

/* Frames through the loop, about 60 a second */
static void frames(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      pump(1);
      retro_sleep(17);
   }
}

/* A pad button held from before the box opens does nothing to it until
 * let go: a direction's repeat leaves the highlight on Cancel and OK
 * presses nothing. A press made with the box up moves at once. */
static void lane_held(void)
{
   static const unsigned dir[2] = {
      RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_RIGHT
   };
   char what[160];
   unsigned i;

   scripted_install();
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   for (i = 0; i < 2; i++)
   {
      const char *name = i ? "Right" : "Down";
      pad_held = (uint16_t)BUTTON(dir[i]);
      frames(20);
      push(&seen_a, CORE_WARNING_LOAD, (uint8_t)(0x60 + i),
            CORE_CHECK_UNSIGNED);
      /* well past Menu Scroll Delay */
      frames(40);
      sprintf(what, "held: a %s held from before the box moved the highlight",
            name);
      CHECK(shown() && box().highlight == 0, what);
      pad_held = 0;
      frames(3);
      /* back to Cancel, if the hold moved it */
      answer(MENU_ACTION_LEFT);
      answer(MENU_ACTION_LEFT);
      pad_held = (uint16_t)BUTTON(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      pump(2);
      sprintf(what, "held: after a %s let go, a fresh Right didn't move at once",
            name);
      CHECK(box().highlight == 1, what);
      pad_held = 0;
      frames(3);
      CHECK(shown() && seen_a.calls == 0, "held: a key pressed a button");
      answer(MENU_ACTION_CANCEL);
   }

   /* OK on the Main Menu's first row, as on a core that is then
    * checked; the box comes up before it is let go */
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   menu_state_get_ptr()->selection_ptr = 0;
   pad_held = (uint16_t)BUTTON(RETRO_DEVICE_ID_JOYPAD_A);
   frames(3);
   push(&seen_a, CORE_WARNING_LOAD, 0x62, CORE_CHECK_UNSIGNED);
   frames(10);
   pad_held = 0;
   frames(10);
   CHECK(shown() && seen_a.calls == 0,
         "held: an OK held from before the box pressed a button");
   answer(MENU_ACTION_CANCEL);
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   scripted_remove();
}

/* A press on A's Install and Trust, held while B replaces A, chooses
 * nothing on release, in B's first frame or later; B stays up from
 * Cancel. A hover measured on A and written once B is up (the video
 * thread's, with threaded video) is dropped. */
static void lane_replaced(void)
{
   static const unsigned hold[2] = { 1, 3 };
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   char what[160];
   unsigned i;

   configuration_set_bool(settings, settings->bools.menu_mouse_enable, true);
   scripted_install();
   held.x = 1;
   held.y = 1;
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);

   for (i = 0; i < 2; i++)
   {
      push(&seen_a, CORE_WARNING_INSTALL, (uint8_t)(0x70 + i),
            CORE_CHECK_UNSIGNED);
      pump(3);
      CHECK(point_at_button(1),
            "replaced: no point is over Install and Trust");
      held.left = true;
      pump(1);
      push(&seen_b, CORE_WARNING_INSTALL, (uint8_t)(0x72 + i),
            CORE_CHECK_UNSIGNED);
      pump(hold[i]);
      held.left = false;
      pump(3);
      sprintf(what, "replaced: A wasn't cancelled exactly once (held %u)",
            hold[i]);
      CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL, what);
      sprintf(what, "replaced: a press on A answered B (held %u)", hold[i]);
      CHECK(seen_b.calls == 0 && shown() && box().highlight == 0, what);
      answer(MENU_ACTION_CANCEL);
      CHECK(seen_b.calls == 1 && seen_b.choice == CORE_WARNING_CANCEL,
            "replaced: Back on B didn't answer B");
   }

   held.x = 1;
   held.y = 1;
   push(&seen_a, CORE_WARNING_INSTALL, 0x74, CORE_CHECK_UNSIGNED);
   pump(3);
   push(&seen_b, CORE_WARNING_INSTALL, 0x75, CORE_CHECK_UNSIGNED);
   pump(1);
   menu_dialog_set_hover(menu_st, 1);
   CHECK(shown() && menu_st->dialog_st.button_hover == -1,
         "replaced: a hover measured on A stuck to B");
   answer(MENU_ACTION_CANCEL);

   scripted_remove();
   configuration_set_bool(settings, settings->bools.menu_mouse_enable, false);
   held.x = 0;
   held.y = 0;
}

/* An open Cancel/OK confirm is answered first: Cancel and OK with OK
 * highlighted, Left and Right moving between them, then the warning */
static void lane_classic(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_dialog_buttons_t b;
   if (!core_trust_runtime_checks_on())
      core_trust_runtime_set_checks(true);
   push_core_settings();
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   b = box();
   CHECK(   b.classic && b.count == 2 && b.highlight == 1
         && b.label[0] == (unsigned)MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL
         && b.label[1] == (unsigned)MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_OK,
         "classic: the turn-off confirm isn't Cancel and OK, OK highlighted");
   CHECK(icons(2, MENU_DIALOG_ICON_CANCEL, MENU_DIALOG_ICON_OK, 0),
         "classic: Cancel and OK lack their icons");
   /* A confirm set over another starts with nothing under the pointer */
   menu_dialog_set_hover(menu_st, 1);
   CHECK(box().hover == 1, "fixture: the confirm's OK isn't hovered");
   menu_dialog_confirm_set(menu_st, MSG_CORE_SIGNATURE_CHECK_OFF_CONFIRM,
         CMD_EVENT_CORE_SIGNATURE_CHECK_OFF);
   CHECK(box().hover == -1,
         "classic: a confirm set over another kept OK hovered");
   push(&seen_a, CORE_WARNING_INSTALL, 0x4e, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(!shown() && menu_st->dialog_st.confirm_cmd
         == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF,
         "classic: the warning took over an open confirm");
   answer(MENU_ACTION_RIGHT);
   CHECK(menu_st->dialog_st.confirm_cmd == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF
         && menu_st->dialog_st.button_highlight == 1,
         "classic: Right on OK didn't stay on OK");
   answer(MENU_ACTION_LEFT);
   CHECK(menu_st->dialog_st.confirm_cmd == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF
         && menu_st->dialog_st.button_highlight == 0,
         "classic: Left didn't move to Cancel, or answered the confirm");
   answer(MENU_ACTION_CANCEL);
   CHECK(core_trust_runtime_checks_on(), "classic: Back turned the checks off");
   pump(3);
   CHECK(shown() && seen_a.calls == 0,
         "classic: the warning didn't come up after the confirm");
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "classic: Back didn't answer the warning");

   /* OK on the confirm runs its command before the warning comes up */
   push_core_settings();
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   push(&seen_a, CORE_WARNING_INSTALL, 0x65, CORE_CHECK_UNSIGNED);
   pump(3);
   answer(MENU_ACTION_OK);
   pump(3);
   CHECK(!core_trust_runtime_checks_on(),
         "classic: OK on the confirm was lost to the warning");
   CHECK(shown() && seen_a.calls == 0,
         "classic: the warning didn't come up after OK");
   answer(MENU_ACTION_CANCEL);
   core_trust_runtime_set_checks(true);
}

/* A Cancel/OK confirm set while the box is up (the first-run prompt at
 * menu init) takes over; the warning comes back once it is answered */
static void lane_override(void)
{
   menu_dialog_buttons_t b;
   if (!core_trust_runtime_checks_on())
      core_trust_runtime_set_checks(true);
   push_core_settings();
   push(&seen_a, CORE_WARNING_INSTALL, 0x62, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(shown(), "override: the box is not up");
   menu_dialog_confirm_set(menu_state_get_ptr(),
         MSG_CORE_SIGNATURE_CHECK_OFF_CONFIRM,
         CMD_EVENT_CORE_SIGNATURE_CHECK_OFF);
   pump(3);
   b = box();
   CHECK(b.classic && b.count == 2,
         "override: a Cancel/OK confirm set while the warning was up didn't show");
   answer(MENU_ACTION_CANCEL);
   CHECK(core_trust_runtime_checks_on(), "override: Back turned the checks off");
   pump(3);
   CHECK(shown() && seen_a.calls == 0,
         "override: the warning didn't come back after the confirm");
   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "override: Back didn't answer the warning");
}

/* An entry capture (buttons held on a row) or the on-screen keyboard is
 * answered first; the box comes up after it */
static void lane_capture(void)
{
   unsigned i;
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   pump(3);
   CHECK(input_entry_capture_start(1), "fixture: no entry capture");
   push(&seen_a, CORE_WARNING_INSTALL, 0x63, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(!shown(), "capture: the box came up under an entry capture");
   /* Nothing held: the capture ends on its own after 5 s
    * (INPUT_ENTRY_CAPTURE_USEC) */
   for (i = 0; i < 600 && input_entry_capture_running(); i++)
   {
      pump(1);
      retro_sleep(20);
   }
   CHECK(!input_entry_capture_running(), "fixture: the capture didn't end");
   pump(3);
   CHECK(shown() && seen_a.calls == 0,
         "capture: the box didn't come up after the capture");
   answer(MENU_ACTION_CANCEL);

   CHECK(menu_input_dialog_start_search(), "fixture: no on-screen keyboard");
   push(&seen_a, CORE_WARNING_INSTALL, 0x64, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(!shown(), "capture: the box came up under the on-screen keyboard");
   menu_input_dialog_end();
   pump(3);
   CHECK(shown() && seen_a.calls == 0,
         "capture: the box didn't come up after the keyboard");
   answer(MENU_ACTION_CANCEL);
}

#ifdef HAVE_ACCESSIBILITY
static char spoken[8][256];
static unsigned spoken_count;

static bool spoke(int speed, const char *text, int priority)
{
   (void)speed;
   (void)priority;
   if (text && spoken_count < 8)
      strlcpy(spoken[spoken_count++], text, sizeof(spoken[0]));
   return true;
}

static bool spoken_has(enum msg_hash_enums msg)
{
   unsigned i;
   for (i = 0; i < spoken_count; i++)
      if (strstr(spoken[i], msg_hash_to_str(msg)))
         return true;
   return false;
}

/* With narration on: the box's text when it comes up and again when a
 * newer request replaces it, and the button the highlight moves to */
static void lane_narration(void)
{
   frontend_ctx_driver_t *real = frontend_state_get_ptr()->current_frontend_ctx;
   frontend_ctx_driver_t fake;
   settings_t *settings        = config_get_ptr();
   CHECK(real != NULL, "fixture: no frontend driver");
   if (!real)
      return;
   fake                     = *real;
   fake.accessibility_speak = spoke;
   frontend_state_get_ptr()->current_frontend_ctx = &fake;
   configuration_set_bool(settings, settings->bools.accessibility_enable, true);

   spoken_count = 0;
   push(&seen_a, CORE_WARNING_INSTALL, 0x60, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(spoken_has(MSG_CORE_WARNING_UNSIGNED),
         "narration: the box's text wasn't spoken");
   spoken_count = 0;
   push(&seen_b, CORE_WARNING_LOAD, 0x61, CORE_CHECK_MODIFIED);
   pump(3);
   CHECK(spoken_has(MSG_CORE_WARNING_MODIFIED),
         "narration: the newer request's text wasn't spoken");
   spoken_count = 0;
   answer(MENU_ACTION_RIGHT);
   CHECK(spoken_has(MENU_ENUM_LABEL_VALUE_CORE_WARNING_LOAD_ONCE),
         "narration: the highlighted button wasn't spoken");
   answer(MENU_ACTION_CANCEL);

   configuration_set_bool(settings, settings->bools.accessibility_enable, false);
   frontend_state_get_ptr()->current_frontend_ctx = real;
}
#endif

/* Drains the OSD queue: whether it held msg */
static bool osd_queued(enum msg_hash_enums msg)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const char *want            = msg_hash_to_str(msg);
   const struct runloop_notice *entry;
   bool found                  = false;
   while ((entry = runloop_notice_take(&runloop_st->notices, true)))
      if (string_is_equal(entry->msg, want))
         found = true;
   return found;
}

/* A companion UI's or a network command's load while the box is up is
 * refused before it writes anything */
static void lane_outside_load(const char *dir)
{
   char core[512];
   char content[512];
   char store[512];
   char outside[512];
   content_ctx_info_t info;
   bool new_core;
   bool current_core;
   bool load_core  = false;
   bool start_core = false;
   bool load_content = false;
#ifdef HAVE_COMMAND
   char outside_core[512];
   char load_arg[1040];
   command_t cmd;
   FILE *f;
#endif
   unsigned i;

   /* lane_setting closed the store */
   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/core_trust", sizeof(store));
   CHECK(core_trust_runtime_init(store, NULL, NULL)
         && core_trust_runtime_active(),
         "fixture: the store didn't open again");
   memset(&info, 0, sizeof(info));
   strlcpy(outside, dir, sizeof(outside));
   strlcat(outside, "/outside.bin", sizeof(outside));
   menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
   push(&seen_a, CORE_WARNING_LOAD, 0x80, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(shown(), "outside: the box isn't up");
   strlcpy(core, path_get(RARCH_PATH_CORE), sizeof(core));
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   osd_queued(MSG_CORE_WARNING_ANSWER_FIRST);

   new_core = task_push_load_content_with_new_core_from_companion_ui(
         "/cores/x_libretro.so", outside, NULL, NULL, NULL, &info,
         NULL, NULL);
   CHECK(!new_core, "an outside load went ahead under a Security Warning");
   CHECK(     string_is_equal(path_get(RARCH_PATH_CORE), core)
           && string_is_equal(path_get(RARCH_PATH_CONTENT), content),
         "outside: a refused load with a new core wrote the paths");
   CHECK(core_warning_pending(NULL, NULL),
         "outside: a load with a new core dropped the request");
   CHECK(osd_queued(MSG_CORE_WARNING_ANSWER_FIRST),
         "outside: a load with a new core didn't say to answer first");

   strlcpy(core, path_get(RARCH_PATH_CORE), sizeof(core));
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   current_core = task_push_load_content_with_current_core_from_companion_ui(
         outside, &info, CORE_TYPE_PLAIN, NULL, NULL);
   CHECK(!current_core,
         "an outside load went ahead under a Security Warning");
   CHECK(     string_is_equal(path_get(RARCH_PATH_CORE), core)
           && string_is_equal(path_get(RARCH_PATH_CONTENT), content),
         "outside: a refused load with the current core wrote the paths");
   CHECK(core_warning_pending(NULL, NULL),
         "outside: a load with the current core dropped the request");
   CHECK(osd_queued(MSG_CORE_WARNING_ANSWER_FIRST),
         "outside: a load with the current core didn't say to answer first");

#ifdef HAVE_COMMAND
   /* Unsigned: its probe is refused and its load parks */
   strlcpy(outside_core, dir, sizeof(outside_core));
   strlcat(outside_core, "/outside_libretro.so", sizeof(outside_core));
   if ((f = fopen(outside_core, "wb")))
   {
      fputs("not a core", f);
      fclose(f);
   }
   memset(&cmd, 0, sizeof(cmd));
   cmd.replier = syn_cmd_reply;

   strlcpy(core, path_get(RARCH_PATH_CORE), sizeof(core));
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   syn_reply[0] = '\0';
   load_core    = command_load_core(&cmd, outside_core);
   pump(3);
   CHECK(!load_core, "LOAD_CORE went ahead under a Security Warning");
   CHECK(     string_is_equal(path_get(RARCH_PATH_CORE), core)
           && string_is_equal(path_get(RARCH_PATH_CONTENT), content),
         "outside: a refused LOAD_CORE wrote the paths");
   CHECK(seen_a.calls == 0 && core_warning_pending(NULL, NULL),
         "outside: LOAD_CORE dropped the request");
   CHECK(osd_queued(MSG_CORE_WARNING_ANSWER_FIRST),
         "outside: LOAD_CORE didn't say to answer first");
   CHECK(string_starts_with(syn_reply, "LOAD_CORE ERROR"),
         "outside: a refused LOAD_CORE didn't reply with an error");

   /* A running game's, which Start Core would clear */
   strlcpy(core, path_get(RARCH_PATH_CORE), sizeof(core));
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   path_set(RARCH_PATH_CONTENT, outside);
   syn_reply[0] = '\0';
   start_core   = command_start_core(&cmd, "");
   pump(3);
   CHECK(!start_core, "START_CORE went ahead under a Security Warning");
   CHECK(     string_is_equal(path_get(RARCH_PATH_CORE), core)
           && string_is_equal(path_get(RARCH_PATH_CONTENT), outside),
         "outside: a refused START_CORE wrote the paths");
   CHECK(seen_a.calls == 0 && core_warning_pending(NULL, NULL),
         "outside: START_CORE dropped the request");
   CHECK(osd_queued(MSG_CORE_WARNING_ANSWER_FIRST),
         "outside: START_CORE didn't say to answer first");
   CHECK(string_starts_with(syn_reply, "START_CORE ERROR"),
         "outside: a refused START_CORE didn't reply with an error");
   path_set(RARCH_PATH_CONTENT, content);

   /* Refused before its core is probed: the probe would put that core
    * through the load check while the box waits */
   if ((f = fopen(outside, "wb")))
   {
      fputs("content", f);
      fclose(f);
   }
   snprintf(load_arg, sizeof(load_arg), "%s|%s", outside_core, outside);
   strlcpy(core, path_get(RARCH_PATH_CORE), sizeof(core));
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   syn_reply[0] = '\0';
   load_content = command_load_content(&cmd, load_arg);
   pump(3);
   CHECK(!load_content, "LOAD_CONTENT went ahead under a Security Warning");
   CHECK(!core_load_check_refused(outside_core),
         "outside: a refused LOAD_CONTENT probed its core first");
   CHECK(     string_is_equal(path_get(RARCH_PATH_CORE), core)
           && string_is_equal(path_get(RARCH_PATH_CONTENT), content),
         "outside: a refused LOAD_CONTENT wrote the paths");
   CHECK(seen_a.calls == 0 && core_warning_pending(NULL, NULL),
         "outside: LOAD_CONTENT dropped the request");
   CHECK(osd_queued(MSG_CORE_WARNING_ANSWER_FIRST),
         "outside: LOAD_CONTENT didn't say to answer first");
   CHECK(string_starts_with(syn_reply, "LOAD_CONTENT ERROR"),
         "outside: a refused LOAD_CONTENT didn't reply with an error");
   remove(outside);
#endif

   answer(MENU_ACTION_CANCEL);
   CHECK(seen_a.calls == 1 && seen_a.choice == CORE_WARNING_CANCEL,
         "outside: Back didn't answer the request once");
   for (i = 0; (new_core || current_core || load_core || start_core
         || load_content)
         && i < 600 && task_content_load_pending(); i++)
      pump(1);
#ifdef HAVE_COMMAND
   remove(outside_core);
#endif
}

/* The first row of an entry type, NO_ROW if none */
static size_t row_type(unsigned type)
{
   menu_rows_t *buf = selection_buf();
   size_t i;
   for (i = 0; buf && i < buf->size; i++)
      if (buf->list[i].type == type)
         return i;
   return NO_ROW;
}

/* A Manage Cores entry's OK */
static void push_core_page(const char *core)
{
   generic_action_ok_displaylist_push(core, NULL, "",
         MENU_SETTING_ACTION_CORE_MANAGER_OPTIONS, 0, 0,
         ACTION_OK_DL_CORE_INFORMATION_LIST);
   pump(3);
}

/* What a core's page leaves: its backup list's folder, and cores */
static void remove_cores_folder(const char *cores, const char *name)
{
   char path[512];
   strlcpy(path, cores, sizeof(path));
   strlcat(path, "/core_backups/", sizeof(path));
   strlcat(path, name, sizeof(path));
   path_rmdir(path);
   strlcpy(path, cores, sizeof(path));
   strlcat(path, "/core_backups", sizeof(path));
   path_rmdir(path);
   path_rmdir(cores);
}

static void check_core(const char *core, struct core_check *c)
{
   size_t num_keys     = 0;
   const uint8_t *keys = core_sig_builtin_keys(&num_keys);
   core_trust_set_t *s = core_trust_runtime_get();
   memset(c, 0, sizeof(*c));
   if (s)
      core_check_file(s, keys, num_keys, core, 0, c);
   core_trust_set_put(s);
}

/* The Security Warning's Always Trust; what the core's record says after */
static enum core_trust_state trust_core(const char *core,
      struct core_check *c)
{
   enum core_trust_state state = CORE_TRUST_STATE_UNCHECKED;
   core_trust_set_t *s;
   check_core(core, c);
   core_trust_runtime_always(c);
   if ((s = core_trust_runtime_get()))
      state = core_trust_state_file(s, core, NULL);
   core_trust_set_put(s);
   return state;
}

static bool hash_trusted(const uint8_t *sha256)
{
   core_trust_set_t *s = core_trust_runtime_get();
   bool has            = s && core_trust_has_hash(s, sha256);
   core_trust_set_put(s);
   return has;
}

/* The Core Trust row is there, showing value and sublabel's text */
static bool trust_row_says(const char *value, enum msg_hash_enums sublabel)
{
   char entry_path_text[NAME_MAX_LENGTH];
   char entry_value_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   char sublabel_text[MENU_LABEL_MAX_LENGTH];
   size_t i = row_type(MENU_SETTING_ACTION_CORE_TRUST);
   if (i == NO_ROW)
      return false;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = entry_path_text;
   entry.value_buffer = entry_value_text;
   entry.sublabel_buffer = sublabel_text;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                | MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, i, NULL, true);
   return   string_is_equal(entry.path, "Core Trust")
         && string_is_equal(entry.value, value)
         && string_is_equal(entry.sublabel, msg_hash_to_str(sublabel));
}

/* action on the Core Trust row: the message it put up, NULL for none;
 * *changed when the store's set changed */
static const char *trust_row_press(enum menu_action action, bool *changed)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   core_trust_set_t *before    = core_trust_runtime_get();
   core_trust_set_t *after;
   const char *msg;
   runloop_st->notices.count = 0;
   act_on(row_type(MENU_SETTING_ACTION_CORE_TRUST), action);
   msg      = runloop_notice_frame(&runloop_st->notices);
   after    = core_trust_runtime_get();
   *changed = after != before;
   core_trust_set_put(after);
   core_trust_set_put(before);
   return msg;
}

/* Manage Cores > core > Core Trust */
static void lane_core_trust(const char *dir)
{
   static char data[4096];
   static const enum menu_action keys[] = {
      MENU_ACTION_OK, MENU_ACTION_LEFT, MENU_ACTION_RIGHT, MENU_ACTION_START
   };
   static const char *const key_names[] = { "OK", "Left", "Right", "Start" };
   struct core_check c;
   char cores[512];
   char core[512];
   char what[96];
   const char *msg;
   bool changed;
   size_t i;
   unsigned k;
   FILE *f;
   strlcpy(cores, dir, sizeof(cores));
   strlcat(cores, "/cores", sizeof(cores));
   strlcpy(core, cores, sizeof(core));
   strlcat(core, "/trust_libretro.so", sizeof(core));
   memset(data, 0x7e, sizeof(data));
   CHECK(path_mkdir(cores), "fixture: can't make the cores folder");
   f = fopen(core, "wb");
   CHECK(f && fwrite(data, 1, sizeof(data), f) == sizeof(data),
         "fixture: can't write the core");
   if (f)
      fclose(f);

   push_core_page(core);
   i = row_type(MENU_SETTING_ACTION_CORE_TRUST);
   CHECK(i != NO_ROW && i == row_type(MENU_SETTING_ACTION_CORE_LOCK) + 1,
         "core trust: no row right after Lock core");
   CHECK(trust_row_says("Not checked yet", MENU_ENUM_SUBLABEL_CORE_TRUST),
         "core trust: an unchecked core doesn't say Not checked yet");
   for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
   {
      msg = trust_row_press(keys[k], &changed);
      strlcpy(what, "core trust: Not checked yet acted on ", sizeof(what));
      strlcat(what, key_names[k], sizeof(what));
      CHECK(!changed && !msg, what);
   }

   core_trust_runtime_set_checks(false);
   push_core_page(core);
   CHECK(row_type(MENU_SETTING_ACTION_CORE_LOCK) != NO_ROW
         && row_type(MENU_SETTING_ACTION_CORE_TRUST) == NO_ROW,
         "core trust: the row shows with the checks off");
   core_trust_runtime_set_checks(true);

   if (trust_core(core, &c) != CORE_TRUST_STATE_TRUSTED)
   {
      fprintf(stderr, "note: lane_core_trust skipped, no records in %s\n",
            dir);
      remove(core);
      remove_cores_folder(cores, "trust_libretro");
      return;
   }
   push_core_page(core);
   CHECK(trust_row_says("Trusted by you",
            MENU_ENUM_SUBLABEL_CORE_TRUST_TRUSTED),
         "core trust: a trusted core doesn't say Trusted by you");
   msg = trust_row_press(MENU_ACTION_OK, &changed);
   CHECK(msg && string_is_equal(msg,
            msg_hash_to_str(MSG_CORE_TRUST_FORGOTTEN)),
         "core trust: OK didn't say the core is no longer trusted");
   CHECK(!hash_trusted(c.rec.sha256), "core trust: OK left its hash trusted");
   pump(3);
   CHECK(trust_row_says("Not checked yet", MENU_ENUM_SUBLABEL_CORE_TRUST),
         "core trust: the row didn't change to Not checked yet");
   /* Only OK takes the trust back: this page binds Left and Right to
    * scrolling, Lock core's too, and Start does nothing here */
   CHECK(trust_core(core, &c) == CORE_TRUST_STATE_TRUSTED,
         "fixture: can't trust the core again");
   for (k = 1; k <= 3; k++)
   {
      msg = trust_row_press(keys[k], &changed);
      strlcpy(what, "core trust: Trusted by you acted on ", sizeof(what));
      strlcat(what, key_names[k], sizeof(what));
      CHECK(!changed && !msg && hash_trusted(c.rec.sha256), what);
   }
   trust_row_press(MENU_ACTION_OK, &changed);
   CHECK(!hash_trusted(c.rec.sha256), "core trust: OK left its hash trusted");
   pump(3);

   /* A row built before the trust went: OK says nothing, and the row
    * shows what is so now */
   CHECK(trust_core(core, &c) == CORE_TRUST_STATE_TRUSTED,
         "fixture: can't trust the core again");
   push_core_page(core);
   CHECK(core_trust_runtime_forget(core), "fixture: can't untrust the core");
   CHECK(trust_row_says("Trusted by you",
            MENU_ENUM_SUBLABEL_CORE_TRUST_TRUSTED),
         "fixture: the row isn't stale");
   msg = trust_row_press(MENU_ACTION_OK, &changed);
   CHECK(!changed && !msg, "core trust: OK on a stale row acted");
   pump(3);
   CHECK(trust_row_says("Not checked yet", MENU_ENUM_SUBLABEL_CORE_TRUST),
         "core trust: a stale row kept Trusted by you");

   check_core(core, &c);
   c.result         = CORE_CHECK_OK;
   c.record         = true;
   c.rec.build_time = 1;
   c.raise_newest   = false;
   CHECK(core_trust_runtime_apply(&c), "fixture: can't record a signed build");
   push_core_page(core);
   CHECK(trust_row_says("Signed by libretro",
            MENU_ENUM_SUBLABEL_CORE_TRUST_SIGNED),
         "core trust: a signed core doesn't say Signed by libretro");
   msg = trust_row_press(MENU_ACTION_OK, &changed);
   CHECK(!changed && !msg, "core trust: OK on Signed by libretro acted");

   remove(core);
   remove_cores_folder(cores, "trust_libretro");
}

/* Manage Cores > core > Delete core drops the core's hash */
static void lane_core_delete(const char *dir)
{
   static char data[4096];
   struct core_check c;
   char cores[512];
   char core[512];
   size_t num_keys     = 0;
   const uint8_t *keys = core_sig_builtin_keys(&num_keys);
   enum core_trust_state state = CORE_TRUST_STATE_UNCHECKED;
   core_trust_set_t *s;
   FILE *f;
   memset(&c, 0, sizeof(c));
   strlcpy(cores, dir, sizeof(cores));
   strlcat(cores, "/cores", sizeof(cores));
   strlcpy(core, cores, sizeof(core));
   strlcat(core, "/del_libretro.so", sizeof(core));
   memset(data, 0x5d, sizeof(data));
   CHECK(path_mkdir(cores), "fixture: can't make the cores folder");
   f = fopen(core, "wb");
   CHECK(f && fwrite(data, 1, sizeof(data), f) == sizeof(data),
         "fixture: can't write the core");
   if (f)
      fclose(f);
   if ((s = core_trust_runtime_get()))
   {
      core_check_file(s, keys, num_keys, core, 0, &c);
      core_trust_set_put(s);
      core_trust_runtime_always(&c);
   }
   if ((s = core_trust_runtime_get()))
   {
      state = core_trust_state_file(s, core, NULL);
      core_trust_set_put(s);
   }
   if (state != CORE_TRUST_STATE_TRUSTED)
   {
      fprintf(stderr, "note: lane_core_delete skipped, no records in %s\n",
            dir);
      remove(core);
      path_rmdir(cores);
      return;
   }
   push_core_page(core);
   CHECK(row_type(MENU_SETTING_ACTION_CORE_DELETE) != NO_ROW,
         "fixture: the core's page has no Delete core");
   ok_on(row_type(MENU_SETTING_ACTION_CORE_DELETE));
   pump(3);
   CHECK(!path_is_valid(core), "core delete: the core is still there");
   s = core_trust_runtime_get();
   CHECK(s && !core_trust_has_hash(s, c.rec.sha256),
         "core delete: its hash is still trusted");
   core_trust_set_put(s);
   remove(core);
   /* The page's backup list made its folder */
   strlcpy(core, cores, sizeof(core));
   strlcat(core, "/core_backups/del_libretro", sizeof(core));
   path_rmdir(core);
   strlcpy(core, cores, sizeof(core));
   strlcat(core, "/core_backups", sizeof(core));
   path_rmdir(core);
   path_rmdir(cores);
}

/* A store that couldn't be read, then one a newer RetroArch saved, then
 * none at all; the harness's own store is back at the end */
static void lane_store_trouble(const char *dir)
{
   static char data[4096];
   static char home[512];
   static char xdg[512];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   core_trust_t *t             = core_trust_new();
   uint8_t *buf                = NULL;
   size_t len                  = 0;
   struct core_check c;
   char store[512];
   char cores[512];
   char core[512];
   const char *msg;
   bool changed;
   FILE *f;

   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/unreadable_store", sizeof(store));
   CHECK(path_mkdir(store), "fixture: can't make the unreadable store");
   task_queue_wait(NULL, NULL);
   core_trust_runtime_deinit();
   CHECK(core_trust_runtime_init(store, NULL, NULL)
         && core_trust_runtime_read_only(),
         "fixture: the store isn't read-only");
   push(&seen_a, CORE_WARNING_LOAD, 0x43, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(   box_says(MSG_CORE_WARNING_STORE_UNREADABLE)
         && !box_says(MSG_CORE_WARNING_STORE_NEWER),
         "store trouble: the box doesn't say the list couldn't be read");
   CHECK(strlen(MENU_STATE_TEXT(menu_state_get_ptr()->driver_data)) < 512,
         "store trouble: the box text is near the buffer size");
   answer(MENU_ACTION_CANCEL);

   strlcpy(cores, dir, sizeof(cores));
   strlcat(cores, "/cores", sizeof(cores));
   strlcpy(core, cores, sizeof(core));
   strlcat(core, "/trouble_libretro.so", sizeof(core));
   memset(data, 0x6b, sizeof(data));
   CHECK(path_mkdir(cores), "fixture: can't make the cores folder");
   f = fopen(core, "wb");
   CHECK(f && fwrite(data, 1, sizeof(data), f) == sizeof(data),
         "fixture: can't write the core");
   if (f)
      fclose(f);
   if (trust_core(core, &c) == CORE_TRUST_STATE_TRUSTED)
   {
      push_core_page(core);
      msg = trust_row_press(MENU_ACTION_OK, &changed);
      CHECK(msg && string_is_equal(msg,
               msg_hash_to_str(MSG_CORE_TRUST_FORGOTTEN_CANT_SAVE)),
            "store trouble: Untrust didn't say it lasts for this session");
      CHECK(!hash_trusted(c.rec.sha256),
            "store trouble: Untrust left its hash trusted");
   }
   else
      fprintf(stderr, "note: lane_store_trouble's Untrust skipped, no "
            "records in %s\n", dir);
   remove(core);
   remove_cores_folder(cores, "trouble_libretro");
   core_trust_runtime_deinit();
   path_rmdir(store);

   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/newer_store", sizeof(store));
   if (t)
   {
      buf = core_trust_serialize(t, &len);
      core_trust_free(t);
   }
   CHECK(buf, "fixture: can't make a store");
   if (buf)
   {
      buf[sizeof(CORE_TRUST_MAGIC) - 2] = '2';
      f = fopen(store, "wb");
      CHECK(f && fwrite(buf, 1, len, f) == len,
            "fixture: can't write the newer store");
      if (f)
         fclose(f);
      free(buf);
   }
   CHECK(core_trust_runtime_init(store, NULL, NULL)
         && core_trust_runtime_newer(),
         "fixture: the newer store isn't read-only as a newer one's");
   push(&seen_a, CORE_WARNING_LOAD, 0x44, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(   box_says(MSG_CORE_WARNING_STORE_NEWER)
         && !box_says(MSG_CORE_WARNING_STORE_UNREADABLE),
         "store trouble: the box doesn't say a newer RetroArch saved the list");
   answer(MENU_ACTION_CANCEL);
   push_core_settings();
   runloop_st->notices.count = 0;
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   msg = runloop_notice_frame(&runloop_st->notices);
   CHECK(msg && string_is_equal(msg, msg_hash_to_str(MSG_CORE_TRUST_NEWER)),
         "store trouble: Check Core Signatures didn't name the newer one");
   core_trust_runtime_deinit();
   remove(store);

   /* No folder for a store: nothing to read */
   strlcpy(home, getenv("HOME") ? getenv("HOME") : "", sizeof(home));
   strlcpy(xdg, getenv("XDG_CONFIG_HOME") ? getenv("XDG_CONFIG_HOME") : "",
         sizeof(xdg));
   unsetenv("HOME");
   unsetenv("XDG_CONFIG_HOME");
   CHECK(core_trust_runtime_init(NULL, NULL, NULL)
         && core_trust_runtime_read_only()
         && !core_trust_runtime_newer(),
         "fixture: the store has a path");
   if (*home)
      setenv("HOME", home, 1);
   if (*xdg)
      setenv("XDG_CONFIG_HOME", xdg, 1);
   push(&seen_a, CORE_WARNING_LOAD, 0x45, CORE_CHECK_UNSIGNED);
   pump(3);
   CHECK(   shown()
         && !box_says(MSG_CORE_WARNING_STORE_UNREADABLE)
         && !box_says(MSG_CORE_WARNING_STORE_NEWER),
         "store trouble: with no list at all the box speaks of one");
   answer(MENU_ACTION_CANCEL);
   core_trust_runtime_deinit();

   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/core_trust", sizeof(store));
   CHECK(core_trust_runtime_init(store, NULL, NULL)
         && !core_trust_runtime_read_only(),
         "fixture: the harness's store didn't come back");
}

static int RETRO_CALLCONV refuse_rename(const char *old_path,
      const char *new_path)
{
   (void)old_path;
   (void)new_path;
   return -1;
}

/* Every store save fails at its rename while on */
static void saves_fail(bool on)
{
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;
   iface.rename                    = refuse_rename;
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface                      = on ? &iface : NULL;
   filestream_vfs_init(&info);
}

/* A store whose saves fail: Untrust says it lasts for this session, and
 * nothing more when its own save fails too; the harness's own store is
 * back at the end */
static void lane_saves_fail(const char *dir)
{
   static char data[4096];
   static const uint8_t folder[CORE_SHA256_LEN] = { 9 };
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   struct core_check c;
   struct core_check n;
   char store[512];
   char cores[512];
   char core[512];
   const char *msg;
   bool changed;
   FILE *f;

   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/saves_fail_store", sizeof(store));
   task_queue_wait(NULL, NULL);
   core_trust_runtime_deinit();
   CHECK(core_trust_runtime_init(store, NULL, NULL),
         "fixture: can't open a store");
   strlcpy(cores, dir, sizeof(cores));
   strlcat(cores, "/cores", sizeof(cores));
   strlcpy(core, cores, sizeof(core));
   strlcat(core, "/fails_libretro.so", sizeof(core));
   memset(data, 0x4f, sizeof(data));
   CHECK(path_mkdir(cores), "fixture: can't make the cores folder");
   f = fopen(core, "wb");
   CHECK(f && fwrite(data, 1, sizeof(data), f) == sizeof(data),
         "fixture: can't write the core");
   if (f)
      fclose(f);
   if (trust_core(core, &c) == CORE_TRUST_STATE_TRUSTED)
   {
      task_queue_wait(NULL, NULL);
      saves_fail(true);
      /* A failed save of no change of the user's says nothing */
      fake_check(&n, "newest_libretro.so", 0x46, CORE_CHECK_OK);
      memcpy(n.folder, folder, sizeof(folder));
      n.rec.build_time = 5;
      n.raise_newest   = true;
      runloop_st->notices.count = 0;
      CHECK(core_trust_runtime_apply(&n),
            "fixture: can't raise the newest build");
      task_queue_wait(NULL, NULL);
      CHECK(   !core_trust_runtime_can_save()
            && !runloop_notice_frame(&runloop_st->notices),
            "fixture: the save didn't fail quietly");
      push_core_page(core);
      msg = trust_row_press(MENU_ACTION_OK, &changed);
      CHECK(msg && string_is_equal(msg,
               msg_hash_to_str(MSG_CORE_TRUST_FORGOTTEN_CANT_SAVE)),
            "saves fail: Untrust didn't say it lasts for this session");
      runloop_st->notices.count = 0;
      task_queue_wait(NULL, NULL);
      CHECK(!runloop_notice_frame(&runloop_st->notices),
            "saves fail: Untrust's own failed save said more");
      saves_fail(false);
   }
   else
      fprintf(stderr, "note: lane_saves_fail skipped, no records in %s\n",
            dir);
   pump(3);
   remove(core);
   remove_cores_folder(cores, "fails_libretro");
   core_trust_runtime_deinit();
   remove(store);

   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/core_trust", sizeof(store));
   CHECK(core_trust_runtime_init(store, NULL, NULL)
         && !core_trust_runtime_read_only(),
         "fixture: the harness's store didn't come back");
}

static void lane_setting(const char *dir)
{
   char path[512];
   char core[512];
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   configuration_set_bool(settings, settings->bools.menu_show_confirm,
         false);
   if (!core_trust_runtime_checks_on())
      core_trust_runtime_set_checks(true);
   push_core_settings();
   CHECK(setting_shows(MENU_ENUM_LABEL_VALUE_ON),
         "setting: the row doesn't show an On switch");
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   CHECK(menu_st->dialog_st.confirm_cmd == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF,
         "setting: Off didn't ask");
   CHECK(core_trust_runtime_checks_on(),
         "setting: Off didn't wait for the answer");
   press_cmd(BUTTON(RETRO_DEVICE_ID_JOYPAD_A));
   CHECK(menu_st->dialog_st.confirm_cmd == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF,
         "setting: a command's A answered the confirm");
   press_remote(BUTTON(RETRO_DEVICE_ID_JOYPAD_A));
   CHECK(menu_st->dialog_st.confirm_cmd == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF,
         "setting: the network pad's A answered the confirm");
   CHECK(menu_request("a"), "setting: a MENU request wasn't refused");
   CHECK(core_trust_runtime_checks_on()
         && menu_st->dialog_st.confirm_cmd == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF,
         "setting: synthetic input answered the confirm");
   answer(MENU_ACTION_CANCEL);
   CHECK(!menu_st->dialog_st.confirm_cmd,
         "setting: Back left the confirm open");
   CHECK(core_trust_runtime_checks_on(), "setting: Back turned the checks off");
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   answer(MENU_ACTION_OK);
   CHECK(!core_trust_runtime_checks_on(), "setting: OK left the checks on");
   CHECK(setting_shows(MENU_ENUM_LABEL_VALUE_OFF),
         "setting: the row doesn't show Off");
   act_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK), MENU_ACTION_START);
   CHECK(core_trust_runtime_checks_on(), "setting: Start didn't reset to On");
   CHECK(!menu_st->dialog_st.confirm_cmd, "setting: Start asked");
   core_trust_runtime_set_checks(false);
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   CHECK(core_trust_runtime_checks_on(), "setting: On didn't turn them on");
   CHECK(!menu_st->dialog_st.confirm_cmd, "setting: On asked");

   /* Every change went to the harness's own store */
   task_queue_wait(NULL, NULL);
   strlcpy(path, dir, sizeof(path));
   strlcat(path, "/core_trust", sizeof(path));
   CHECK(path_is_valid(path), "setting: the harness's store wasn't written");

   /* A store that couldn't be read */
   core_trust_runtime_deinit();
   strlcpy(path, dir, sizeof(path));
   strlcat(path, "/unreadable_store", sizeof(path));
   CHECK(path_mkdir(path), "fixture: can't make the unreadable store");
   CHECK(core_trust_runtime_init(path, NULL, NULL)
         && core_trust_runtime_read_only(),
         "fixture: the store isn't read-only");
   push_core_settings();
   ok_on(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK));
   CHECK(setting_shows(MENU_ENUM_LABEL_VALUE_ON),
         "setting: read-only changed the checks or hid the row");
   CHECK(!menu_st->dialog_st.confirm_cmd, "setting: read-only asked");
   core_trust_runtime_deinit();
   path_rmdir(path);

   push_core_settings();
   CHECK(row(MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK) == NO_ROW,
         "setting: the row shows with the store inactive");

   strlcpy(path, dir, sizeof(path));
   strlcat(path, "/cores", sizeof(path));
   strlcpy(core, path, sizeof(core));
   strlcat(core, "/trust_libretro.so", sizeof(core));
   push_core_page(core);
   CHECK(row_type(MENU_SETTING_ACTION_CORE_LOCK) != NO_ROW
         && row_type(MENU_SETTING_ACTION_CORE_TRUST) == NO_ROW,
         "core trust: the row shows with the store inactive");
   remove_cores_folder(path, "trust_libretro");
}

int main(int argc, char *argv[])
{
   char dir[400];
   char pid[32];
   char cfg_path[512];
   char store[512];
   char *rarch_argv[8] = {0};
   int rarch_argc      = 0;
   FILE *f;
   (void)argc;
   (void)argv;

   {
      const char *tmp = getenv("TMPDIR");
      if (!tmp || !*tmp)
         tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = "/tmp";
      sprintf(pid, "/core_warning_%ld", (long)getpid());
      strlcpy(dir, tmp, sizeof(dir));
      strlcat(dir, pid, sizeof(dir));
   }
   if (!path_mkdir(dir))
      return 1;

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   runloop_msg_queue_init();

   strlcpy(cfg_path, dir, sizeof(cfg_path));
   strlcat(cfg_path, "/harness.cfg", sizeof(cfg_path));
   if (!(f = fopen(cfg_path, "wb")))
      return 1;
   fprintf(f, "video_driver = \"null\"\n");
   fprintf(f, "audio_driver = \"null\"\n");
   fprintf(f, "input_driver = \"null\"\n");
   fprintf(f, "input_joypad_driver = \"test\"\n");
   fprintf(f, "menu_driver = \"rgui\"\n");
   fprintf(f, "video_threaded = \"false\"\n");
   fprintf(f, "config_save_on_exit = \"false\"\n");
   fprintf(f, "gamemode_enable = \"false\"\n");
   fprintf(f, "suspend_screensaver_enable = \"false\"\n");
   fprintf(f, "pause_nonactive = \"false\"\n");
   fprintf(f, "microphone_enable = \"false\"\n");
   fprintf(f, "microphone_driver = \"null\"\n");
   fclose(f);

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   rarch_argv[rarch_argc++] = (char*)"--menu";

   /* Opened first, so main_init leaves the user's store and cores alone */
   strlcpy(store, dir, sizeof(store));
   strlcat(store, "/core_trust", sizeof(store));
   core_trust_runtime_init(store, NULL, NULL);

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
   pump(5);
   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(2);

   CHECK(core_trust_runtime_active(),
         "fixture: the trust store is inactive (no test key?)");
   if (core_trust_runtime_active())
   {
      lane_open();
      lane_keys();
      lane_back();
      lane_newer(MENU_ACTION_OK, "OK");
      lane_newer(MENU_ACTION_CANCEL, "Back");
      lane_gone();
      lane_flush();
      lane_null();
      lane_classic();
      lane_override();
      lane_capture();
#ifdef HAVE_ACCESSIBILITY
      lane_narration();
#endif
      synthetic_install();
      lane_synthetic();
      lane_centred();
      lane_heading_rule();
      lane_pointer();
      lane_held();
      lane_replaced();
      lane_core_trust(dir);
      lane_core_delete(dir);
      lane_store_trouble(dir);
      lane_saves_fail(dir);
      lane_setting(dir);
      synthetic_remove();
      lane_outside_load(dir);
   }

   main_exit(NULL);

   remove(cfg_path);
   remove(store);
   path_rmdir(dir);

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "[pass] core_warning\n");
   return 0;
}
