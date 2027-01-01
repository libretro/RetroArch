/* The cheat list as the companions and the menu share it, over the real
 * cheat_manager.c and ui/companion/companion_cheats.c:
 *  - insert, remove and move keep every cheat's text owned once and
 *    the order and numbering right, a copy being a cheat of its own;
 *  - the menu's edit of a cheat lands on that cheat after the list
 *    moved under it, and nowhere once it is gone;
 *  - the match of every search ordinal, looked up in any order and
 *    after removals, is the one the menu's own walk gives, with the
 *    value the core holds now;
 *  - a cheat added from a match takes the value the core holds now;
 *  - asking what a field takes changes nothing and says nothing;
 *  - Reset gives a cheat back its own text, a change made elsewhere
 *    starts over, and only changes made elsewhere are reported;
 *  - a translated message with other conversions is shown as it is;
 *  - Save As to a path writes that file. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "cheat_manager.h"
#include "configuration.h"
#include "command.h"
#include "paths.h"
#include "retroarch.h"
#include "runloop.h"
#include "core.h"
#include "msg_hash.h"
#include "verbosity.h"
#include "ui/companion/companion_cheats.h"

#define TMP "cheat_companion_tmp"

/* What the two files call outside themselves */
static runloop_state_t test_runloop;
static settings_t test_settings;
static unsigned msg_pushes;
static unsigned applies;
bool path_dir_is_away(const char *dir) { (void)dir; return false; }
runloop_state_t *runloop_state_get_ptr(void)
{
   return &test_runloop;
}

void runloop_msg_save_failed(const char *path) { (void)path; }

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
   msg_pushes++;
}

void runloop_frame_work_set(unsigned work, bool on)
{
   (void)work;
   (void)on;
}

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MENU_ENUM_LABEL_VALUE_QT_CHEATS_MATCHES:
         return "%s matches"; /* a translation gone wrong */
      case MENU_ENUM_LABEL_VALUE_CHEAT_ADD_MATCHES:
         return "Add %u";
      case MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT_VAL:
         return "Equal to %u (%X)";
      default:
         break;
   }
   return "";
}

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   (void)info;
   return false;
}

bool core_get_system_info(struct retro_system_info *info)
{
   (void)info;
   return false;
}

bool core_set_cheat(retro_ctx_cheat_info_t *info)
{
   (void)info;
   return true;
}

void core_state_changed(void) { }

bool core_reset_cheat(void)
{
   return true;
}

bool input_set_rumble_state(unsigned port, enum retro_rumble_effect e,
      uint16_t strength)
{
   (void)port; (void)e; (void)strength;
   return true;
}

settings_t *config_get_ptr(void)
{
   return &test_settings;
}

const char *path_get(enum rarch_path_type type)
{
   (void)type;
   return "";
}

bool retroarch_ctl(enum rarch_ctl_state state, void *data)
{
   (void)state;
   (void)data;
   return false;
}

bool command_event(enum event_command action, void *data)
{
   (void)data;
   if (action == CMD_EVENT_CHEATS_APPLY)
      applies++;
   return true;
}

void RARCH_LOG(const char *fmt, ...)
{
   (void)fmt;
}

static const char *test_name = "";
static int failures          = 0;
#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL %s:%d: %s\n", test_name, __LINE__, #c); \
   failures++; } } while (0)

static uint32_t rng = 0x5EEDu;
static unsigned rnd(void)
{
   rng = rng * 1103515245u + 12345u;
   return rng >> 8;
}

/* --- the core's memory ------------------------------------------------- */

#define MAX_REGIONS 4
static unsigned char *mem[MAX_REGIONS];
static unsigned mem_len[MAX_REGIONS];
static unsigned nregions;
static struct retro_memory_descriptor descs[MAX_REGIONS];

static void map_memory(unsigned scale)
{
   unsigned i, j;
   nregions = 1 + rnd() % MAX_REGIONS;
   for (i = 0; i < nregions; i++)
   {
      mem_len[i] = 1 + rnd() % scale;
      mem[i]     = (unsigned char*)malloc(mem_len[i]);
      for (j = 0; j < mem_len[i]; j++)
         mem[i][j] = (unsigned char)(rnd() % 4);
      memset(&descs[i], 0, sizeof(descs[i]));
      descs[i].flags = RETRO_MEMDESC_SYSTEM_RAM;
      descs[i].ptr   = mem[i];
      descs[i].len   = mem_len[i];
   }
   test_runloop.system.mmaps.descriptors     = descs;
   test_runloop.system.mmaps.num_descriptors = nregions;
}

