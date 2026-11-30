/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* One loaded file, read by two: the content CRC, which borrows it, and the
 * achievements hasher, which takes it over from the content. Built without
 * HAVE_RUNAHEAD, where the content does not keep the data itself. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#ifdef HAVE_RUNAHEAD
#error "with run-ahead the hasher never takes the content"
#endif

static void lane_free(void *p);

/* The shipping sources' frees, to count the content's. rcheevos_load()
 * is a stand-in, so that a lane decides when the hasher is done;
 * hardcore mode has no part here. */
#define free lane_free
#include "../../../tasks/task_content.c"
#define rcheevos_load shipping_rcheevos_load
#define rcheevos_pause_hardcore shipping_rcheevos_pause_hardcore
#include "../../../cheevos/cheevos.c"
#undef rcheevos_load
#undef rcheevos_pause_hardcore
#undef free

#define ROM_SIZE (2 * CONTENT_LEND_STEP + 4321) /* three steps */
#define SAVE_GEN 7

static unsigned failures;
#define CHECK(cond, what) \
   do { \
      if (!(cond)) \
      { \
         printf("[FAIL] %s: %s\n", lane, what); \
         failures++; \
      } \
   } while (0)

static content_state_t content_st;
static runloop_state_t runloop_st;
static settings_t settings;
static bool achievements;
static const char *lane = "";

/* The content's bytes: spoiled by the first free, kept until the lane's
 * end so that a later one is counted too */
static uint8_t *rom;
static size_t rom_size;
static retro_atomic_int_t rom_frees;

static unsigned crc_calls;
static unsigned crc_gen;
static uint32_t crc_got;

static void lane_free(void *p)
{
   if (!p || p != rom)
      free(p);
   else if (retro_atomic_fetch_add_int(&rom_frees, 1) == 0)
      memset(rom, 0xDD, rom_size < ROM_SIZE ? rom_size : ROM_SIZE);
}

static int frees(void) { return retro_atomic_load_acquire_int(&rom_frees); }

/* As the shipping one leaves it with a load under way */
bool rcheevos_load(const void *data)
{
   const struct retro_game_info *info = (const struct retro_game_info*)data;
#ifdef HAVE_THREADS
   retro_atomic_inc_int(&rcheevos_locals.load_generation);
#endif
   if (!rcheevos_locals.hash_data_owned)
      rcheevos_locals.hash_data    = NULL;
   if (!achievements)
      return false;
   rcheevos_locals.hash_data       = (void*)info->data;
#ifndef HAVE_THREADS
   rcheevos_locals.hash_pending    = true;
#endif
   return true;
}

/* The load callback has run; the next frame lets go of the data */
static void hasher_done(void)
{
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&rcheevos_locals.hash_done_generation,
         retro_atomic_load_acquire_int(&rcheevos_locals.load_generation));
#else
   rcheevos_locals.hash_pending = false;
#endif
   rcheevos_idle();
}

/* For the next console, when the server does not know the first hash */
static bool hasher_reads(uint32_t crc)
{
   return rcheevos_locals.hash_data
      && encoding_crc32(0, (const uint8_t*)rcheevos_locals.hash_data,
            rom_size) == crc;
}

