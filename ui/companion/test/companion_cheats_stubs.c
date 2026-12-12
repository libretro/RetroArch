/* A cheat list for the companion harnesses: the parts of RetroArch's
 * cheat manager that ui/companion/companion_cheats.c calls, over an
 * in-memory list and a 16-byte "core memory", so the Cheats window can
 * be driven without a core. Behaves as cheat_manager.c does where the
 * companion depends on it (new entries start with no strings; a list
 * shrunk to nothing is freed and reported as failed). */

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <string/stdstring.h>

#include "../../../configuration.h"
#include "../../../cheat_manager.h"

cheat_manager_t cheat_manager_state;

static uint8_t stub_memory[16];

/* Three cheats, as a loaded file would leave them, and a memory to search */
void companion_cheats_test_seed(void)
{
   static const char *names[3] = { "Alpha", "Beta", "Gamma" };
   unsigned i;
   cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
   cheat_manager_realloc(3, CHEAT_HANDLER_TYPE_RETRO);
   for (i = 0; i < 3; i++)
   {
      cheat_manager_state.cheats[i].desc    = strdup(names[i]);
      cheat_manager_state.cheats[i].code    = strdup("");
      cheat_manager_state.cheats[i].address = 0x100 + i;
   }
   strlcpy(cheat_manager_state.current_file, "/cheats/Test Game.cht",
         sizeof(cheat_manager_state.current_file));
   cheat_manager_state.search_bit_size = 3;
}

unsigned cheat_manager_get_size(void) { return cheat_manager_state.size; }

const char *cheat_manager_get_current_file(void)
{
   return cheat_manager_state.current_file;
}

unsigned cheat_manager_get_state_search_size(unsigned s)
{
   static const unsigned n[] = { 1, 3, 15, 255, 0xffff, 0xffffffffu };
   return n[s > 5 ? 3 : s];
}

void cheat_manager_alloc_if_empty(void)
{
   if (!cheat_manager_state.cheats)
      cheat_manager_state.cheats = (struct item_cheat*)calloc(1, sizeof(struct item_cheat));
}

bool cheat_manager_realloc(unsigned n, unsigned handler)
{
   unsigned i;
   cheat_manager_t *st = &cheat_manager_state;
   for (i = n; i < st->size; i++)
   {
      free(st->cheats[i].desc);
      free(st->cheats[i].code);
   }
   if (!n)
   {
      free(st->cheats);
      st->cheats = NULL;
      st->size   = 0;
      st->current_file[0] = '\0';
      return false;
   }
   st->cheats = (struct item_cheat*)realloc(st->cheats, n * sizeof(struct item_cheat));
   for (i = st->size; i < n; i++)
   {
      memset(&st->cheats[i], 0, sizeof(struct item_cheat));
      st->cheats[i].idx                = i;
      st->cheats[i].handler            = handler;
      st->cheats[i].memory_search_size = 3;
      st->cheats[i].repeat_count       = 1;
   }
   st->size = n;
   return true;
}

bool cheat_manager_add_new_code(unsigned size, unsigned address, unsigned mask,
      bool big_endian, unsigned value)
{
   cheat_manager_t *st = &cheat_manager_state;
   if (!cheat_manager_realloc(st->size + 1, CHEAT_HANDLER_TYPE_RETRO))
      return false;
   st->cheats[st->size - 1].address            = address;
   st->cheats[st->size - 1].address_mask       = mask;
   st->cheats[st->size - 1].memory_search_size = size;
   st->cheats[st->size - 1].value              = value;
   st->cheats[st->size - 1].big_endian         = big_endian;
   return true;
}

/* A file stands for two cheats: "loaded" and "again" */
bool cheat_manager_load(const char *path, bool append)
{
   cheat_manager_t *st = &cheat_manager_state;
   unsigned first      = st->size;
   if (!append)
      cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
   first = st->size;
   if (!cheat_manager_realloc(first + 2, CHEAT_HANDLER_TYPE_EMU))
      return false;
   st->cheats[first].desc     = strdup("Loaded");
   st->cheats[first].code     = strdup("7E0F7C03");
   st->cheats[first + 1].desc = strdup("Again");
   st->cheats[first + 1].code = strdup("7E0F7D05+7E0F7E06");
   if (!append || !first)
      strlcpy(st->current_file, path, sizeof(st->current_file));
   return true;
}

void cheat_manager_state_free(void) { }
void cheat_manager_toggle_index(bool apply, bool notify, unsigned i)
{
   (void)apply; (void)notify;
   cheat_manager_state.cheats[i].state = !cheat_manager_state.cheats[i].state;
}
bool cheat_manager_user_dir_active(const char *a, const char *b) { (void)a; (void)b; return false; }
const char *cheat_manager_browse_dir(const char *a, const char *b, bool u) { (void)a; (void)b; (void)u; return ""; }
bool cheat_manager_save_as(const char *n, const char *a, const char *b)
{
   (void)a; (void)b;
   strlcpy(cheat_manager_state.current_file, n, sizeof(cheat_manager_state.current_file));
   return true;
}
void cheat_manager_load_game_specific_cheats(const char *a, const char *b) { (void)a; (void)b; }

/* The search: 16 bytes of memory, every address a match until a search
 * keeps some; the comparisons keep what they are asked to */
int cheat_manager_initialize_memory(rarch_setting_t *setting, size_t i, bool wrap)
{
   unsigned k;
   cheat_manager_t *st = &cheat_manager_state;
   (void)i; (void)wrap;
   for (k = 0; k < 16; k++)
      stub_memory[k] = (uint8_t)k;
   st->memory_region_one.base = stub_memory;
   st->memory_region_one.size = 16;
   st->memory_regions         = &st->memory_region_one;
   st->num_memory_buffers     = 1;
   st->total_memory_size      = 16;
   st->memory_initialized     = true;
   if (setting)
   {
      free(st->prev_memory_buf);
      st->prev_memory_buf = (uint8_t*)malloc(32);
      memcpy(st->prev_memory_buf, stub_memory, 16);
      st->matches     = st->prev_memory_buf + 16;
      memset(st->matches, 0xff, 16);
      st->num_matches = 16;
   }
   return 0;
}

int cheat_manager_search_exact(rarch_setting_t *s, size_t i, bool w)
{
   unsigned k;
   cheat_manager_t *st = &cheat_manager_state;
   (void)s; (void)i; (void)w;
   for (k = 0; k < 16; k++)
      if (st->matches[k] && k != st->search_exact_value)
      {
         st->matches[k] = 0;
         st->num_matches--;
      }
   return 0;
}

#define STUB_SEARCH(n) int n(rarch_setting_t *s, size_t i, bool w) { (void)s; (void)i; (void)w; return 0; }
STUB_SEARCH(cheat_manager_search_lt)
STUB_SEARCH(cheat_manager_search_lte)
STUB_SEARCH(cheat_manager_search_gt)
STUB_SEARCH(cheat_manager_search_gte)
STUB_SEARCH(cheat_manager_search_eq)
STUB_SEARCH(cheat_manager_search_neq)
STUB_SEARCH(cheat_manager_search_eqplus)
STUB_SEARCH(cheat_manager_search_eqminus)

int cheat_manager_add_matches(const char *p, const char *l, unsigned t, size_t m, size_t e)
{
   (void)p; (void)l; (void)t; (void)m; (void)e;
   return 0;
}