static void unmap_memory(void)
{
   unsigned i;
   for (i = 0; i < nregions; i++)
      free(mem[i]);
   test_runloop.system.mmaps.descriptors     = NULL;
   test_runloop.system.mmaps.num_descriptors = 0;
   nregions = 0;
}

static void poke_memory(void)
{
   unsigned i, j;
   for (i = 0; i < nregions; i++)
      for (j = 0; j < mem_len[i]; j++)
         if (!(rnd() % 3))
            mem[i][j] = (unsigned char)(rnd() % 4);
}

/* --- the list ------------------------------------------------------------ */

static void seed(unsigned n)
{
   unsigned i;
   char name[2] = { 0, 0 };
   cheat_manager_state_free();
   cheat_manager_realloc(n, CHEAT_HANDLER_TYPE_RETRO);
   for (i = 0; i < n; i++)
   {
      name[0] = (char)('A' + i);
      cheat_manager_state.cheats[i].desc    = strdup(name);
      cheat_manager_state.cheats[i].code    = strdup(name);
      cheat_manager_state.cheats[i].address = i;
   }
}

static const char *desc_of(unsigned i)
{
   const char *d = cheat_manager_state.cheats[i].desc;
   return d ? d : "";
}

static bool order_is(const char *want)
{
   unsigned i;
   cheat_manager_t *st = &cheat_manager_state;
   if (st->size != strlen(want))
      return false;
   for (i = 0; i < st->size; i++)
   {
      if (st->cheats[i].idx != i)
         return false;
      if (want[i] == '_' ? st->cheats[i].desc != NULL
            : (!st->cheats[i].desc || st->cheats[i].desc[0] != want[i]))
         return false;
   }
   return true;
}

static void test_list_ops(void)
{
   unsigned uid_c;
   cheat_manager_t *st = &cheat_manager_state;
   test_name = "list_ops";
   seed(4);
   uid_c = st->cheats[2].uid;
   CHECK(st->cheats[0].uid != st->cheats[1].uid);
   CHECK(cheat_manager_insert(1, (unsigned)-1, CHEAT_HANDLER_TYPE_EMU));
   CHECK(order_is("A_BCD"));
   CHECK(st->cheats[1].handler == CHEAT_HANDLER_TYPE_EMU);
   /* a copy: the same text, its own, and a cheat of its own */
   CHECK(cheat_manager_insert(0, 3, CHEAT_HANDLER_TYPE_EMU));
   CHECK(order_is("CA_BCD"));
   CHECK(st->cheats[0].desc != st->cheats[4].desc);
   CHECK(st->cheats[0].uid != uid_c && st->cheats[4].uid == uid_c);
   CHECK(cheat_manager_move(0, 5));
   CHECK(order_is("A_BCDC"));
   CHECK(cheat_manager_move(4, 1));
   CHECK(order_is("AD_BCC"));
   CHECK(cheat_manager_remove(2));
   CHECK(order_is("ADBCC"));
   CHECK(cheat_manager_remove(4) && cheat_manager_remove(0));
   CHECK(order_is("DBC"));
   CHECK(!cheat_manager_move(0, 3) && !cheat_manager_remove(3));
   CHECK(cheat_manager_remove(0) && cheat_manager_remove(0)
         && cheat_manager_remove(0));
   CHECK(!st->cheats && !st->size);
}

/* The menu edits a copy; the list moves under it */
static void test_working_follows(void)
{
   cheat_manager_t *st = &cheat_manager_state;
   test_name = "working_follows";
   seed(3);
   CHECK(cheat_manager_copy_idx_to_working(1));
   strlcpy(st->working_desc, "B2", sizeof(st->working_desc));
   cheat_manager_move(1, 0);
   CHECK(cheat_manager_copy_working_to_idx(st->working_cheat.idx));
   CHECK(!strcmp(desc_of(0), "B2"));
   CHECK(!strcmp(desc_of(1), "A") && !strcmp(desc_of(2), "C"));
   CHECK(cheat_manager_working_index() == 0);

   CHECK(cheat_manager_copy_idx_to_working(2));
   strlcpy(st->working_desc, "C2", sizeof(st->working_desc));
   cheat_manager_remove(2);
   CHECK(!cheat_manager_copy_working_to_idx(st->working_cheat.idx));
   CHECK(!strcmp(desc_of(0), "B2") && !strcmp(desc_of(1), "A"));
   cheat_manager_state_free();
}

/* --- the matches --------------------------------------------------------- */