/* What the frontend supplies */
content_state_t *content_state_get_ptr(void) { return &content_st; }
runloop_state_t *runloop_state_get_ptr(void) { return &runloop_st; }
settings_t *config_get_ptr(void) { return &settings; }
const char *path_get(enum rarch_path_type type)
{ return type == RARCH_PATH_CONTENT ? "game.sfc" : ""; }
bool path_is_empty(enum rarch_path_type type) { return !*path_get(type); }
struct subsystem_paths *path_get_subsystem_list(void) { return NULL; }
bool core_load_game(retro_ctx_load_content_info_t *info)
{ return info->info && info->info->data == rom; }
enum rarch_content_type path_is_media_type(const char *path)
{ (void)path; return RARCH_CONTENT_NONE; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
void runloop_frame_work_set(uint32_t bit, bool set) { (void)bit; (void)set; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
int rc_client_is_game_loaded(const rc_client_t *client) { (void)client; return 0; }
void rc_client_unload_game(rc_client_t *client) { (void)client; }
void rc_client_idle(rc_client_t *client) { (void)client; }
void rc_client_destroy(rc_client_t *client) { (void)client; }
void rc_libretro_memory_destroy(rc_libretro_memory_regions_t *regions)
{ (void)regions; }
void event_save_records_crc(uint32_t crc, unsigned gen)
{
   crc_calls++;
   crc_got = crc;
   crc_gen = gen;
}

/* Nothing here reaches these */
#define NOT_REACHED() (fprintf(stderr, "not reached: %s\n", __func__), abort())
const struct retro_subsystem_info *libretro_find_subsystem_info(
      const struct retro_subsystem_info *info, unsigned num_info,
      const char *ident)
{ (void)info; (void)num_info; (void)ident; NOT_REACHED(); return NULL; }
void rcheevos_pause_hardcore(void) { NOT_REACHED(); }

/* Loads @size bytes as the core's one file, and returns their CRC */
static uint32_t load(const char *name, size_t size, bool with_achievements)
{
   size_t i;
   uint32_t crc;
   content_information_ctx_t ctx;
   struct content_load_paths paths;
   struct content_load_path local[4]   = {{0}};
   struct content_deferred_menu_load *d;
   enum msg_hash_enums why             = MSG_UNKNOWN;
   char *why_string                    = NULL;

   lane         = name;
   achievements = with_achievements;
   crc_calls    = 0;
   rom_size     = size;
   retro_atomic_int_init(&rom_frees, 0);
   if (!(rom = (uint8_t*)calloc(1, size)))
      abort();
   for (i = 0; i < size && i < ROM_SIZE; i++)
      rom[i] = (uint8_t)(i * 7 + (i >> 11));
   crc = encoding_crc32(0, rom, size);

   /* read ahead of the load, so that it needs no file */
   if (!(d = (struct content_deferred_menu_load*)calloc(1, sizeof(*d))))
      abort();
   d->fullpath               = (char*)"game.sfc";
   d->data                   = rom;
   d->size                   = size;
   content_st.prefetch[0]    = d;
   content_st.prefetch_count = 1;
   paths.elems               = local;
   paths.size                = 0;
   paths.cap                 = sizeof(local) / sizeof(local[0]);
   memset(&ctx, 0, sizeof(ctx));
   CHECK(content_file_init(&ctx, &content_st, &paths, &why, &why_string),
         "the content did not load");
   /* The load takes the entry and frees it */
   CHECK(!content_st.prefetch[0], "the load did not take the read-ahead");
   free(content_st.prefetch[0]);
   content_st.prefetch[0]    = NULL;
   content_st.prefetch_count = 0;
   for (i = 0; i < paths.size; i++)
      free(paths.elems[i].replacement);
   if (paths.elems != local)
      free(paths.elems);
   CHECK(rcheevos_locals.hash_data_owned == with_achievements,
         with_achievements ? "the hasher did not take the content"
                           : "taken with achievements off");
   CHECK(!frees(), "freed by the load");
   return crc;
}

static void close_content(void)
{
   rcheevos_unload();
   content_deinit();
}

static void check_crc(uint32_t crc)
{
   CHECK(crc_calls == 1 && crc_gen == SAVE_GEN, "no content CRC");
   CHECK(crc_got == crc, "the content CRC is of freed memory");
}

static void finish(void)
{
   unsigned had = failures;
   CHECK(frees() == 1, frees() ? "the content was freed twice"
                               : "the content was not freed");
   CHECK(!rcheevos_locals.hash_data && !rcheevos_locals.hash_data_owned,
         "the hasher still has the content");
   free(rom);
   rom = NULL;
   if (failures == had)
      printf("[done] %s\n", lane);
}

static void lane_achievements_off(void)
{
   uint32_t crc = load("achievements off", ROM_SIZE, false);
   task_push_save_crc(content_lend_take(), SAVE_GEN);
   task_queue_wait(NULL, NULL);
   check_crc(crc);
   close_content();
   finish();
}

static void lane_hasher_first(void)
{
   uint32_t crc = load("hasher done first", ROM_SIZE, true);
   task_push_save_crc(content_lend_take(), SAVE_GEN);
   task_queue_check();
   hasher_done();
   CHECK(!crc_calls && !frees(), "freed while the CRC task reads it");
   task_queue_wait(NULL, NULL);
   check_crc(crc);
   CHECK(frees() == 1, "kept after both were done");
   close_content();
   finish();
}

static void lane_crc_first(void)
{
   uint32_t crc = load("CRC done first", ROM_SIZE, true);
   task_push_save_crc(content_lend_take(), SAVE_GEN);
   task_queue_wait(NULL, NULL);
   check_crc(crc);
   CHECK(!frees() && hasher_reads(crc), "freed while the hasher reads it");
   hasher_done();
   CHECK(frees() == 1, "kept after both were done");
   close_content();
   finish();
}

static void lane_close_early(void)
{
   uint32_t crc = load("closed while both read", ROM_SIZE, true);
   task_push_save_crc(content_lend_take(), SAVE_GEN);
   task_queue_check();
   close_content();
   CHECK(!frees(), "freed while the CRC task reads it");
   task_queue_wait(NULL, NULL);
   check_crc(crc);
   finish();
}

static void lane_not_borrowed(void)
{
   uint32_t crc = load("no CRC wanted", ROM_SIZE, true);
   content_lend_return(content_lend_take());
   CHECK(!frees() && hasher_reads(crc), "freed while the hasher reads it");
   close_content();
   finish();

   crc = load("closed before the CRC", ROM_SIZE, true);
   CHECK(hasher_reads(crc), "freed while the hasher reads it");
   close_content();
   finish();
}

static void lane_not_lent(void)
{
   load("too large to lend", (size_t)CONTENT_LEND_MAX + 1, true);
   CHECK(!content_lend_take(), "lent");
   hasher_done();
   CHECK(frees() == 1, "kept after the hasher was done");
   close_content();
   finish();
}

#ifdef HAVE_THREADS
/* The last of the two to finish is either thread */
static void lane_threaded(void)
{
   unsigned i;
   task_queue_deinit();
   task_queue_init(true, NULL);
   for (i = 0; i < 20; i++)
   {
      uint32_t crc = load("CRC on the task thread", ROM_SIZE, true);
      task_push_save_crc(content_lend_take(), SAVE_GEN);
      if (i & 1)
         hasher_done();
      else
         rcheevos_unload();
      task_queue_wait(NULL, NULL);
      check_crc(crc);
      close_content();
      finish();
   }
}
#endif

int main(void)
{
   task_queue_init(false, NULL);
   lane_achievements_off();
   lane_hasher_first();
   lane_crc_first();
   lane_close_early();
   lane_not_borrowed();
   lane_not_lent();
#ifdef HAVE_THREADS
   lane_threaded();
#endif
   task_queue_deinit();
   if (failures)
      printf("content_lend_test: %u failed\n", failures);
   else
      puts("content_lend_test: pass");
   return failures ? 1 : 0;
}