static unsigned live_read(unsigned address, unsigned bytes)
{
   unsigned r, i, v = 0, start = 0;
   for (r = 0; r < nregions; r++)
   {
      if (address - start < mem_len[r])
      {
         for (i = 0; i < bytes; i++)
            v |= (cheat_manager_state.big_endian
                  ? (unsigned)mem[r][address - start + i] << (8 * (bytes - 1 - i))
                  : (unsigned)mem[r][address - start + i] << (8 * i));
         return v;
      }
      start += mem_len[r];
   }
   return 0;
}

/* Every ordinal against the menu's own walk, in a scrambled order */
static void check_matches(unsigned bytes)
{
   unsigned i, n = cheat_manager_state.num_matches;
   unsigned step = n > 2000 ? n / 997 : 1;
   for (i = 0; i < n; i += step)
   {
      unsigned o = (i * 7919u) % n;
      unsigned a = 0, m = 0, c = 0, p = 0, ra = 0, rm = 0, rc = 0, rp = 0;
      bool ok    = cheat_manager_match_get(o, &a, &m, &c, &p);
      cheat_manager_match_action(CHEAT_MATCH_ACTION_TYPE_VIEW, o, &ra, &rm, &rp, &rc);
      CHECK(ok);
      CHECK(a == ra && m == rm && p == rp);
      /* now, from the core */
      CHECK(c == live_read(a, bytes));
      if (!ok || a != ra || m != rm || p != rp)
         return;
   }
   CHECK(!cheat_manager_match_get(n, NULL, NULL, NULL, NULL));
}

static void test_match_cursor(void)
{
   unsigned size, round;
   test_name = "match_cursor";
   for (size = 0; size <= 5; size++)
   {
      for (round = 0; round < 6; round++)
      {
         static const unsigned bytes[6] = { 1, 1, 1, 1, 2, 4 };
         unsigned k;
         map_memory(round < 3 ? 64 : 4096);
         cheat_manager_state_free();
         cheat_manager_state.search_bit_size = size;
         cheat_manager_state.big_endian      = (round & 1) != 0;
         CHECK(cheat_manager_search_start());
         check_matches(bytes[size]);
         for (k = 0; k < 2; k++)
         {
            poke_memory();
            if (k)
               cheat_manager_search_neq(NULL, 0, true);
            else
               cheat_manager_search_eq(NULL, 0, true);
            check_matches(bytes[size]);
         }
         /* removals keep the numbering of the matches before them */
         for (k = 0; k < 40 && cheat_manager_state.num_matches; k++)
         {
            unsigned before = cheat_manager_state.num_matches;
            CHECK(cheat_manager_match_remove(rnd() % before));
            CHECK(cheat_manager_state.num_matches == before - 1);
         }
         check_matches(bytes[size]);
         poke_memory();
         check_matches(bytes[size]);
         cheat_manager_state_free();
         unmap_memory();
      }
   }
}

/* --- the companion ------------------------------------------------------- */

static void test_field_info_is_quiet(void)
{
   companion_cheat_field_info_t info;
   test_name = "field_info_is_quiet";
   seed(1);
   msg_pushes = 0;
   CHECK(companion_cheats_field(0, COMPANION_CHEAT_ADDRESS, &info));
   CHECK(info.max == 0xFFFFFFFFu);
   CHECK(companion_cheats_field(0, COMPANION_CHEAT_ADDRESS, &info));
   CHECK(msg_pushes == 0);
   CHECK(!cheat_manager_state.memory_initialized);
   CHECK(!companion_cheats_field(0, COMPANION_CHEAT_CODE, &info));
   cheat_manager_state_free();
}

static void test_reset_and_changes(void)
{
   const char *was;
   companion_cheats_row_t row;
   test_name = "reset_and_changes";
   seed(3);
   companion_cheats_changes();
   companion_cheats_view("");
   CHECK(companion_cheats_row(1, &row) && !row.can_reset);
   was = cheat_manager_state.cheats[1].desc;
   CHECK(companion_cheats_field_set_text(1, COMPANION_CHEAT_DESC, "X"));
   CHECK(companion_cheats_field_set_text(1, COMPANION_CHEAT_DESC, "Y"));
   CHECK(companion_cheats_field_set_text(1, COMPANION_CHEAT_VALUE, "0x10 (whatever)"));
   CHECK(cheat_manager_state.cheats[1].value == 0x10);
   CHECK(companion_cheats_row(1, &row) && row.can_reset);
   /* a move is no change of the cheat: it keeps what it was */
   CHECK(companion_cheats_move(1, 2));
   CHECK(companion_cheats_row(2, &row) && row.can_reset && !strcmp(row.desc, "Y"));
   CHECK(companion_cheats_action(COMPANION_CHEATS_RESET, 2, NULL));
   /* its own text again, not a copy of it */
   CHECK(cheat_manager_state.cheats[2].desc == was);
   CHECK(cheat_manager_state.cheats[2].value == 0);
   CHECK(companion_cheats_row(2, &row) && !row.can_reset);
   CHECK(companion_cheats_changes() == 0);

   CHECK(companion_cheats_action(COMPANION_CHEATS_TOGGLE, 0, NULL));
   CHECK(companion_cheats_row(0, &row) && row.enabled && row.can_reset);
   CHECK(companion_cheats_changes() == 0);
   /* elsewhere: reported, and a new start */
   cheat_manager_toggle_index(false, false, 1);
   CHECK(companion_cheats_changes() == COMPANION_CHEATS_CHANGED_LIST);
   CHECK(companion_cheats_row(0, &row) && !row.can_reset);
   CHECK(companion_cheats_changes() == 0);

   /* A, C, B: the filter's row is the cheat it shows */
   CHECK(companion_cheats_view("c") == 1 && companion_cheats_view_cheat(0) == 1);
   CHECK(!companion_cheats_move(0, 1));
   CHECK(companion_cheats_view("") == 3 && companion_cheats_view_cheat(2) == 2);
   cheat_manager_state_free();
}

static void test_match_add_is_live(void)
{
   char text[32];
   unsigned address = 0;
   test_name = "match_add_is_live";
   map_memory(64);
   cheat_manager_state_free();
   cheat_manager_state.search_bit_size = 3;
   cheat_manager_state.big_endian      = false;
   CHECK(companion_cheats_search_start());
   companion_cheats_changes();
   CHECK(cheat_manager_match_get(0, &address, NULL, NULL, NULL));
   mem[0][address] = 0xA5;
   CHECK(companion_cheats_match_text(0, 1, text, sizeof(text)) && !strcmp(text, "165"));
   CHECK(companion_cheats_match_add(0));
   CHECK(cheat_manager_state.size == 1 && cheat_manager_state.cheats[0].value == 0xA5);
   /* the search is still there */
   CHECK(cheat_manager_state.prev_memory_buf && cheat_manager_state.num_matches);
   CHECK(companion_cheats_changes() == 0);
   CHECK(companion_cheats_match_remove(0));
   cheat_manager_state_free();
   unmap_memory();
}

static void test_texts(void)
{
   char text[64];
   test_name = "texts";
   companion_cheats_text(COMPANION_CHEATS_TEXT_MATCHES, text, sizeof(text));
   CHECK(!strcmp(text, "%s matches"));
   companion_cheats_text(COMPANION_CHEATS_TEXT_ADD_ALL, text, sizeof(text));
   CHECK(!strcmp(text, "Add 0"));
   companion_cheats_set_flag(COMPANION_CHEATS_F_HEX, true);
   companion_cheats_search_label(COMPANION_CHEATS_SEARCH_EXACT, "1f", text, sizeof(text));
   CHECK(!strcmp(text, "Equal to 31 (1F)"));
   companion_cheats_set_flag(COMPANION_CHEATS_F_HEX, false);
}

static void test_save_as_path(void)
{
   char path[PATH_MAX_LENGTH];
   test_name = "save_as_path";
   path_mkdir(TMP);
   strlcpy(path, TMP, sizeof(path));
   path_resolve_realpath(path, sizeof(path), false);
   fill_pathname_join_special(path, path, "picked.cht", sizeof(path));
   seed(2);
   CHECK(path_is_absolute(path));
   CHECK(companion_cheats_action(COMPANION_CHEATS_SAVE_AS, 0, path));
   CHECK(path_is_valid(path));
   CHECK(!strcmp(cheat_manager_get_current_file(), path));
   cheat_manager_state_free();
   filestream_delete(path);
}

int main(void)
{
   test_list_ops();
   test_working_follows();
   test_match_cursor();
   test_field_info_is_quiet();
   test_reset_and_changes();
   test_match_add_is_live();
   test_texts();
   test_save_as_path();
   free(cheat_manager_state.working_code);
   cheat_manager_state.working_code = NULL;
   if (failures)
   {
      fprintf(stderr, "%d failure(s)\n", failures);
      return 1;
   }
   printf("cheat_companion_test: all passed\n");
   return 0;
}
