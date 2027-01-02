/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (save_state_io_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Regression oracle for tasks/task_save.c's file I/O.
 *
 * The unit under test is the shipping tasks/task_save.c translation
 * unit, compiled from the tree, driven through the real task queue
 * against a stub frontend.  The core, the settings and the clock are
 * the test's; everything on the I/O path - task_save_handler,
 * task_load_handler, the rastate writer and the rastate block walker,
 * file streams and the VFS - is production code.
 *
 * Why these properties
 * --------------------
 * The save and load handlers used to transfer exactly one
 * SAVE_STATE_CHUNK per queue tick.  That made throughput a function
 * of the tick rate rather than of the device: SAVE_STATE_CHUNK *
 * 60Hz is about 6 MB/s no matter what the storage can do, so a 16 MB
 * state took 164 ticks - 2.7 seconds at 60Hz - while spending 99.6%
 * of each frame idle (one 100 KB write measures ~62us of a 16667us
 * frame on NVMe).  A tick is now bounded by a wall-clock budget and
 * transfers as many quanta as fit in it.
 *
 * A time budget is only an improvement if it cannot be worse than
 * the fixed count it replaced, so that is asserted directly rather
 * than argued: with a clock that consumes the whole budget on its
 * first observation, the handler must still transfer exactly one
 * quantum per tick and still produce a correct file.  That is the old
 * behaviour, reached through the new code, and it is what a device
 * slow enough to blow the budget on a single write will see.
 *
 * The rest are correctness properties the throughput work must not
 * be allowed to trade away, and three bugs the audit turned up:
 *
 *  - A truncated state file overread the buffer.  The block walker's
 *    loop bound was 'input < stop', so it could enter the body with
 *    one byte left and then read the block length out of input[4..7]
 *    - six bytes past the end.  ASan reports it for any state
 *    truncated to 9..15 bytes.  content_deserialize_state had the
 *    same shape one level up: it reads seven bytes for the magic and
 *    input[7] for the version with no length check at all.
 *    Savestates are shared, synced and recovered off failing media,
 *    and the load handler's own short-read path produces exactly this
 *    buffer, so this is a file-format parser being handed hostile
 *    input.
 *
 *  - A block's declared 32-bit length was never checked against the
 *    bytes actually remaining, and was then passed to core_unserialize
 *    as the size of the buffer at that offset.
 *
 *  - A failed core_serialize left state->data NULL and state->size 0,
 *    at which point every test in the handler read as success
 *    (remaining == 0 == written, written == size) and the task
 *    reported a COMPLETED save.  The file had already been opened and
 *    truncated, so the slot was left holding zero bytes and the user
 *    was told the save succeeded.
 *
 *  - A failed open was a bare return: not errored, not finished.  The
 *    queue re-entered the task on the next tick and it retried the
 *    open forever.  Save tasks are TASK_TYPE_BLOCKING, so that one
 *    task wedged every other blocking task for the rest of the
 *    session.
 *
 * What this test does NOT assert
 * ------------------------------
 * Little about compressed (rzip) states: HAVE_COMPRESSION is off for
 * the default binary, so the uncompressed file path is the one
 * under test.  The RZIP=1 build turns it on, runs every lane through
 * rzip with compression off, and adds the one that needs it (13).
 * Nothing about cheevos or replay blocks, which are compiled out.
 *
 * The clock
 * ---------
 * cpu_features_get_time_usec() is provided here rather than linked
 * from features_cpu.c, and advances a fixed step per observation.
 * That is what makes the budget assertable: step 0 means the budget
 * never expires (one tick for the whole transfer), step >=
 * SAVE_STATE_TICK_BUDGET_US means it expires on first observation
 * (one quantum per tick).  Both are exact, and neither depends on how
 * many times anything else reads the clock, because extra reads can
 * only advance it further.
 *
 * The two lanes
 * -------------
 * The threaded queue is a lane of this binary rather than a separate
 * one.  The pacing protocol is identical with and without
 * HAVE_THREADS - the locks only serialise it - so every tick-count
 * assertion belongs to the default lane, which initialises the queue
 * unthreaded and is therefore exactly reproducible.  What the "conc"
 * lane adds is a target for TSan: under a threaded queue the transfer
 * loop this change rewrote runs on the worker while
 * content_deserialize_state and the undo bookkeeping run on whichever
 * thread calls task_queue_check(), and the question worth asking of a
 * loop that newly carries a deadline across iterations is whether any
 * of it ended up shared.
 *
 * Build:  make            (SANITIZER=address,undefined, or
 *                          SANITIZER=thread, for a checked run)
 * Run:    ./save_state_io_test        default lane
 *         ./save_state_io_test conc   threaded queue
 *         make sweep                  both lanes under all three
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>
#include <stdarg.h>
#include <compat/strl.h>

#include <retro_common_api.h>
#include <queues/message_queue.h>
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#include <retro_timers.h>
#include <retro_dirent.h>
#include <file/file_path.h>
#include <vfs/vfs_implementation.h>
#include <time.h>
#include <utime.h>

#include "../../../content.h"
#include "../../../command.h"
#include "../../../paths.h"
#include "../../../configuration.h"
#include "../../../runloop.h"
#include "../../../core.h"
#include "../../../msg_hash.h"
#include "../../../gfx/video_driver.h"
#include "../../../core_session.h"
#include "../../../input/input_driver.h"
#include "../../../cheevos/cheevos.h"

/* Must match tasks/task_save.c.  Duplicated rather than exported: the
 * constants are an implementation detail of the handler and a test
 * that forced them into a header would be asserting against its own
 * mirror.  A drift here shows up as a failing tick-count assertion,
 * which is the intended way to find out. */
#define TEST_SAVE_STATE_CHUNK        (100 * 1024)
#define TEST_TICK_BUDGET_US          2000

static int failures = 0;

static void ok(const char *what)   { printf("[ok]   %s\n", what); }
static void fail(const char *what) { printf("[FAIL] %s\n", what); failures = 1; }

static void okf(int cond, const char *what)
{
   if (cond) ok(what); else fail(what);
}

/* -----------------------------------------------------------------
 * Deterministic clock
 * ----------------------------------------------------------------- */
static uint64_t clock_now  = 1000000;
static uint64_t clock_step = 0;

retro_time_t cpu_features_get_time_usec(void)
{
   /* Atomic: with a task parked, the worker's queue reads the clock
    * while this thread's gather may too. */
   return (retro_time_t)__atomic_fetch_add(&clock_now,
         __atomic_load_n(&clock_step, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
}

#ifdef HAVE_COMPRESSION
/* rzip sizes its chunk compressor's pool from this; the rest of
 * features_cpu.c is not linked, the clock above being the test's */
unsigned cpu_features_get_core_amount(void) { return 2; }
uint64_t cpu_features_get(void) { return 0; }
#endif

/* -----------------------------------------------------------------
 * Stub core
 * ----------------------------------------------------------------- */
static size_t   core_len       = 0;
static uint8_t *core_mem       = NULL;
static int      core_ser_fails = 0;

static void core_fill(size_t n)
{
   size_t i;
   free(core_mem);
   core_len = n;
   core_mem = n ? (uint8_t*)malloc(n) : NULL;
   for (i = 0; i < n; i++)
      core_mem[i] = (uint8_t)(i * 31u + 7u);
}

/* how often the core is asked for its state's size */
static unsigned core_size_calls;
size_t core_serialize_size(void) { core_size_calls++; return core_len; }

/* Counting allocator, for the one property here that cannot be seen
 * any other way.
 *
 * The undo snapshot keeps its allocation between captures instead of
 * freeing and remallocing it.  Pointer identity cannot observe that:
 * a state-sized block goes to mmap, munmap on free hands the region
 * back, and the next request of the same size is usually handed the
 * same address - so a run of captures looks identical whether the
 * buffer was reused or reallocated, while the page faults that make
 * it expensive are only paid in one of them.  Counting the calls is
 * the discriminator.
 *
 * Only state-sized requests are counted, so the frontend's small
 * incidental allocations (task structs, titles, paths) do not drown
 * the signal.  Linked with -Wl,--wrap so this sees the calls made by
 * the unit under test, not just by this file; under a sanitizer
 * __real_malloc resolves to the sanitizer's allocator, which is what
 * we want - the count is of calls, not of pages. */
#define BIG_ALLOC_BYTES (64 * 1024)

static int big_allocs     = 0;
static size_t alloc_count_min;
/* Refuse the combined task and path-carrying state allocation once. */
static int alloc_fail_at_push = 0;

static size_t refused_state_size;
static bool count_sram_allocs;
static unsigned sram_allocs;

extern retro_task_t *__real_task_init_with_state(size_t size);

retro_task_t *__wrap_task_init_with_state(size_t size)
{
   if (alloc_fail_at_push)
   {
      alloc_fail_at_push = 0;
      refused_state_size = size;
      return NULL;
   }
   return __real_task_init_with_state(size);
}

extern void *__real_malloc(size_t n);

void *__wrap_malloc(size_t n)
{
   if (count_sram_allocs)
      sram_allocs++;
   if (alloc_count_min && n >= alloc_count_min)
      big_allocs++;
   return __real_malloc(n);
}

static void alloc_count_begin(size_t minimum)
{
   big_allocs      = 0;
   alloc_count_min = minimum;
}

static void alloc_count_end(void) { alloc_count_min = 0; }

/* While set, every calloc() of a path-carrying size fails: what a
 * save or load task allocating its result when it finishes would ask
 * for.  The task's own state is allocated when it is pushed, before
 * this is set. */
static int calloc_fail_big = 0;

extern void *__real_calloc(size_t n, size_t size);

void *__wrap_calloc(size_t n, size_t size)
{
   if (count_sram_allocs)
      sram_allocs++;
   if (calloc_fail_big && size && n >= PATH_MAX_LENGTH / size)
      return NULL;
   return __real_calloc(n, size);
}

static int ser_dest_calls = 0;

static void ser_dest_reset(void) { ser_dest_calls = 0; }
static void ser_dest_note(void *p) { (void)p; ser_dest_calls++; }

static unsigned core_ser_calls;
static unsigned core0_unser;

bool core_serialize(retro_ctx_serialize_info_t *info)
{
   core_ser_calls++;
   if (core_ser_fails || !info || info->size < core_len)
      return false;
   ser_dest_note((void*)info->data);
   memcpy((void*)info->data, core_mem, core_len);
   return true;
}

/* A state load can replace both the address and the size of SRAM. */
static bool sram_fixture;
static unsigned sram_bank;
static bool extra_region;
static uint8_t large_region[2][8192];
static uint8_t sram_bytes[2][2][8];

bool core_unserialize(retro_ctx_serialize_info_t *info)
{
   const uint8_t   *src;
   volatile uint8_t sink = 0;
   size_t           i;

   if (!info)
      return false;
   if (!(src = (const uint8_t*)(info->data_const
               ? info->data_const : info->data)))
      return false;

   /* Read every byte the caller says the buffer holds, before
    * deciding whether the size is one this core likes.  That is what
    * a real core does, and it is the entire hazard in an unchecked
    * block length: task_save.c hands core_unserialize a size taken
    * verbatim from the file.  Touching the bytes here is what makes
    * ASan - rather than this stub's own opinion of the size - the
    * thing that catches a block that declares more than the state
    * contains.  A stub that checked the size first would report the
    * over-long block as refused while the read never happened, and
    * would pass against the unfixed walker. */
   for (i = 0; i < info->size; i++)
      sink ^= src[i];
   (void)sink;

   if (info->size != core_len)
      return false;
   if (sram_fixture)
      sram_bank = 1;
   memcpy(core_mem, src, core_len);
   core0_unser++;
   return true;
}

static int savestate_context;
static int savestate_context_told = -1;
int core_savestate_context(bool special) { (void)special; return savestate_context; }
void core_savestate_context_force(int context)
{
   if (context >= 0)
      savestate_context_told = context;
}

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   if (info) { info->data = NULL; info->size = 0; }
   return false;
}

bool core_get_memory_console(unsigned console,
      retro_ctx_memory_info_t *info)
{
   if (sram_fixture && console < 2 && info->id == 16 + console)
   {
      info->data = sram_bytes[sram_bank][console];
      info->size = sram_bank ? 4 : 8;
      return true;
   }
   if (extra_region && !console && info->id == 18)
   {
      info->data = large_region[sram_bank];
      info->size = sizeof(large_region[0]);
      return true;
   }
   return core_get_memory(info);
}

/* Consoles 1 and 2 of a session of session_pending consoles, answered
 * as core_session.c answers them */
/* core_session.h reads the count itself */
#define session_pending core_session_count
static size_t        session_len[3]        = { 0, 16, 24 };
static const uint8_t session_fill[3]       = { 0, 0xA1, 0xA2 };
static unsigned      session_ser[3];
static unsigned      session_unser[3];
/* Where each console's last accepted state call pointed */
static uintptr_t     session_ser_at[3];
static uintptr_t     session_unser_at[3];

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
unsigned core_session_count;
#endif

/* runahead.c's: no managed serialization lifetime here */
bool serialization_lifetime_active(void) { return false; }

size_t core_session_serialize_size(unsigned console)
{
   if (!console || console >= session_pending || console >= 3)
      return 0;
   return session_len[console];
}

bool core_session_serialize(unsigned console, void *data, size_t len)
{
   size_t _len = core_session_serialize_size(console);
   if (!_len || len < _len)
      return false;
   memset(data, session_fill[console], _len);
   session_ser[console]++;
   session_ser_at[console] = (uintptr_t)data;
   return true;
}

bool core_session_unserialize(unsigned console, const void *data,
      size_t len)
{
   const uint8_t *p = (const uint8_t*)data;
   size_t i;
   if (!len || len != core_session_serialize_size(console))
      return false;
   for (i = 0; i < len; i++)
      if (p[i] != session_fill[console])
         return false;
   session_unser[console]++;
   session_unser_at[console] = (uintptr_t)data;
   return true;
}

bool core_info_current_supports_savestate(void) { return true; }

/* -----------------------------------------------------------------
 * Stub frontend
 * ----------------------------------------------------------------- */
static settings_t           stub_settings;
static runloop_state_t      stub_runloop;
static video_driver_state_t stub_video;

settings_t *config_get_ptr(void) { return &stub_settings; }
runloop_state_t *runloop_state_get_ptr(void) { return &stub_runloop; }
video_driver_state_t *video_state_get_ptr(void) { return &stub_video; }
bool video_driver_cached_frame_is_hw_render(void) { return false; }
size_t savefile_count_console(unsigned console)
{
   if (extra_region && !console)
      return 2;
   return sram_fixture && console < 2 ? 1 : 0;
}
unsigned savefile_memory_type(unsigned console, size_t index)
{
   return index ? 18 : 16 + console;
}
bool audio_driver_jump_fade_begin(void) { return false; }
void audio_driver_jump_fade_end(bool ramped) { (void)ramped; }

void runloop_savestate_files_changed(void) { }

bool runloop_get_savestate_path(char *path, size_t len, int slot)
{
   if (slot < 0)
      snprintf(path, len, "save_state_io_test.state.auto");
   else
      snprintf(path, len, "save_state_io_test_%d.state", slot);
   return true;
}

size_t runloop_savestate_name_slot_path(char *s, size_t len,
      const char *name, int slot)
{
   return (size_t)(slot > 0 ? snprintf(s, len, "%s%d", name, slot)
         : snprintf(s, len, "%s%s", name, slot < 0 ? ".auto" : ""));
}

/* The last slot with a state, as the listing of the share has it */
static unsigned last_slot;
static char last_slot_of[256];
unsigned command_event_last_state_slot(const char *state_path,
      bool show_hidden_files, unsigned savestate_max_keep, int state_slot)
{
   (void)show_hidden_files; (void)savestate_max_keep; (void)state_slot;
   strlcpy(last_slot_of, state_path, sizeof(last_slot_of));
   return last_slot;
}

const char *path_get(enum rarch_path_type type) { (void)type; return ""; }

/* file_path_special.c's, with a plainer name */
bool fill_pathname_local_note(char *s, size_t len, const char *config,
      const char *dir, const char *path, const char *ext)
{
   unsigned sum = 0;
   (void)config;
   for (; *path; path++)
      sum = sum * 31 + (unsigned char)*path;
   return snprintf(s, len, "sst_kept/%s/%u%s", dir, sum, ext) > 0;
}

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   if (msg == MSG_SAVED_STATE_TO_SLOT)
      return "saved state %d";
   return "state message";
}

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
static unsigned load_errors;
void RARCH_ERR(const char *fmt, ...)
{
   if (strcmp(fmt, "[State] %s \"%s\".\n") == 0)
      load_errors++;
}

/* What the user is told beside the tasks' own titles */
static unsigned osd_errors;
void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon;
   if (category == MESSAGE_QUEUE_CATEGORY_ERROR)
      osd_errors++;
}

static unsigned thumbnails;
bool take_screenshot(const char *screenshot_dir, const char *path,
      bool silence, bool has_valid_framebuffer, bool fullpath,
      bool use_thread)
{
   (void)screenshot_dir; (void)path; (void)silence;
   (void)has_valid_framebuffer; (void)fullpath; (void)use_thread;
   thumbnails++;
   return true;
}

static void msg_push_stub(retro_task_t *task, const char *msg,
      unsigned prio, unsigned dur, bool flush)
{
   (void)task; (void)msg; (void)prio; (void)dur; (void)flush;
}

/* Distinct push-time bytes, changed before the first worker tick. */
static input_driver_state_t movie_input;
static size_t movie_len, achievements_len;
static uint8_t capture_byte;

input_driver_state_t *input_state_get_ptr(void) { return &movie_input; }
bool movie_stop(input_driver_state_t *st) { (void)st; return true; }
size_t replay_get_serialize_size(input_driver_state_t *st)
{
   (void)st;
   return movie_len;
}

bool replay_get_serialized_data(input_driver_state_t *st, void *data)
{
   (void)st;
   memset(data, capture_byte, movie_len);
   return true;
}

bool replay_set_serialized_data(input_driver_state_t *st, void *data, size_t len)
{
   (void)st;
   (void)data;
   (void)len;
   return true;
}

bool rcheevos_hardcore_active(void) { return false; }
size_t rcheevos_get_serialize_size(void) { return achievements_len; }
bool rcheevos_get_serialized_data(void *data)
{
   memset(data, capture_byte + 1, achievements_len);
   return true;
}

bool rcheevos_set_serialized_data(const void *data, size_t len)
{
   (void)data;
   (void)len;
   return true;
}

static void frontend_reset(void)
{
   memset(&stub_settings, 0, sizeof(stub_settings));
   memset(&stub_runloop,  0, sizeof(stub_runloop));
   memset(&stub_video,    0, sizeof(stub_video));
   stub_video.frame_count      = 1000;   /* past the readiness gate */
   stub_settings.ints.state_slot = 3;
   core_ser_fails              = 0;
   clock_now                   = 1000000;
   clock_step                  = 0;
}

/* -----------------------------------------------------------------
 * Queue driving
 * ----------------------------------------------------------------- */
static bool any_task(retro_task_t *t, void *ud)
{
   (void)t; (void)ud;
   return true;
}

static bool queue_busy(void)
{
   task_finder_data_t fd;
   fd.func     = any_task;
   fd.userdata = NULL;
   return task_queue_find(&fd);
}

/* Ticks the queue until it drains or 'limit' is reached.  Returns the
 * tick count; reaching 'limit' with the queue still busy is itself a
 * finding (a task that never terminates), so callers check for it. */
static int pump(int limit)
{
   int ticks = 0;
   while (ticks < limit)
   {
      task_queue_check();
      ticks++;
      if (!queue_busy())
         break;
   }
   return ticks;
}

static long file_size(const char *p)
{
   RFILE *f = filestream_open(p, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   int64_t n;
   if (!f)
      return -1;
   n = filestream_get_size(f);
   filestream_close(f);
   return (long)n;
}

/* -----------------------------------------------------------------
 * 1. A budget that never expires transfers the whole state in one
 *    tick - the point of the change.
 * ----------------------------------------------------------------- */
static void test_budget_unlimited(void)
{
   const char *path = "sst_budget_full.state";
   size_t sz        = 64 * TEST_SAVE_STATE_CHUNK;   /* 6.25 MB */
   int ticks;

   frontend_reset();
   core_fill(sz);
   filestream_delete(path);
   clock_step = 0;   /* clock never advances: budget never expires */

   content_save_state(path, true);
   ticks = pump(1000);

   okf(ticks == 1,
       "unexpired budget writes a 64-quantum state in a single tick");
   if (ticks != 1)
      printf("       (took %d ticks)\n", ticks);

   okf(file_size(path) == (long)content_get_serialized_size(),
       "budgeted write produces a full-length file");

   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * 2. A budget that expires on first observation degrades to exactly
 *    one quantum per tick.  This is the no-worst-case-regression
 *    property: it is the behaviour the handler had before the budget
 *    existed, and it is what the slowest supported storage gets.
 * ----------------------------------------------------------------- */
static void test_budget_exhausted(void)
{
   const char *path = "sst_budget_none.state";
   size_t quanta    = 12;
   size_t sz        = quanta * TEST_SAVE_STATE_CHUNK;
   size_t total;
   int    ticks, expect;

   frontend_reset();
   core_fill(sz);
   filestream_delete(path);
   /* One observation spends the entire budget. */
   clock_step = TEST_TICK_BUDGET_US;

   total  = content_get_serialized_size();
   expect = (int)((total + TEST_SAVE_STATE_CHUNK - 1)
                  / TEST_SAVE_STATE_CHUNK);

   content_save_state(path, true);
   ticks = pump(1000);

   okf(ticks == expect,
       "exhausted budget falls back to exactly one quantum per tick");
   if (ticks != expect)
      printf("       (expected %d ticks, took %d)\n", expect, ticks);

   okf(file_size(path) == (long)total,
       "one-quantum-per-tick path still writes the whole file");

   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * 3. Round-trip under both pacings.  Throughput work that corrupts
 *    the payload is worse than the slow path it replaced.
 * ----------------------------------------------------------------- */
static void test_roundtrip(uint64_t step, const char *label)
{
   const char *path = "sst_roundtrip.state";
   size_t sz        = 7 * TEST_SAVE_STATE_CHUNK + 1234; /* unaligned tail */
   uint8_t *expect;

   frontend_reset();
   core_fill(sz);
   expect = (uint8_t*)malloc(sz);
   memcpy(expect, core_mem, sz);
   filestream_delete(path);
   clock_step = step;

   content_save_state(path, true);
   pump(1000);

   /* Refill the core with a different pattern so a load that does
    * nothing at all cannot pass. */
   memset(core_mem, 0xA5, sz);

   content_load_state(path, false, false);
   pump(1000);

   okf(memcmp(expect, core_mem, sz) == 0, label);

   free(expect);
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * 4. A failed serialize must fail the task and must not leave a
 *    zero-byte file in the slot.
 * ----------------------------------------------------------------- */
static void test_serialize_failure(void)
{
   const char *path = "sst_serfail.state";
   int ticks;

   frontend_reset();
   core_fill(256 * 1024);
   filestream_delete(path);

   /* Defer serialization into the handler, then refuse it there. */
   set_save_state_in_background(true);
   core_ser_fails = 1;

   content_save_state(path, true);
   ticks = pump(1000);

   core_ser_fails = 0;
   set_save_state_in_background(false);

   okf(ticks < 1000, "failed serialize terminates the save task");
   okf(file_size(path) < 0,
       "failed serialize leaves no file (not a zero-byte one)");
   if (file_size(path) == 0)
      printf("       (a zero-byte state file was left in the slot)\n");

   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * A save is written beside its slot and moved in only once whole: a
 * save that fails over an existing state leaves that state as it was,
 * and none leaves its temporary file behind.
 * ----------------------------------------------------------------- */
static bool tmp_exists(const char *path)
{
   char tmp[256];
   snprintf(tmp, sizeof(tmp), "%s.tmp", path);
   return file_size(tmp) >= 0;
}

/* The slot no longer holds @old: a write into it has begun. */
static bool written_into(const char *path, const void *old, int64_t n_old)
{
   void   *now = NULL;
   int64_t n   = 0;
   bool    changed;
   if (!filestream_read_file(path, &now, &n))
      return true;
   changed = n != n_old || memcmp(now, old, (size_t)n_old);
   free(now);
   return changed;
}

static void test_failed_save_keeps_old(void)
{
   const char *path = "sst_keep.state";
   size_t   sz      = 12 * TEST_SAVE_STATE_CHUNK;
   void    *before  = NULL, *after = NULL;
   int64_t  n_before = 0, n_after = 0;

   frontend_reset();
   core_fill(sz);
   filestream_delete(path);
   content_save_state(path, true);
   pump(1000);
   okf(!tmp_exists(path), "a save leaves nothing beside its slot");
   if (!filestream_read_file(path, &before, &n_before))
      n_before = -1;

   /* A quantum a tick, cancelled two ticks into the write: whatever
    * the save does first (keeping the old state for undo), the write
    * has begun once the slot is open, beside it or in it. */
   memset(core_mem, 0x5A, sz);
   clock_step = TEST_TICK_BUDGET_US;
   content_save_state(path, true);
   {
      int i;
      for (i = 0; i < 1000 && !tmp_exists(path) && !written_into(path, before, n_before); i++)
         task_queue_check();
   }
   task_queue_check();
   task_queue_check();
   task_queue_reset();
   pump(1000);
   clock_step = 0;

   if (!filestream_read_file(path, &after, &n_after))
      n_after = -2;
   okf(n_before > 0 && n_after == n_before && !memcmp(before, after, (size_t)n_before),
       "a save cancelled part-way over a state leaves that state as it was");
   okf(!tmp_exists(path), "a cancelled save leaves nothing beside its slot");

   free(before);
   free(after);
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * A background save defers only the core's serialize to the handler
 * - that deferral is the whole point of the core's
 * SET_SAVE_STATE_IN_BACKGROUND request - and a foreground save pays
 * it at push. Where the serialize runs is the contract the thread
 * audit holds from the other side: the handler's path reads no live
 * frontend state, so the core call is the only work left in it.
 * ----------------------------------------------------------------- */
static void test_background_serialize_timing(void)
{
   const char *path = "sst_bg_timing.state";
   unsigned before;

   frontend_reset();
   core_fill(128 * 1024);
   filestream_delete(path);

   set_save_state_in_background(true);
   before = core_ser_calls;
   content_save_state(path, true);
   okf(core_ser_calls == before,
       "a background push serializes nothing at push");
   pump(1000);
   okf(core_ser_calls == before + 1,
       "the handler serializes the core exactly once");
   okf(file_size(path) > 0, "and the state landed");
   set_save_state_in_background(false);
   filestream_delete(path);

   before = core_ser_calls;
   content_save_state(path, true);
   okf(core_ser_calls == before + 1,
       "a foreground push serializes at push");
   pump(1000);
   okf(core_ser_calls == before + 1,
       "and the handler only writes what the push made");
   filestream_delete(path);
}

/* Without its folder, a state is kept aside: see test_kept_states_drive() */
static void drop_kept(const char *path)
{
   char kept[256];
   fill_pathname_local_note(kept, sizeof(kept) - 4, "", "states_unsaved",
         path, ".state");
   filestream_delete(kept);
   strlcat(kept, ".txt", sizeof(kept));
   filestream_delete(kept);
}

/* -----------------------------------------------------------------
 * 5. A failed open must terminate the task, not retry forever.  Save
 *    tasks are blocking, so a task that never finishes takes the
 *    whole blocking queue with it.
 * ----------------------------------------------------------------- */
static void test_open_failure(void)
{
   /* A path whose parent directory does not exist: open fails and
    * will keep failing, which is the case the old bare-return
    * retried on every tick for the rest of the session. */
   const char *path = "sst_no_such_dir/deeper/still/x.state";
   int ticks;

   frontend_reset();
   core_fill(128 * 1024);

   content_save_state(path, true);
   ticks = pump(500);

   okf(ticks < 500, "failed open terminates the save task");
   if (ticks >= 500)
      printf("       (task still queued after 500 ticks - it is "
             "retrying the open, and it is blocking)\n");
   drop_kept(path);
}

/* -----------------------------------------------------------------
 * 6. Truncated state files.  Under ASan an overread aborts the
 *    process, so reaching the end of this function at all is half the
 *    assertion; the other half is that each truncation is rejected
 *    rather than accepted as a valid state.
 * ----------------------------------------------------------------- */
/* What a power loss leaves: the file empty, or zeros in the place of all
 * or the end of it. Not handed to the core, which takes them. */
static void test_ruined_state(void)
{
   static const char *path = "sst_ruined.state";
   const size_t sz = 3 * TEST_SAVE_STATE_CHUNK;
   size_t i, full;
   unsigned what;

   frontend_reset();
   core_fill(sz);
   full = content_get_serialized_size();
   filestream_delete(path);
   content_save_state(path, true);
   pump(1000);
   for (what = 0; what < 3; what++)
   {
      int untouched = 1;
      FILE *f       = fopen(path, what ? "rb+" : "wb");
      if (f && what)
      {
         size_t from = what == 1 ? full / 2 : 0;
         fseek(f, (long)from, SEEK_SET);
         for (i = from; i < full; i++)
            fputc(0, f);
      }
      if (f)
         fclose(f);
      if (!what)
      {
         okf(file_size(path) == 0, "the state is emptied");
      }
      memset(core_mem, 0x5A, sz);
      content_load_state(path, false, false);
      pump(1000);
      for (i = 0; i < sz; i++)
         if (core_mem[i] != 0x5A)
            untouched = 0;
      okf(untouched, what == 0 ? "an empty state is not loaded"
            : what == 1 ? "a state whose end is zeros is not loaded"
            : "a state of zeros is not loaded");
      if (!what)
      {
         filestream_delete(path);
         core_fill(sz);
         content_save_state(path, true);
         pump(1000);
      }
   }
   filestream_delete(path);
}

static void test_truncated_state(void)
{
   size_t   sz = 4096;
   size_t   full;
   uint8_t *good;
   size_t   cut;
   int      all_rejected = 1;

   frontend_reset();
   core_fill(sz);

   full = content_get_serialized_size();
   good = (uint8_t*)malloc(full);
   content_serialize_state_rewind(good, full);

   /* 0..16 spans: shorter than the magic, shorter than the version
    * byte, and the 9..15 range where the walker used to read a block
    * length that was not there. */
   for (cut = 0; cut <= 16 && cut < full; cut++)
   {
      uint8_t *slice = (uint8_t*)malloc(cut ? cut : 1);
      if (cut)
         memcpy(slice, good, cut);
      if (content_deserialize_state(slice, cut))
      {
         printf("       (a %zu-byte truncation was accepted)\n", cut);
         all_rejected = 0;
      }
      free(slice);
   }

   okf(all_rejected,
       "state files truncated to 0..16 bytes are rejected, not parsed");

   /* A well-formed header whose first block claims far more bytes
    * than the buffer holds.  Rejection must come from the extent
    * check, not from the core happening to dislike the size. */
   {
      uint8_t *evil = (uint8_t*)malloc(full);
      memcpy(evil, good, full);
      evil[8 + 4] = 0xFF;
      evil[8 + 5] = 0xFF;
      evil[8 + 6] = 0xFF;
      evil[8 + 7] = 0x0F;              /* ~256 MB in a 4 KB buffer */
      okf(!content_deserialize_state(evil, full),
          "a block longer than the buffer is refused");
      free(evil);
   }

   /* A length that overflows when aligned up to 8 on a 32-bit
    * size_t.  Must be refused by the extent check before the
    * alignment arithmetic runs. */
   {
      uint8_t *evil = (uint8_t*)malloc(full);
      memcpy(evil, good, full);
      evil[8 + 4] = 0xFF;
      evil[8 + 5] = 0xFF;
      evil[8 + 6] = 0xFF;
      evil[8 + 7] = 0xFF;              /* UINT32_MAX */
      okf(!content_deserialize_state(evil, full),
          "a block length of UINT32_MAX is refused before alignment");
      free(evil);
   }

   free(good);
}

/* -----------------------------------------------------------------
 * 7. A state file that is shorter than its own contents claim must
 *    fail the load, not half-apply it.
 * ----------------------------------------------------------------- */
static void test_short_file(void)
{
   const char *path = "sst_short.state";
   size_t sz        = 3 * TEST_SAVE_STATE_CHUNK;
   uint8_t *expect;
   RFILE *f;
   int64_t full;
   uint8_t *raw;

   frontend_reset();
   core_fill(sz);
   expect = (uint8_t*)malloc(sz);
   memcpy(expect, core_mem, sz);
   filestream_delete(path);

   content_save_state(path, true);
   pump(1000);

   /* Rewrite the file with its last quantum missing. */
   full = file_size(path);
   raw  = (uint8_t*)malloc((size_t)full);
   f    = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   filestream_read(f, raw, full);
   filestream_close(f);
   filestream_delete(path);
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   filestream_write(f, raw, full - TEST_SAVE_STATE_CHUNK);
   filestream_close(f);
   free(raw);

   memset(core_mem, 0x5A, sz);

   content_load_state(path, false, false);
   pump(1000);

   {
      size_t i;
      int untouched = 1;
      for (i = 0; i < sz; i++)
         if (core_mem[i] != 0x5A) { untouched = 0; break; }
      okf(untouched,
          "a truncated state file is refused, not partially applied");
   }

   free(expect);
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * 8. Mutual exclusion between save/load tasks.
 *
 *    Every task this file pushes is TASK_TYPE_BLOCKING, so the queue
 *    admits at most one of them at a time.  The rest are held behind
 *    it, in order, up to a bound, and refused past it.  Two of the
 *    fixes above rest on that rule and one of them is only severe
 *    because of it - a save task that retried a failed open forever
 *    did not merely fail to save, it held the single blocking slot for
 *    the rest of the session, so no state could be saved or loaded
 *    again without a restart.
 *
 *    The refusal path is also where task_push_save_state has to undo
 *    everything it built - the task, its title, the state struct, and
 *    the caller's serialized buffer, which it took ownership of.
 *    LeakSan is the assertion for that half; reaching the end of this
 *    function with the queue drained is the assertion for the rest.
 * ----------------------------------------------------------------- */
static void test_blocking_exclusion(void)
{
   const char *first  = "sst_excl_a.state";
   const char *second = "sst_excl_b.state";
   int         i, accepted;

   frontend_reset();
   core_fill(40 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(first);
   filestream_delete(second);

   /* One observation spends the budget, so the first save needs ~40
    * ticks and is still in flight for the whole of this test. */
   clock_step = TEST_TICK_BUDGET_US;

   content_save_state(first, true);
   task_queue_check();                 /* first save now running */

   okf(queue_busy(), "the first blocking task is running");

   /* Push several more while it runs.  The first few are held behind
    * it, the rest refused, and each refusal must free everything it
    * allocated. */
   for (i = 0, accepted = 0; i < 8; i++)
   {
      if (content_save_state(second, true))
         accepted++;
      task_queue_check();
   }

   okf(accepted > 0 && accepted < 8,
       "saves behind one in flight are held up to a bound, then refused");
   okf(file_size(second) == -1,
       "a held save waits for the one in flight");

   /* A load refused the same way leaves no load pending: left set, the
    * flag held a content close and a movie recording waiting forever on
    * a load that never comes. LeakSan covers what the refusal frees. */
   {
      const char *third = "sst_excl_c.state";
      FILE       *f     = fopen(third, "wb");
      bool        ok;
      if (f)
      {
         fputs("not a state, never read", f);
         fclose(f);
      }
      ok = content_load_state(third, false, false);
      okf(!ok, "a load is refused while the hold is full");
      okf(!content_load_state_in_progress(NULL),
          "the refused load is not left pending");
      filestream_delete(third);
   }

   pump(1000);

   okf(!queue_busy(), "the queue drains after the refusals");
   okf(file_size(first) == (long)content_get_serialized_size(),
       "the admitted save completes intact despite the refusals");
   okf(file_size(second) == (long)content_get_serialized_size(),
       "the held saves run once the first is through");

   filestream_delete(first);
   filestream_delete(second);
}

/* -----------------------------------------------------------------
 * The threaded lane.
 *
 * Under HAVE_THREADS the queue runs handlers on its worker thread and
 * retires them - callbacks included - on whichever thread calls
 * task_queue_check().  So the budgeted transfer loop this change
 * rewrote executes off the main thread in production, while
 * content_deserialize_state and the undo bookkeeping stay on it.
 * That split is what TSan is pointed at here: the loop now reads a
 * clock and carries a deadline across iterations, and the question is
 * whether any of that ended up shared.
 *
 * It is deliberately one task at a time.  That is not a simplification
 * - it is the shape the queue enforces, per test_blocking_exclusion
 * above, and a lane that pushed concurrent save tasks would be
 * asserting against a configuration the frontend cannot produce.
 * What runs concurrently here is the handler against the main thread's
 * gather, pump and verification, which is exactly production.
 *
 * The fake clock is left at step 0 for this lane: it is read only by
 * the handler, i.e. only from the worker, so it stays a
 * single-threaded object even though the process is not.  A lane that
 * made the budget expire would have the main thread's frontend_reset
 * writing what the worker reads, and TSan would be reporting the
 * test's own scaffolding rather than the unit.
 * ----------------------------------------------------------------- */
static void pump_threaded(void)
{
   int spins = 0;
   /* The worker owns progress; this thread only gathers.  Bounded so
    * a handler that never terminates fails the run instead of hanging
    * CI. */
   while (spins++ < 20000)
   {
      task_queue_check();
      if (!queue_busy())
         return;
      retro_sleep(1);
   }
   fail("threaded queue drained within the spin bound");
}

/* Counted, or failed, by the lane below. Written and read while no
 * task runs. */
static int  sync_calls;
static bool sync_fails;
bool __real_path_sync(const char *path);
bool __wrap_path_sync(const char *path);
bool __wrap_path_sync(const char *path)
{
   sync_calls++;
   return !sync_fails && __real_path_sync(path);
}

/* The new state is on the disk before it takes the name of the last one,
 * which stays where the disk does not take it. */
static void test_state_synced(void)
{
   const char *path = "sst_synced.state";
   size_t sz        = 2 * TEST_SAVE_STATE_CHUNK;
   uint8_t *first   = (uint8_t*)malloc(sz);

   frontend_reset();
   core_fill(sz);
   memcpy(first, core_mem, sz);
   filestream_delete(path);

   sync_calls = 0;
   content_save_state(path, true);
   pump_threaded();
   okf(sync_calls == 1, "a saved state is synced, by the worker");

   sync_fails = true;
   memset(core_mem, 0x33, sz);
   content_save_state(path, true);
   pump_threaded();
   okf(!content_auto_save_state(path) && sync_calls == 3,
         "the state of a close is synced too");
   sync_fails = false;
   memset(core_mem, 0xA5, sz);
   content_load_state(path, false, false);
   pump_threaded();
   okf(!memcmp(first, core_mem, sz),
         "a state the disk did not take leaves the last one");
   free(first);
   filestream_delete(path);
}

static void test_threaded_roundtrip(void)
{
   const char *path = "sst_threaded.state";
   size_t sz        = 9 * TEST_SAVE_STATE_CHUNK + 77;
   uint8_t *expect;

   frontend_reset();
   core_fill(sz);
   expect = (uint8_t*)malloc(sz);
   memcpy(expect, core_mem, sz);
   filestream_delete(path);

   content_save_state(path, true);
   pump_threaded();

   okf(file_size(path) == (long)content_get_serialized_size(),
       "threaded queue: the save task writes a full-length file");

   memset(core_mem, 0xA5, sz);

   content_load_state(path, false, false);
   pump_threaded();

   okf(memcmp(expect, core_mem, sz) == 0,
       "threaded queue: round-trip is byte-exact");

   free(expect);
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * 9. The undo snapshot reuses its allocation.
 *
 *    content_load_state_cb retakes the undo snapshot on every single
 *    state load, so this is the hottest serialize the frontend does,
 *    and it used to free its destination and malloc a new one each
 *    time.  A state-sized allocation is served by mmap, so the free
 *    hands the pages back to the kernel and the next serialize faults
 *    every one of them in on first touch - measured at 63% of the
 *    cost of a 16 MiB serialize, more than the copy it exists to
 *    hold.
 *
 *    The snapshot now keeps the outgoing allocation as a spare and
 *    swaps the two, so a run of snapshots at a fixed state size must
 *    settle onto exactly two buffers.  Two rather than one because it
 *    is a swap, which is what preserves the failure semantics tested
 *    below; a third would mean something is still reallocating.
 * ----------------------------------------------------------------- */
static void test_undo_snapshot_reuses(void)
{
   int i, taken = 0;

   frontend_reset();
   core_fill(8 * TEST_SAVE_STATE_CHUNK);
   content_reset_savestate_backups();
   ser_dest_reset();

   alloc_count_begin(BIG_ALLOC_BYTES);
   for (i = 0; i < 8; i++)
      if (content_save_state("RAM", false))
         taken++;
   alloc_count_end();

   okf(taken == 8, "eight consecutive undo snapshots all succeed");
   okf(ser_dest_calls == 8, "eight snapshots ran eight serializes");

   /* Two, not one: it is a swap, and the second capture has to build
    * its snapshot somewhere while the first is still the live one.
    * From the third onwards the two allocations ping-pong and nothing
    * further is requested.  Reallocating per capture - what this
    * replaced - measures eight. */
   okf(big_allocs == 2,
       "eight snapshots allocate two state-sized buffers, not eight");
   if (big_allocs != 2)
      printf("       (%d state-sized allocations for 8 snapshots)\n",
            big_allocs);

   content_reset_savestate_backups();
}

/* -----------------------------------------------------------------
 * 10. The reused buffer still grows, and a grown snapshot is correct.
 *
 *     The serialized length is not fixed - it tracks the core's state
 *     size, which changes when content changes.  A reused buffer that
 *     failed to grow would be an overflow, and one that grew but kept
 *     a stale length would be a truncated snapshot.  Undoing back to
 *     each size is what checks both.
 * ----------------------------------------------------------------- */
static void test_undo_snapshot_grows(void)
{
   size_t   small = 3 * TEST_SAVE_STATE_CHUNK;
   size_t   big   = 11 * TEST_SAVE_STATE_CHUNK;
   uint8_t *expect;

   frontend_reset();
   content_reset_savestate_backups();

   /* Small state, snapshot it, then grow the core and snapshot again:
    * the second snapshot must not be served out of the first, smaller
    * allocation. */
   core_fill(small);
   okf(content_save_state("RAM", false), "snapshot at the smaller size");

   core_fill(big);
   expect = (uint8_t*)malloc(big);
   memcpy(expect, core_mem, big);
   okf(content_save_state("RAM", false), "snapshot after the state grew");

   memset(core_mem, 0x3C, big);
   sram_fixture = true;
   sram_bank = 0;
   memset(sram_bytes[0][0], 0x11, 8);
   memset(sram_bytes[0][1], 0x22, 8);
   memset(sram_bytes[1], 0x33, sizeof(sram_bytes[1]));
   stub_settings.bools.block_sram_overwrite = true;
   okf(content_undo_load_state(), "undo of the grown snapshot succeeds");
   okf(sram_bank == 1
         && !memcmp(sram_bytes[1][0], "\x11\x11\x11\x11\x33\x33\x33\x33", 8)
         && !memcmp(sram_bytes[1][1], "\x22\x22\x22\x22\x33\x33\x33\x33", 8),
         "undo restores each console into its resized SRAM region");
   sram_fixture = false;
   okf(memcmp(expect, core_mem, big) == 0,
       "a grown snapshot restores byte-exactly");

   free(expect);
   content_reset_savestate_backups();
}

/* -----------------------------------------------------------------
 * 11. A failed serialize leaves the previous snapshot intact.
 *
 *     This is the property the swap exists to preserve, and the one
 *     that an in-place rewrite of the live snapshot would have
 *     silently broken: serializing straight over the buffer would
 *     leave a half-written snapshot that still looks valid, so an
 *     undo after a failed capture would restore garbage.  Filling the
 *     spare and only then swapping means the live snapshot is
 *     untouched until a full one is ready to replace it.
 * ----------------------------------------------------------------- */
static void test_undo_snapshot_failure_keeps_previous(void)
{
   size_t   sz = 5 * TEST_SAVE_STATE_CHUNK;
   uint8_t *expect;

   frontend_reset();
   core_fill(sz);
   content_reset_savestate_backups();

   expect = (uint8_t*)malloc(sz);
   memcpy(expect, core_mem, sz);

   okf(content_save_state("RAM", false), "a good snapshot is taken");

   /* Move the core on, then fail the next capture. */
   memset(core_mem, 0x77, sz);
   core_ser_fails = 1;
   okf(!content_save_state("RAM", false),
       "a failed serialize reports failure");
   core_ser_fails = 0;

   /* The snapshot that survives must be the good one, not a partial
    * overwrite of it. */
   memset(core_mem, 0x11, sz);
   okf(content_undo_load_state(),
       "the previous snapshot is still undoable after a failure");
   okf(memcmp(expect, core_mem, sz) == 0,
       "a failed capture leaves the previous snapshot byte-exact");

   free(expect);
   content_reset_savestate_backups();
}

/* -----------------------------------------------------------------
 * 12. Undo allocates nothing in steady state.
 *
 *     content_undo_load_state has to hold on to the snapshot it is
 *     restoring while it captures the current state over the top of
 *     it, and it used to do that by malloc'ing a full-size temporary
 *     and copying the whole state into it - a second state-sized
 *     allocation and a second full copy, on top of the capture's own.
 *     It now detaches the snapshot's allocation instead, and hands it
 *     to the spare afterwards.
 *
 *     So a run of undos, each of which also takes a capture, must
 *     allocate nothing at all once the two buffers exist: the
 *     snapshot being restored becomes the next spare, and the spare
 *     becomes the next snapshot.  Before the change each undo cost
 *     one temporary, and before the capture change it cost a second.
 * ----------------------------------------------------------------- */
static void test_undo_allocates_nothing(void)
{
   size_t   sz = 6 * TEST_SAVE_STATE_CHUNK;
   uint8_t *first;
   int      i, undone = 0;

   frontend_reset();
   core_fill(sz);
   content_reset_savestate_backups();

   first = (uint8_t*)malloc(sz);
   memcpy(first, core_mem, sz);

   /* Reach steady state first: one capture, then one undo.  The undo
    * is what leaves both allocations in play - the snapshot it built
    * and the one it detached and handed to the spare - so only the
    * undos after it are measuring a system that has stopped growing.
    * The core alternates between the two states from here on. */
   content_save_state("RAM", false);
   memset(core_mem, 0x21, sz);
   content_undo_load_state();

   alloc_count_begin(BIG_ALLOC_BYTES);
   for (i = 0; i < 6; i++)
      if (content_undo_load_state())
         undone++;
   alloc_count_end();

   okf(undone == 6, "six consecutive undos all succeed");
   okf(big_allocs == 0,
       "undo allocates no state-sized buffer in steady state");
   if (big_allocs != 0)
      printf("       (%d state-sized allocations for 6 undos)\n",
            big_allocs);

   /* An even number of undos of a two-state alternation lands back
    * where it started, which is what proves the buffers were actually
    * swapped and not merely not-allocated. */
   okf(memcmp(first, core_mem, sz) == 0,
       "an even number of undos returns the original state");

   free(first);
   content_reset_savestate_backups();
}

/* -----------------------------------------------------------------
 * Closing content while a save is in flight.
 *
 * runloop_event_deinit_core() unloads the core's dylib, and the save
 * and load handlers call into it - retro_serialize via
 * content_get_serialized_data, retro_unserialize via
 * core_unserialize.  A worker still inside one of those when the
 * library goes away dispatches into freed code.  That is why closing
 * content calls content_wait_for_save_state_task(), and why that
 * wait cannot simply be deleted the way the other blocking waits in
 * this series were.
 *
 * What this pins is the property the unload depends on: the wait
 * does not return until the save has actually finished.  If it ever
 * returned early - on a budget boundary, say - the unload would land
 * while a worker was still inside the core.
 *
 * The file is checked incomplete before the wait and complete after,
 * so a wait that silently became a no-op fails here rather than
 * turning into a crash on a device.
 * ----------------------------------------------------------------- */
static void test_close_waits_for_save(void)
{
   const char *path = "sst_close_wait.state";
   size_t sz        = 64 * TEST_SAVE_STATE_CHUNK;   /* 6.25 MB */
   long   before;

   frontend_reset();
   core_fill(sz);
   filestream_delete(path);
   /* One quantum per tick: the slow-storage case, where a close is
    * long enough for the user to feel it. */
   clock_step = TEST_TICK_BUDGET_US;

   content_save_state(path, true);

   before = file_size(path);
   okf(before != (long)content_get_serialized_size(),
       "the save is genuinely unfinished when the close begins");

   /* Exactly what closing content does. */
   content_wait_for_save_state_task();

   okf(file_size(path) == (long)content_get_serialized_size(),
       "closing content waits for the save to finish before "
       "the core could be unloaded");

   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * A caller of content_save_state_notify / content_load_state_notify
 * is told how its task ended even when nothing more can be
 * allocated by then: a finishing task hands its own state to the
 * callback rather than allocating a copy that may fail.
 * ----------------------------------------------------------------- */
static unsigned told_calls;
static int      told_error;
static char     told_path[PATH_MAX_LENGTH];
static int      told_slot;

static void told_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   (void)task; (void)user_data;
   told_calls++;
   told_error = error != NULL;
   strlcpy(told_path, task_data ? (const char*)task_data : "",
         sizeof(told_path));
}

static void told_slot_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   const char *title = task ? task_get_title(task) : NULL;
   told_cb(task, task_data, user_data, error);
   if (title)
      sscanf(title, "saved state %d", &told_slot);
}

static void test_overwrite_keeps_slot(bool threaded)
{
   const char *path = "sst_slot.state";
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(path);
   content_save_state(path, true);
   if (threaded)
      pump_threaded();
   else
      pump(1000);

   stub_settings.bools.notification_show_save_state = true;
   stub_settings.ints.state_slot = 7;
   told_calls = 0;
   told_slot = -1;
   okf(content_save_state_notify(path, true, told_slot_cb, NULL),
         "slot: the overwrite was accepted");
   okf(content_load_state_in_progress(NULL),
         "slot: its backup read is pending before the selection changes");
   okf(content_state_file_in_use(path),
         "slot: the pending backup protects the existing file");
   stub_settings.ints.state_slot = 9;
   if (threaded)
      pump_threaded();
   else
      pump(20000);
   okf(told_calls == 1 && !told_error && told_slot == 7,
         "slot: the completed overwrite reports its original slot");
   okf(!content_state_file_in_use(path),
         "slot: completing the chained write releases the file");
   filestream_delete(path);
}

static void test_notify_without_allocation(void)
{
   const char *path = "sst_notify.state";

   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(path);
   clock_step = 0;

   told_calls = 0;
   okf(content_save_state_notify(path, true, told_cb, NULL),
         "notified save is pushed");
   calloc_fail_big = 1;
   pump(1000);
   calloc_fail_big = 0;
   okf(told_calls == 1 && !told_error && !strcmp(told_path, path),
         "notified save is told it was written, allocation failing");

   told_calls = 0;
   okf(content_load_state_notify(path, false, false, told_cb, NULL),
         "notified load is pushed");
   calloc_fail_big = 1;
   pump(1000);
   calloc_fail_big = 0;
   okf(told_calls == 1 && !told_error && !strcmp(told_path, path),
         "notified load is told it was applied, allocation failing");

   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * Load State pressed while a save is still writing.
 *
 *    It was turned away by the queue and dropped without a word: the
 *    hotkey did nothing. It is held behind the save now and runs when
 *    the save is through - after it, so it loads what the save wrote,
 *    not the file the save replaced.
 * ----------------------------------------------------------------- */
static void test_load_held_behind_save(void)
{
   const char *path = "sst_held.state";
   size_t      n    = 40 * TEST_SAVE_STATE_CHUNK;

   frontend_reset();
   core_fill(n);
   filestream_delete(path);
   clock_step = 0;

   /* an older state in the file, so the next save backs it up first */
   content_save_state(path, true);
   pump(1000);
   okf(file_size(path) > 0, "held: the first save is written");

   /* the save in flight for a while: one observation spends the budget */
   clock_step = TEST_TICK_BUDGET_US;
   memset(core_mem, 0x11, n);
   okf(content_save_state(path, true), "held: the second save is pushed");
   task_queue_check();
   /* its backup read of the older state first, then the write */
   okf(queue_busy(), "held: the second save is in flight");

   memset(core_mem, 0x22, n);
   told_calls = 0;
   okf(content_load_state_notify(path, false, false, told_cb, NULL),
       "held: Load State during the save is taken, not refused");
   okf(content_load_state_in_progress(NULL),
       "held: and counts as pending, for a close to wait on");

   pump(20000);
   okf(!queue_busy() && !content_load_state_in_progress(NULL)
         && !content_save_state_in_progress(NULL),
       "held: the save and the load both finish");
   okf(told_calls == 1 && !told_error,
       "held: the load is told it was applied");
   okf(core_mem[0] == 0x11 && core_mem[n - 1] == 0x11,
       "held: the load runs after the save and loads what it wrote");

   clock_step = 0;
   filestream_delete(path);
}

static void test_pending_file_ownership(void)
{
   char paths[6][64];
   unsigned i;
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   for (i = 0; i < 6; i++)
   {
      bool accepted;
      snprintf(paths[i], sizeof(paths[i]), "sst_pending%u.state", i);
      filestream_delete(paths[i]);
      accepted = content_save_state(paths[i], true);
      okf(accepted == (i < 5), "pending: admission reaches the held-task limit");
      okf(content_state_file_in_use(paths[i]) == accepted,
            "pending: ownership includes accepted work only");
   }
   content_reset_savestate_backups();
   okf(content_state_file_in_use(paths[0]),
         "pending: resetting held work preserves the active file");
   for (i = 1; i < 6; i++)
      okf(!content_state_file_in_use(paths[i]),
            "pending: discarded and refused work owns no file");
   task_queue_reset();
   pump(1000);
   okf(!content_state_file_in_use(paths[0]),
         "pending: the cancelled active task releases its file");
   filestream_delete(paths[0]);
}

struct prune_fixture
{
   const char *path;
   bool explicit_load;
};

static void prune_queued_backup_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   struct prune_fixture *fixture = (struct prune_fixture*)user_data;
   (void)task; (void)task_data;
   okf(!error, "queued: the preceding save committed");
   okf(content_state_file_in_use(fixture->path) == fixture->explicit_load,
         "queued: only a required consumer prevents retention");
   if (!fixture->explicit_load)
      filestream_delete(fixture->path);
}

static void test_pruned_queued_backup(void)
{
   unsigned explicit_load;
   const char *preceding = "sst_preceding.state";
   const char *older = "sst_older_backup.state";
   struct prune_fixture fixture = {"sst_queued.state", false};
   for (explicit_load = 0; explicit_load < 2; explicit_load++)
   {
      frontend_reset();
      content_reset_savestate_backups();
      core_fill(3 * TEST_SAVE_STATE_CHUNK);
      fixture.explicit_load = explicit_load != 0;
      filestream_delete(preceding);
      filestream_delete(fixture.path);
      filestream_delete(older);
      memset(core_mem, 0x11, core_len);
      content_save_state(fixture.path, true);
      pump(1000);
      /* A skipped backup leaves this earlier undo entry intact. */
      memset(core_mem, 0x22, core_len);
      content_save_state(older, true);
      pump(1000);
      memset(core_mem, 0x33, core_len);
      content_save_state(older, true);
      pump(1000);
      content_save_state_notify(preceding, true, prune_queued_backup_cb, &fixture);
      memset(core_mem, 0x66, core_len);
      told_calls = load_errors = 0;
      okf(content_save_state_notify(fixture.path, true, told_cb, NULL),
            "queued: the overwrite waits behind the preceding save");
      if (fixture.explicit_load)
      {
         stub_video.frame_count = 1;
         okf(content_load_state(fixture.path, false, false),
               "queued: an explicit load waits for that overwrite");
      }
      memset(core_mem, 0x88, core_len);
      pump(10000);
      okf(told_calls == 1 && !told_error && !load_errors,
            "queued: optional pruning produces no failed backup read");
      if (fixture.explicit_load)
      {
         okf(content_load_state_in_progress(NULL)
               && content_state_file_in_use(fixture.path)
               && core_mem[0] == 0x88,
               "queued: the load still owns the file before frame two");
         stub_video.frame_count = 2;
         pump(1000);
         okf(!content_load_state_in_progress(NULL)
               && core_mem[0] == 0x66 && core_mem[core_len - 1] == 0x66,
               "queued: frame two loads the completed overwrite");
      }
      memset(core_mem, 0x88, core_len);
      content_load_state(fixture.path, false, false);
      pump(1000);
      okf(core_mem[0] == 0x66 && core_mem[core_len - 1] == 0x66,
            "queued: the actual consumer receives the queued save");
      okf(content_undo_save_state(), "queued: the previous backup remains undoable");
      pump(1000);
      memset(core_mem, 0x88, core_len);
      content_load_state(fixture.explicit_load ? fixture.path : older, false, false);
      pump(1000);
      okf(core_mem[0] == (fixture.explicit_load ? 0x11 : 0x22)
            && core_mem[core_len - 1] == core_mem[0],
            "queued: undo restores the pinned backup or the older retained backup");
      memset(core_mem, 0x88, core_len);
      content_load_state(fixture.explicit_load ? older : fixture.path, false, false);
      pump(1000);
      okf(core_mem[0] == (fixture.explicit_load ? 0x33 : 0x66)
            && core_mem[core_len - 1] == core_mem[0],
            "queued: undo leaves the other file's completed save intact");
   }
   filestream_delete(preceding);
   filestream_delete(fixture.path);
   filestream_delete(older);
}

struct cycle_result
{
   unsigned calls;
   unsigned errors;
};

static void cycle_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   struct cycle_result *result = (struct cycle_result*)user_data;
   (void)task; (void)task_data;
   result->calls++;
   if (error)
      result->errors++;
}

static void drain_states(bool threaded)
{
   if (threaded)
      pump_threaded();
   else
      pump(20000);
   okf(!queue_busy() && !content_save_state_in_progress(NULL)
         && !content_load_state_in_progress(NULL),
         "cycles: tasks and both pending counts drain");
}

/* The second load waits on the frame thread even if a worker has
 * already finished the first. Its input can take the previous buffer
 * after application. A larger state must replace it, and an open
 * failure must never apply the bytes of a previous successful load. */
static void test_load_handoff(bool threaded, bool compressed)
{
   const char *path = "sst_handoff.state";
   const char *larger = "sst_handoff_extra.state";
   const char *missing = "sst_handoff_missing.state";
   struct cycle_result result = {0};
   unsigned before;
   int i;

   frontend_reset();
   content_reset_savestate_backups();
   set_save_state_disable_undo(true);
   filestream_delete(missing);
   stub_settings.bools.savestate_file_compression = compressed;
   core_fill(3 * TEST_SAVE_STATE_CHUNK + 17);
   memset(core_mem, 0x37, core_len);
   okf(content_auto_save_state(path), "handoff: wrote the automatic state");
   achievements_len = 257;
   memset(core_mem, 0x69, core_len);
   okf(content_auto_save_state(larger), "handoff: wrote the larger state");
   achievements_len = 0;
   memset(core_mem, 0, core_len);
   before = core0_unser;
   /* Exclude smaller VFS and decompressor scratch allocations. */
   alloc_count_begin(core_len);
   for (i = 0; i < 4; i++)
      okf(content_load_state_notify(i < 2 ? path : larger, false, false,
               cycle_done, &result), "handoff: accepted queued load");
   drain_states(threaded);
   alloc_count_end();
   okf(big_allocs == 2, "handoff: four loads allocate only twice, including growth");
   okf(result.calls == 4 && !result.errors && core0_unser == before + 4
         && core_mem[0] == 0x69 && core_mem[core_len - 1] == 0x69,
         "handoff: all four loads applied in order");

   okf(content_load_state_notify(larger, false, false, cycle_done, &result)
         && content_load_state_notify(path, false, false, cycle_done, &result)
         && content_load_state_notify(missing, false, false, cycle_done, &result),
         "handoff: accepted a smaller state followed by a missing file");
   drain_states(threaded);
   okf(result.calls == 7 && result.errors == 1 && core0_unser == before + 6
         && core_mem[0] == 0x37 && !content_undo_save_state(),
         "handoff: stale bytes never reach the core or the undo slot");

   set_save_state_disable_undo(false);
   filestream_delete(path);
   filestream_delete(larger);
   content_reset_savestate_backups();
}

/* Compare the complete file with the contiguous foreground writer.
 * Cross both sides of the core in a single quantum and resume inside
 * each capture. Only the small core should need storage after push. */
static void test_background_blocks(bool compressed, bool threaded)
{
   const char *path = "sst_bg_blocks.state";
   unsigned mask;
   frontend_reset();
   core_fill(8179);
   clock_step = TEST_TICK_BUDGET_US;
   stub_settings.bools.savestate_file_compression = compressed;
   for (mask = 1; mask <= 3; mask++)
   {
      void *expected = NULL;
      int64_t len = 0;
      int ticks;
      movie_len = (mask & 1) ? 2 * TEST_SAVE_STATE_CHUNK + 3 : 0;
      achievements_len = (mask & 2) ? TEST_SAVE_STATE_CHUNK + 5 : 0;
      movie_input.bsv_movie_state.flags = movie_len ? BSV_FLAG_MOVIE_RECORDING : 0;
      capture_byte = 0x31;
      filestream_delete(path);
      okf(content_save_state(path, true), "foreground reference accepted");
      drain_states(threaded);
      okf(filestream_read_file(path, &expected, &len) && len > 0,
            "foreground reference readable");
      filestream_delete(path);

      set_save_state_in_background(true);
      okf(content_save_state(path, true), "background blocks accepted");
      capture_byte = 0x77;
      if (compressed || threaded)
         drain_states(threaded);
      else
      {
         alloc_count_begin(BIG_ALLOC_BYTES);
         ticks = pump(1000);
         alloc_count_end();
         okf(!big_allocs, "the worker never reallocates the captured payloads");
         okf(ticks == (len + TEST_SAVE_STATE_CHUNK - 1) / TEST_SAVE_STATE_CHUNK,
               "crossing a block boundary preserves the tick budget");
      }
      okf(expected && !written_into(path, expected, len),
            compressed ? "rzip matches the foreground state byte for byte"
                       : "plain file matches the foreground state byte for byte");
      if (!threaded && mask == 3)
      {
         set_save_state_disable_undo(true);
         okf(content_save_state(path, true), "background overwrite accepted");
         task_queue_check();
         okf(tmp_exists(path), "background overwrite paused mid-write");
         task_queue_reset();
         pump(1000);
         okf(expected && !written_into(path, expected, len) && !tmp_exists(path),
               "cancelling with both captures preserves the existing slot");
         set_save_state_disable_undo(false);
      }
      free(expected);
      set_save_state_in_background(false);
   }
   movie_input.bsv_movie_state.flags = 0;
   movie_len = achievements_len = 0;
   filestream_delete(path);
}

static void failed_conversion_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   told_cb(task, task_data, user_data, error);
}

static void prune_and_fail_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   prune_queued_backup_cb(task, task_data, user_data, error);
   alloc_fail_at_push = 1;
}

static void test_queued_conversion_failure(void)
{
   const char *first = "sst_conversion_first.state";
   const char *other = "sst_conversion_other.state";
   struct prune_fixture fixture = {"sst_conversion_target.state", false};
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   content_save_state(fixture.path, true);
   pump(1000);
   content_save_state_notify(first, true, prune_and_fail_cb, &fixture);
   told_calls = 0;
   okf(content_save_state_notify(fixture.path, true, failed_conversion_cb, NULL),
         "conversion: the overwrite is held before allocation fails");
   memset(core_mem, 0x77, core_len);
   okf(content_save_state(other, true), "conversion: an unrelated save is held");
   drain_states(false);
   okf(told_calls == 1 && told_error && !alloc_fail_at_push,
         "conversion: the failed transition reports once and clears the injection");
   okf(refused_state_size < PATH_MAX_LENGTH,
         "a short state task stores only its actual path");
   okf(!content_state_file_in_use(fixture.path),
         "conversion: the failed transition releases ownership");
   memset(core_mem, 0x88, core_len);
   content_load_state(other, false, false);
   drain_states(false);
   okf(core_mem[0] == 0x77 && core_mem[core_len - 1] == 0x77,
         "conversion: unrelated saved bytes still reach the consumer");
   okf(content_save_state(fixture.path, true), "conversion: the failed target retries");
   drain_states(false);
   okf(file_size(fixture.path) > 0, "conversion: the retry writes its file");
   filestream_delete(first);
   filestream_delete(other);
   filestream_delete(fixture.path);
}

static void test_state_task_cycles(bool threaded)
{
   const char *path = "sst_cycles.state";
   const char *other = "sst_cycles_other.state";
   struct cycle_result result;
   unsigned round;
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK + 17);
   set_save_state_in_background(false);
   filestream_delete(path);
   filestream_delete(other);
   clock_step = TEST_TICK_BUDGET_US;
   for (round = 0; round < 64; round++)
   {
      uint8_t value = (uint8_t)(round + 1);
      memset(&result, 0, sizeof(result));
      memset(core_mem, value, core_len);
      okf(content_save_state_notify(path, true, cycle_done, &result),
            "cycles: a new or overwritten save is accepted");
      okf(content_load_state_notify(path, false, false, cycle_done, &result),
            "cycles: a load behind the save is accepted");
      okf(content_load_state_in_progress(NULL),
            "cycles: the load is pending before callbacks run");
      okf(content_save_state_notify(other, true, cycle_done, &result),
            "cycles: another save is accepted behind the load");
      memset(core_mem, 0xa5, core_len);
      drain_states(threaded);
      okf(result.calls == 3 && result.errors == 0,
            "cycles: each accepted request completes once");
      okf(core_mem[0] == value && core_mem[core_len - 1] == value,
            "cycles: the load consumes the preceding save's bytes");
      okf(!content_state_file_in_use(path) && !content_state_file_in_use(other),
            "cycles: completed requests release both files");
      if (round % 8 == 7)
         content_reset_savestate_backups();
   }
   filestream_delete(path);
   filestream_delete(other);
}

static void test_close_with_pending_load(bool threaded)
{
   const char *path = "sst_close_held.state";
   struct cycle_result result = {0, 0};
   frontend_reset();
   core_fill(32 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(path);
   clock_step = TEST_TICK_BUDGET_US;
   okf(content_save_state_notify(path, true, cycle_done, &result),
         "close: the save is accepted");
   okf(content_load_state_notify(path, false, false, cycle_done, &result),
         "close: a load is accepted behind it");
   okf(content_save_state_in_progress(NULL) && content_load_state_in_progress(NULL),
         "close: both requests are pending before the close waits");
   content_wait_for_load_state_task();
   content_wait_for_save_state_task();
   drain_states(threaded);
   okf(result.calls == 2 && !result.errors,
         "close: the close waits complete the save and its held load");
   content_reset_savestate_backups();
   okf(!content_state_file_in_use(path), "close: the closed content owns no file");
   filestream_delete(path);
   test_state_task_cycles(threaded);
}

static void test_close_after_backup(bool threaded)
{
   const char *path = "sst_close_backup.state";
   struct cycle_result result = {0, 0};
   frontend_reset();
   core_fill(32 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(path);
   memset(core_mem, 0x11, core_len);
   content_save_state(path, true);
   drain_states(threaded);
   memset(core_mem, 0x22, core_len);
   clock_step = TEST_TICK_BUDGET_US;
   okf(content_save_state_notify(path, true, cycle_done, &result),
         "close backup: the overwrite is accepted");
   okf(content_load_state_in_progress(NULL),
         "close backup: its backup is pending before the waits");
   content_wait_for_load_state_task();
   content_wait_for_save_state_task();
   okf(!content_save_state_in_progress(NULL) && !content_load_state_in_progress(NULL),
         "close backup: both waits include the chained write");
   okf(result.calls == 1 && !result.errors,
         "close backup: the write completed before the core could close");
   memset(core_mem, 0x33, core_len);
   content_load_state(path, false, false);
   drain_states(threaded);
   okf(core_mem[0] == 0x22 && core_mem[core_len - 1] == 0x22,
         "close backup: the consumer receives the completed replacement");
   content_reset_savestate_backups();
   filestream_delete(path);
}

static void test_task_failure_recovery(bool threaded)
{
   const char *path = "sst_recovery.state";
   const char *missing = "sst_absent_review_directory/state";
   struct cycle_result result;
   unsigned attempt;
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(path);
   assert(!path_is_valid("sst_absent_review_directory"));
   okf(content_save_state(path, true), "recovery: the initial save is accepted");
   drain_states(threaded);
   for (attempt = 0; attempt < 2; attempt++)
   {
      memset(&result, 0, sizeof(result));
      okf(content_save_state_notify(missing, true, cycle_done, &result),
            "recovery: the write which will fail is accepted");
      okf(content_load_state_notify(path, false, false, cycle_done, &result),
            "recovery: an unrelated load is accepted after it");
      drain_states(threaded);
      okf(result.calls == 2 && result.errors == 1,
            "recovery: the write fails once and the unrelated load succeeds");
      memset(core_mem, 0x44, core_len);
      alloc_fail_at_push = 1;
      okf(!content_save_state(path, true) && !alloc_fail_at_push,
            "recovery: overwrite task allocation failure refuses the request");
      okf(!content_save_state_in_progress(NULL)
            && !content_load_state_in_progress(NULL)
            && !content_state_file_in_use(path),
            "recovery: a refused overwrite owns no task or file");
      okf(content_load_state(path, false, false),
            "recovery: the earlier disk save remains loadable");
      drain_states(threaded);
      okf(core_mem[0] == 7
            && core_mem[core_len - 1] == (uint8_t)((core_len - 1) * 31u + 7u),
            "recovery: the consumer receives the earlier disk save's bytes");
      okf(content_save_state(path, true), "recovery: a later save is accepted");
      drain_states(threaded);
   }
   filestream_delete(path);
}

static void test_ram_flush_retry(bool threaded)
{
   const char *path = "sst_ram_flush.state";
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   memset(core_mem, 0x11, core_len);
   filestream_delete(path);
   okf(content_save_state(path, true), "RAM: an existing disk save is created");
   drain_states(threaded);
   memset(core_mem, 0x22, core_len);
   okf(content_save_state_to_ram() && content_ram_state_pending(),
         "RAM: a new snapshot is pending in memory");
   okf(!content_ram_state_to_file("sst_absent_review_directory/state")
         && content_ram_state_pending(),
         "RAM: a failed flush preserves the pending snapshot");
   memset(core_mem, 0x33, core_len);
   content_load_state(path, false, false);
   drain_states(threaded);
   okf(core_mem[0] == 0x11 && core_mem[core_len - 1] == 0x11,
         "RAM: the earlier disk save still reaches the consumer");
   stub_settings.bools.save_file_compression = true;
   okf(content_ram_state_to_file(path) && !content_ram_state_pending(),
         "RAM: retry commits the pending snapshot");
   content_load_state(path, false, false);
   drain_states(threaded);
   okf(core_mem[0] == 0x22 && core_mem[core_len - 1] == 0x22,
         "RAM: the actual consumer receives the retried snapshot");
   filestream_delete(path);
}

/* A save that failed left the state before it in place, with the
 * thumbnail that shows it. */
static void test_failed_save_keeps_thumbnail(void)
{
   frontend_reset();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   stub_settings.bools.savestate_thumbnail_enable = true;
   thumbnails = 0;
   content_save_state("sst_absent_review_directory/state", true);
   drain_states(false);
   okf(!thumbnails, "thumbnail: a failed save takes none");
   drop_kept("sst_absent_review_directory/state");
   content_save_state("sst_thumbnail.state", true);
   drain_states(false);
   okf(thumbnails == 1, "thumbnail: a save takes one");
   filestream_delete("sst_thumbnail.state");
}

/* A file that reads but holds a state the core refuses: the task says
 * it was loaded, so the refusal is said after it. */
static void test_refused_state_is_told(void)
{
   const char *path = "sst_refused.state";
   frontend_reset();
   stub_settings.bools.notification_show_save_state = true;
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   filestream_delete(path);
   content_save_state(path, true);
   drain_states(false);

   osd_errors = 0;
   content_load_state(path, false, false);
   drain_states(false);
   okf(!osd_errors, "refused: a state the core takes reports no error");

   core_fill(2 * TEST_SAVE_STATE_CHUNK);
   content_load_state(path, false, false);
   drain_states(false);
   okf(osd_errors == 1, "refused: a state the core does not take is said");

   /* The task's own error is shown for a file that is not there */
   content_load_state("sst_absent_review_directory/state", false, false);
   drain_states(false);
   okf(osd_errors == 1, "refused: a missing file is not said twice");

   stub_settings.bools.notification_show_save_state = false;
   content_load_state(path, false, false);
   drain_states(false);
   okf(osd_errors == 1, "refused: nothing with notifications off");
   filestream_delete(path);
}

/* A state in RAM is loaded as one on disk is, SRAM kept if asked. */
static void test_ram_load_keeps_sram(void)
{
   frontend_reset();
   content_reset_savestate_backups();
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   okf(content_save_state_to_ram(), "RAM, SRAM kept: the state is written");
   sram_fixture = true;
   sram_bank    = 0;
   memset(sram_bytes[0][0], 0x11, 8);
   memset(sram_bytes[0][1], 0x22, 8);
   memset(sram_bytes[1], 0x33, sizeof(sram_bytes[1]));
   stub_settings.bools.block_sram_overwrite = true;
   /* Exclude the independent undo snapshot from the allocation count. */
   set_save_state_disable_undo(true);
   sram_allocs = 0;
   count_sram_allocs = true;
   okf(content_load_state_from_ram() && sram_bank == 1
         && !memcmp(sram_bytes[1][0], "\x11\x11\x11\x11\x33\x33\x33\x33", 8)
         && !memcmp(sram_bytes[1][1], "\x22\x22\x22\x22\x33\x33\x33\x33", 8),
         "RAM, SRAM kept: the load leaves each console's SRAM as it was");
   count_sram_allocs = false;
   set_save_state_disable_undo(false);
   okf(!sram_allocs, "two small SRAM regions need no heap storage");

   sram_bank = 0;
   extra_region = true;
   memset(large_region[0], 0x59, sizeof(large_region[0]));
   memset(large_region[1], 0, sizeof(large_region[1]));
   memset(sram_bytes[1], 0, sizeof(sram_bytes[1]));
   okf(content_load_state_from_ram() && sram_bank == 1
         && !memcmp(large_region[0], large_region[1], sizeof(large_region[0]))
         && sram_bytes[1][0][0] == 0x11 && sram_bytes[1][1][0] == 0x22,
         "three SRAM regions restore both heap and inline bytes");
   extra_region = false;
   sram_fixture = false;
   content_reset_savestate_backups();
}

/* The timed save writes on the frame thread, to the auto slot; a save to
 * that slot still being written has the same temporary file open. */
static void test_automatic_save_waits(void)
{
   char path[256];
   frontend_reset();
   runloop_get_savestate_path(path, sizeof(path), -1);
   filestream_delete(path);
   stub_settings.uints.savestate_automatic_interval = 1;
   core_fill(8 * TEST_SAVE_STATE_CHUNK);
   memset(core_mem, 0x11, core_len);
   clock_step = TEST_TICK_BUDGET_US;
   content_save_state(path, true);
   task_queue_check();
   okf(content_state_file_in_use(path), "automatic: the save is part way");

   memset(core_mem, 0x22, core_len);
   okf(!content_save_state_automatic((retro_time_t)1 << 40),
         "automatic: no save over one being written");
   drain_states(false);
   memset(core_mem, 0, core_len);
   content_load_state(path, false, false);
   drain_states(false);
   okf(core_mem[0] == 0x11 && core_mem[core_len - 1] == 0x11,
         "automatic: the save being written is whole");

   memset(core_mem, 0x22, core_len);
   okf(content_save_state_automatic((retro_time_t)1 << 40),
         "automatic: the next frame saves");
   memset(core_mem, 0, core_len);
   content_load_state(path, false, false);
   drain_states(false);
   okf(core_mem[0] == 0x22 && core_mem[core_len - 1] == 0x22,
         "automatic: its state is whole");
   filestream_delete(path);
}

static bool silent_share;
/* While it is up, "smb://share/" is the folder sst_share */
static bool share_up;
static const char *on_share(const char *path, char *s, size_t len)
{
   if (!share_up || strncmp(path, "smb://share/", 12))
      return path;
   snprintf(s, len, "%s/%s", silent_share ? "sst_gone" : "sst_share",
         path + 12);
   return s;
}
int __real_path_presence(const char *path);
int __wrap_path_presence(const char *path);
int __wrap_path_presence(const char *path)
{
   char s[256];
   return silent_share ? -1 : __real_path_presence(on_share(path, s, sizeof(s)));
}
libretro_vfs_implementation_file *__real_retro_vfs_file_open_impl(
      const char *path, unsigned mode, unsigned hints);
libretro_vfs_implementation_file *__wrap_retro_vfs_file_open_impl(
      const char *path, unsigned mode, unsigned hints);
libretro_vfs_implementation_file *__wrap_retro_vfs_file_open_impl(
      const char *path, unsigned mode, unsigned hints)
{
   char s[256];
   return __real_retro_vfs_file_open_impl(on_share(path, s, sizeof(s)), mode, hints);
}
int __real_retro_vfs_file_rename_impl(const char *from, const char *to);
int __wrap_retro_vfs_file_rename_impl(const char *from, const char *to);
int __wrap_retro_vfs_file_rename_impl(const char *from, const char *to)
{
   char s[256], t[256];
   return __real_retro_vfs_file_rename_impl(on_share(from, s, sizeof(s)),
         on_share(to, t, sizeof(t)));
}
int __real_retro_vfs_file_remove_impl(const char *path);
int __wrap_retro_vfs_file_remove_impl(const char *path);
int __wrap_retro_vfs_file_remove_impl(const char *path)
{
   char s[256];
   return __real_retro_vfs_file_remove_impl(on_share(path, s, sizeof(s)));
}
int __real_retro_vfs_stat_64_impl(const char *path, int64_t *size);
int __wrap_retro_vfs_stat_64_impl(const char *path, int64_t *size);
int __wrap_retro_vfs_stat_64_impl(const char *path, int64_t *size)
{
   char s[256];
   return __real_retro_vfs_stat_64_impl(on_share(path, s, sizeof(s)), size);
}
int __real_retro_vfs_get_mtime_impl(const char *path, int64_t *mtime);
int __wrap_retro_vfs_get_mtime_impl(const char *path, int64_t *mtime);
int __wrap_retro_vfs_get_mtime_impl(const char *path, int64_t *mtime)
{
   char s[256];
   return __real_retro_vfs_get_mtime_impl(on_share(path, s, sizeof(s)), mtime);
}

#define SHARE "smb://share/game.state"

static void set_age(const char *path, int seconds)
{
   struct utimbuf t;
   t.actime = t.modtime = time(NULL) - seconds;
   okf(utime(path, &t) == 0, "kept: the file is there");
}

/* The byte the state at @path has the core at, -1 for none */
static int state_of(const char *path)
{
   memset(core_mem, 0, core_len);
   if (!path_is_valid(path))
      return -1;
   content_load_state(path, false, false);
   drain_states(false);
   return core_mem[0] == core_mem[core_len - 1] ? core_mem[0] : -2;
}

static int kept_files(void)
{
   int count = 0;
   struct RDIR *dir = retro_opendir("sst_kept/states_unsaved");
   while (dir && retro_readdir(dir))
      if (*retro_dirent_get_name(dir) != '.')
         count++;
   if (dir)
      retro_closedir(dir);
   return count;
}

static void save_as(const char *path, int value)
{
   memset(core_mem, value, core_len);
   content_save_state(path, true);
   drain_states(false);
}

/* The same of a local one whose folder is gone, as with a drive that was
 * pulled out. It is not made again in its place. */
static void test_kept_states_drive(void)
{
   bool aside = true;
   frontend_reset();
   content_reset_savestate_backups();
   path_mkdir("sst_drive");
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   save_as("sst_drive/game.state", 0x11);
   set_age("sst_drive/game.state", 100);
   okf(!kept_files(), "drive: nothing is kept while it is there");

   okf(!rename("sst_drive", "sst_pulled"), "drive: pulled out");
   save_as("sst_drive/game.state", 0x12);
   okf(kept_files() == 2 && !path_is_directory("sst_drive")
         && content_state_is_kept("sst_drive/game.state", &aside) && !aside,
         "drive: a state is kept, and the folder not made again");
   memset(core_mem, 0, core_len);
   content_load_state("sst_drive/game.state", false, false);
   drain_states(false);
   okf(core_mem[0] == 0x12 && core_mem[core_len - 1] == 0x12,
         "drive: and loaded from here");
   memset(core_mem, 0x13, core_len);
   okf(!content_auto_save_state("sst_drive/game.state.auto")
         && kept_files() == 4, "drive: so is the one made at the end");
   content_send_kept_states("sst_drive/game.state");
   okf(kept_files() == 4, "drive: until it is back");

   okf(!rename("sst_pulled", "sst_drive"), "drive: back");
   content_send_kept_states("sst_drive/game.state");
   okf(!kept_files() && state_of("sst_drive/game.state") == 0x12
         && state_of("sst_drive/game.state.auto") == 0x13,
         "drive: then they go there");

   filestream_delete("sst_drive/game.state");
   filestream_delete("sst_drive/game.state.auto");
   filestream_delete("sst_drive");
   filestream_delete("sst_kept/states_unsaved");
   filestream_delete("sst_kept");
}

/* A state its share did not take is kept, is what a load of it gives, and
 * goes to the share later; never over one that is newer there, or that
 * was never seen. */
static void test_kept_states(void)
{
   bool aside = true;
   frontend_reset();
   content_reset_savestate_backups();
   share_up = true;
   path_mkdir("sst_share");
   core_fill(3 * TEST_SAVE_STATE_CHUNK);

   save_as(SHARE, 0x11);
   okf(state_of("sst_share/game.state") == 0x11 && !kept_files(),
         "kept: none for a share that takes it");
   set_age("sst_share/game.state", 100);

   silent_share = true;
   save_as(SHARE, 0x12);
   okf(kept_files() == 2 && content_state_is_kept(SHARE, &aside) && !aside,
         "kept: when the share does not");
   memset(core_mem, 0, core_len);
   content_load_state(SHARE, false, false);
   drain_states(false);
   okf(core_mem[0] == 0x12 && core_mem[core_len - 1] == 0x12,
         "kept: and loaded from here");
   content_send_kept_states(SHARE);
   okf(kept_files() == 2, "kept: until the share answers");
   silent_share = false;
   memset(core_mem, 0, core_len);
   content_load_state(SHARE, false, false);
   drain_states(false);
   okf(core_mem[0] == 0x12, "kept: an older one there is not loaded for it");
   content_send_kept_states("smb://share/game.stat");
   okf(kept_files() == 2, "kept: not another game's");
   okf(filestream_write_file("sst_share/game.state.png", "x", 1), "picture");
   content_send_kept_states(SHARE);
   okf(!kept_files() && state_of("sst_share/game.state") == 0x12
         && !path_is_valid("sst_share/game.state.png"),
         "kept: then it takes the older one's place");

   /* A save the share takes is the last word */
   silent_share = true;
   save_as(SHARE, 0x13);
   silent_share = false;
   save_as(SHARE, 0x14);
   okf(!kept_files() && state_of("sst_share/game.state") == 0x14,
         "kept: gone with a later save");

   /* Newer on the share */
   silent_share = true;
   save_as(SHARE "3", 0x15);
   silent_share = false;
   save_as("sst_share/game.state3", 0x21);
   set_age("sst_share/game.state3", -100);
   memset(core_mem, 0, core_len);
   content_load_state(SHARE "3", false, false);
   drain_states(false);
   okf(core_mem[0] == 0x21, "kept: a newer one there is what is loaded");
   last_slot = 3;
   content_send_kept_states(SHARE);
   okf(!kept_files() && state_of("sst_share/game.state3") == 0x21
         && state_of("sst_share/game.state4") == 0x15,
         "kept: a newer one there stays, and it gets the next slot");

   /* An auto state that was never seen */
   save_as("sst_share/game.state.auto", 0x31);
   set_age("sst_share/game.state.auto", 100);
   silent_share = true;
   stub_runloop.auto_state_unread = true;
   memset(core_mem, 0x32, core_len);
   okf(!content_auto_save_state(SHARE ".auto")
         && content_state_is_kept(SHARE ".auto", &aside) && aside,
         "kept: an auto state beside one that was not seen");
   memset(core_mem, 0, core_len);
   content_load_state(SHARE ".auto", false, true);
   drain_states(false);
   okf(core_mem[0] == 0x32 && stub_runloop.auto_state_unread,
         "kept: loading it does not make the other one seen");
   silent_share = false;
   last_slot = 4;
   content_send_kept_states(SHARE);
   okf(!kept_files() && state_of("sst_share/game.state.auto") == 0x31
         && state_of("sst_share/game.state5") == 0x32,
         "kept: it gets a slot, whatever its age");

   /* A slot the share did not tell of, and is back for */
   save_as("sst_share/game.state6", 0x41);
   stub_runloop.state_slot_unsure = true;
   save_as(SHARE "6", 0x42);
   okf(state_of("sst_share/game.state6") == 0x41
         && content_state_is_kept(SHARE "6", &aside) && aside,
         "kept: not over a state that was there after all");
   last_slot = 6;
   content_send_kept_states(SHARE);
   okf(state_of("sst_share/game.state7") == 0x42, "kept: beside it");

   /* From the background, any game's */
   silent_share = true;
   save_as("smb://share/b.state12", 0x51);
   silent_share = false;
   save_as("sst_share/b.state12", 0x52);
   set_age("sst_share/b.state12", -100);
   last_slot = 12;
   {
      char kept[256];
      fill_pathname_local_note(kept, sizeof(kept), "", "states_unsaved",
            "smb://share/b.state12", ".state");
      silent_share = true;
      okf(content_send_kept_state(kept, false, 0) == KEPT_NO_ANSWER
            && kept_files() == 2, "kept: the background tries again");
      silent_share = false;
      okf(content_send_kept_state(kept, false, 0) == KEPT_SENT
            && !strcmp(last_slot_of, "smb://share/b.state") && !kept_files()
            && state_of("sst_share/b.state12") == 0x52
            && state_of("sst_share/b.state13") == 0x51,
            "kept: the background gives it the next slot of its game");
      okf(content_send_kept_state(kept, false, 0) == KEPT_LEFT,
            "kept: and then there is nothing to do");
   }
   filestream_delete("sst_share/b.state12");
   filestream_delete("sst_share/b.state13");

   filestream_delete("sst_share/game.state");
   filestream_delete("sst_share/game.state3");
   filestream_delete("sst_share/game.state4");
   filestream_delete("sst_share/game.state5");
   filestream_delete("sst_share/game.state6");
   filestream_delete("sst_share/game.state7");
   filestream_delete("sst_share/game.state.auto");
   filestream_delete("sst_share");
   filestream_delete("sst_kept/states_unsaved");
   filestream_delete("sst_kept");
   share_up = false;
   content_reset_savestate_backups();
}

/* The share of the auto state gave no answer when the game started: no
 * auto state, at the close or by the timer, takes the place of the one
 * that may be there. */
static void test_unread_auto_state(void)
{
   char path[256];
   frontend_reset();
   runloop_get_savestate_path(path, sizeof(path), -1);
   filestream_delete(path);
   stub_settings.uints.savestate_automatic_interval = 1;
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   memset(core_mem, 0x11, core_len);
   okf(content_auto_save_state(path), "unread: a first auto state");

   stub_runloop.auto_state_unread = true;
   memset(core_mem, 0x22, core_len);
   silent_share = true;
   okf(!content_auto_save_state(path), "unread: none while the share is away");
   silent_share = false;
   okf(!content_auto_save_state(path), "unread: none over the one it has");
   okf(!content_save_state_automatic((retro_time_t)1 << 42),
         "unread: nor by the timer");
   okf(stub_runloop.auto_state_unread, "unread: it stays unread");

   /* loaded by hand, it is the player's own */
   content_load_state(path, false, false);
   drain_states(false);
   okf(core_mem[0] == 0x11 && core_mem[core_len - 1] == 0x11,
         "unread: the old state is whole");
   memset(core_mem, 0x33, core_len);
   okf(content_auto_save_state(path), "unread: saved again once loaded");

   /* written by hand */
   stub_runloop.auto_state_unread = true;
   memset(core_mem, 0x44, core_len);
   content_save_state(path, true);
   drain_states(false);
   okf(!stub_runloop.auto_state_unread && content_auto_save_state(path),
         "unread: saved again once written by hand");

   /* the share says there is none */
   filestream_delete(path);
   stub_runloop.auto_state_unread = true;
   okf(content_auto_save_state(path) && !stub_runloop.auto_state_unread,
         "unread: saved where there is none");

   /* the share breaks off a load, and may be back by its end */
   filestream_delete(path);
   content_load_state("smb://host/share/game.state.auto", false, true);
   drain_states(false);
   okf(stub_runloop.auto_state_unread, "unread: a load the share broke off");
   stub_runloop.auto_state_unread = false;
   content_load_state(path, false, true);
   drain_states(false);
   okf(!stub_runloop.auto_state_unread, "unread: not for another failure");
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 *     A state is sized once, and with undo off a RAM state keeps its
 *     allocation.
 *
 *     The core is asked for its size as the state is written, and not
 *     once more ahead of that: for a core that serializes to answer,
 *     each question is a state written and thrown away. With undo off
 *     - a platform short of memory - a RAM state is written over the
 *     one held, in the same allocation; one that cannot be written
 *     leaves none, as freeing the old one first did.
 * ----------------------------------------------------------------- */
static void test_state_sized_once(void)
{
   int i, taken = 0;

   frontend_reset();
   core_fill(8 * TEST_SAVE_STATE_CHUNK);
   content_reset_savestate_backups();

   core_size_calls = 0;
   for (i = 0; i < 4; i++)
      if (content_save_state("RAM", false))
         taken++;
   okf(taken == 4 && core_size_calls == 4,
         "sizing: an undo snapshot asks the core for its size once");
   if (core_size_calls != 4)
      printf("       (%u size queries for 4 snapshots)\n", core_size_calls);

   core_size_calls = 0;
   okf(content_save_state_to_ram() && core_size_calls == 1,
         "sizing: a RAM state asks the core for its size once");
   content_reset_savestate_backups();

   set_save_state_disable_undo(true);
   taken           = 0;
   core_size_calls = 0;
   alloc_count_begin(BIG_ALLOC_BYTES);
   for (i = 0; i < 8; i++)
   {
      memset(core_mem, 0x40 + i, core_len);
      if (content_save_state_to_ram())
         taken++;
   }
   alloc_count_end();
   okf(taken == 8 && core_size_calls == 8,
         "RAM, undo off: eight states, each sized once");
   okf(big_allocs == 1,
         "RAM, undo off: eight states allocate one state-sized buffer");
   if (big_allocs != 1)
      printf("       (%d state-sized allocations for 8 states)\n",
            big_allocs);
   memset(core_mem, 0, core_len);
   okf(content_load_state_from_ram()
         && core_mem[0] == 0x47 && core_mem[core_len - 1] == 0x47,
         "RAM, undo off: the state held is the last one written");

   core_ser_fails = 1;
   okf(!content_save_state_to_ram(),
         "RAM, undo off: a state the core cannot write is refused");
   core_ser_fails = 0;
   memset(core_mem, 0, core_len);
   okf(!content_load_state_from_ram() && core_mem[0] == 0,
         "RAM, undo off: a state that could not be written leaves none");

   set_save_state_disable_undo(false);
   content_reset_savestate_backups();
}

#ifdef HAVE_COMPRESSION
/* -----------------------------------------------------------------
 * 13. Undo puts back the file a save replaced, as it was.
 *
 *     A save over a slot first keeps the file there, for undo. That
 *     backup used to be read through rzip - the old state inflated -
 *     and an undo wrote it back through rzip again, deflated afresh
 *     under whatever the compression setting had since become. It is
 *     now the file's own bytes, read and written back as they are:
 *     nothing inflated on every save over a slot, nothing deflated on
 *     undo, and the slot comes back as it was. The setting is turned
 *     between the save and the one over it, both ways, so a backup
 *     that went through rzip would come back in the other form.
 * ----------------------------------------------------------------- */
static void test_undo_save_restores_file(bool threaded)
{
   const char *path = "sst_undo_file.state";
   int z;

   for (z = 0; z < 2; z++)
   {
      void   *was = NULL, *over = NULL, *back = NULL;
      int64_t n_was = -1, n_over = -2, n_back = -3;

      frontend_reset();
      filestream_delete(path);
      core_fill(3 * TEST_SAVE_STATE_CHUNK + 123);
      stub_settings.bools.savestate_file_compression = z;
      content_save_state(path, true);
      drain_states(threaded);
      if (!filestream_read_file(path, &was, &n_was))
         n_was = -1;

      stub_settings.bools.savestate_file_compression = !z;
      memset(core_mem, 0x5A, core_len);
      content_save_state(path, true);
      drain_states(threaded);
      if (!filestream_read_file(path, &over, &n_over))
         n_over = -2;
      okf(n_over > 0 && (n_over != n_was || memcmp(was, over, (size_t)n_was)),
          z ? "a plain save over a compressed slot replaces it"
            : "a compressed save over a plain slot replaces it");

      okf(content_undo_save_state(), "the undo of that save is pushed");
      okf(content_state_file_in_use(path) && content_save_state_in_progress(NULL),
            "undo owns its file before completion");
      drain_states(threaded);
      okf(!content_state_file_in_use(path), "undo releases its completed file");
      if (!filestream_read_file(path, &back, &n_back))
         n_back = -3;
      okf(n_was > 0 && n_back == n_was && !memcmp(was, back, (size_t)n_was),
          z ? "undo puts the compressed slot back byte for byte"
            : "undo puts the plain slot back byte for byte");

      free(was);
      free(over);
      free(back);
   }
   filestream_delete(path);
}
#endif

/* -----------------------------------------------------------------
 * Backup ownership.
 *
 *     An undo takes the backup it writes with it when it is pushed,
 *     and an overwrite's backup read is lent the allocation of the
 *     backup it replaces.  An undo asked while that read is pending
 *     used to borrow the very allocation the read's completion then
 *     freed, and wrote and freed it again: with ASan here, a
 *     use-after-free.  Steady overwrite saves allocate their
 *     serialized state and nothing for the backup.
 * ----------------------------------------------------------------- */
static void test_backup_ownership(bool threaded)
{
   const char *path = "sst_backup_lend.state";
   void   *before   = NULL, *back = NULL;
   int64_t n_before = -1, n_back = -2;
   int i;

   frontend_reset();
   content_reset_savestate_backups();
   filestream_delete(path);
#ifdef HAVE_COMPRESSION
   stub_settings.bools.savestate_file_compression = 0;
#endif
   core_fill(3 * TEST_SAVE_STATE_CHUNK);
   memset(core_mem, 0x11, core_len);
   content_save_state(path, true);
   drain_states(threaded);
   memset(core_mem, 0x22, core_len);
   content_save_state(path, true);
   drain_states(threaded);
   if (!filestream_read_file(path, &before, &n_before))
      n_before = -1;

   memset(core_mem, 0x33, core_len);
   okf(content_save_state(path, true), "lend: the overwrite is pushed");
   okf(!content_undo_save_state(),
         "lend: no undo while its backup is lent to the pending read");
   drain_states(threaded);
   okf(content_undo_save_state(), "lend: the new backup is undoable");
   okf(!content_undo_save_state(), "lend: a second undo finds nothing");
   drain_states(threaded);
   if (!filestream_read_file(path, &back, &n_back))
      n_back = -2;
   okf(n_before > 0 && n_back == n_before
         && !memcmp(before, back, (size_t)n_before),
         "lend: the undo put the overwritten file back");

   /* one overwrite to have a backup to lend from */
   memset(core_mem, 0x44, core_len);
   content_save_state(path, true);
   drain_states(threaded);
   alloc_count_begin(BIG_ALLOC_BYTES);
   for (i = 0; i < 4; i++)
   {
      memset(core_mem, 0x50 + i, core_len);
      content_save_state(path, true);
      drain_states(threaded);
   }
   alloc_count_end();
   if (big_allocs != 4)
      printf("   %d state-sized allocations for 4 overwrite saves\n",
            big_allocs);
   okf(big_allocs == 4,
         "reuse: an overwrite save allocates its state, its backup nothing");

   free(before);
   free(back);
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * A load into the core waits for the core's second frame.
 *
 *     Held on the frame thread, with a task of that thread's looking
 *     at the frame count once a check: the load's own handler, on the
 *     task thread, used to read the count itself as the frame loop
 *     wrote it. Under either queue.
 * ----------------------------------------------------------------- */
static void gate_checks(bool threaded, int n)
{
   int i;
   for (i = 0; i < n; i++)
   {
      task_queue_check();
      /* time for a task thread to do what it should not */
      if (threaded)
         retro_sleep(1);
   }
}

static void gate_settle(bool threaded)
{
   if (threaded)
      pump_threaded();
   else
      pump(20000);
}

static void okl(int cond, const char *lane, const char *what)
{
   char msg[160];
   snprintf(msg, sizeof(msg), "%s: %s", lane, what);
   okf(cond, msg);
}

static void test_load_waits_for_frames(bool threaded)
{
   const char *path = "sst_gate.state";
   const char *lane = threaded ? "threaded queue" : "queue";
   size_t sz        = 3 * TEST_SAVE_STATE_CHUNK + 5;
   uint8_t *expect;

   frontend_reset();
   core_fill(sz);
   expect = (uint8_t*)malloc(sz);
   memcpy(expect, core_mem, sz);
   filestream_delete(path);

   content_save_state(path, true);
   gate_settle(threaded);
   memset(core_mem, 0xA5, sz);

   /* into the undo buffer is not into the core: no wait */
   stub_video.frame_count = 0;
   okl(content_load_state(path, true, false),
       lane, "a load into the undo buffer is taken before the second frame");
   gate_settle(threaded);
   okl(!queue_busy() && !content_load_state_in_progress(NULL),
       lane, "and does not wait for it");

   told_calls = 0;
   okl(content_load_state_notify(path, false, false, told_cb, NULL),
       lane, "a load before the second frame is taken");
   okl(content_load_state_in_progress(NULL),
       lane, "and counts as pending");
   gate_checks(threaded, 50);
   okl(memcmp(expect, core_mem, sz) != 0 && !told_calls,
       lane, "nothing is loaded before the first frame");
   stub_video.frame_count = 1;
   gate_checks(threaded, 50);
   okl(memcmp(expect, core_mem, sz) != 0 && !told_calls
         && content_load_state_in_progress(NULL),
       lane, "nor before the second");

   stub_video.frame_count = 2;
   gate_settle(threaded);
   okl(memcmp(expect, core_mem, sz) == 0,
       lane, "the state loads once the second frame is in");
   okl(told_calls == 1 && !told_error && !queue_busy()
         && !content_load_state_in_progress(NULL),
       lane, "its caller is told, and nothing is left waiting");

   /* content closed while one waits: its caller is told it did not
    * happen, and the next load is not kept waiting by what is left */
   memset(core_mem, 0xA5, sz);
   stub_video.frame_count = 0;
   told_calls = 0;
   okl(content_load_state_notify(path, false, false, told_cb, NULL),
       lane, "a second load before the second frame is taken");
   gate_checks(threaded, 5);
   content_reset_savestate_backups();
   okl(told_calls == 1 && told_error
         && !content_load_state_in_progress(NULL),
       lane, "a waiting load is told when the content goes");
   stub_video.frame_count = 1000;
   gate_settle(threaded);
   okl(!queue_busy() && memcmp(expect, core_mem, sz) != 0,
       lane, "and is not loaded afterwards");
   told_calls = 0;
   okl(content_load_state_notify(path, false, false, told_cb, NULL),
       lane, "a load after that is taken");
   gate_settle(threaded);
   okl(told_calls == 1 && !told_error
         && memcmp(expect, core_mem, sz) == 0,
       lane, "and loads");

   free(expect);
   filestream_delete(path);
}

/* -----------------------------------------------------------------
 * A session's state: console 0's MEM block first, then a CONS block
 * per console 1..N-1, every one checked before any console loads.
 * Each message names a failure, so only a failure prints it.
 * ----------------------------------------------------------------- */
static int session_failed;

static void session_check(int cond, const char *msg)
{
   if (!cond)
   {
      fail(msg);
      session_failed = 1;
   }
}

static uint32_t session_le32(const uint8_t *p)
{
   return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[1] <<  8) |  (uint32_t)p[0];
}

/* The end of console index's block at at, or 0 if it is not there */
static size_t session_cons_end(const uint8_t *buf, size_t at,
      unsigned index, size_t len, uint8_t fill)
{
   const uint8_t *p = buf + at;
   size_t i;
   if (     memcmp(p, "CONS", 4)
         || session_le32(p + 4) != 8 + len
         || session_le32(p + 8) != index
         || session_le32(p + 12) != 0)
      return 0;
   for (i = 0; i < len; i++)
      if (p[16 + i] != fill)
         return 0;
   return at + 8 + ((8 + len + 7) & ~(size_t)7);
}

/* p lies in base's len bytes at a multiple of 8 from base */
static int session_at_8(uintptr_t p, const uint8_t *base, size_t len)
{
   return p >= (uintptr_t)base && p < (uintptr_t)base + len
         && !((p - (uintptr_t)base) & 7);
}

static void test_session_blocks(void)
{
   const char *path      = "sst_session.state";
   const char *auto_path = "sst_session_auto.state";
   size_t   mem          = 36;
   size_t   cons1        = 8 + 8 + ((mem + 7) & ~(size_t)7);
   size_t   cons2        = cons1 + 8 + 24;
   size_t   expect       = cons2 + 8 + 32 + 8;
   size_t   at           = 0;
   size_t   size, plain_len, cut_len, dup_len, big_len;
   void    *file_buf     = NULL;
   int64_t  written      = 0;
   uint8_t *buf, *plain, *rw, *cut, *dup, *big, *raw;
   unsigned ser_at_push;
   int      ser_aligned;

   frontend_reset();
   core_fill(mem);
   filestream_delete(path);
   filestream_delete(auto_path);
   memset(session_ser, 0, sizeof(session_ser));
   memset(session_unser, 0, sizeof(session_unser));
   core0_unser     = 0;
   session_failed  = 0;
   session_pending = 3;

   size = content_get_serialized_size();
   set_save_state_in_background(true);
   content_save_state(path, true);
   ser_at_push = session_ser[1] + session_ser[2];
   set_save_state_in_background(false);
   pump(1000);
   session_check(ser_at_push == 2,
         "session blocks: a console was not serialized at the push");
   if (!filestream_read_file(path, &file_buf, &written))
      written = 0;
   buf = (uint8_t*)file_buf;

   session_check(buf && (size_t)written == size
         && !memcmp(buf + 8, "MEM ", 4),
         "session blocks: MEM is not first");
   session_check(buf && (size_t)written == expect
         && session_le32(buf + 12) == mem
         && (at = session_cons_end(buf, cons1, 1, 16, 0xA1)) == cons2
         && (at = session_cons_end(buf, at, 2, 24, 0xA2)) != 0
         && !memcmp(buf + at, "END ", 4) && at + 8 == expect,
         "session blocks: the console blocks");
   if (!buf)
   {
      session_pending = 0;
      return;
   }

   rw = (uint8_t*)malloc((size_t)written);
   session_check(content_get_serialized_size_rewind() == (size_t)written
         && content_serialize_state_rewind(rw, (size_t)written)
         && !memcmp(rw, buf, (size_t)written),
         "session blocks: rewind's state is not the session's");
   ser_aligned = session_at_8(session_ser_at[1], rw, (size_t)written)
         && session_at_8(session_ser_at[2], rw, (size_t)written);
   free(rw);

   session_check(content_deserialize_state(buf, (size_t)written)
         && session_unser[1] == 1 && session_unser[2] == 1
         && core0_unser == 1,
         "session blocks: a console's state did not load");
   session_check(ser_aligned
         && session_at_8(session_unser_at[1], buf, (size_t)written)
         && session_at_8(session_unser_at[2], buf, (size_t)written),
         "session blocks: a console's state is not 8-aligned");

   session_pending = 0;
   session_check(content_deserialize_state(buf, (size_t)written)
         && core0_unser == 2 && session_unser[1] == 1,
         "session blocks: today's reader did not load console 1's part");
   plain_len = content_get_serialized_size();
   plain     = (uint8_t*)malloc(plain_len);
   content_serialize_state_rewind(plain, plain_len);

   /* A rewind state is loaded in the context it was saved in, is one
    * whether the core wrote it itself or its state was there already,
    * and is no state to any other reader */
   {
      uint8_t *wrapped  = (uint8_t*)malloc(plain_len);
      unsigned loads    = core0_unser;
      savestate_context = 2;
      session_check(content_serialize_state_rewind(plain, plain_len)
            && content_deserialize_state_rewind(plain, plain_len)
            && savestate_context_told == 2 && core0_unser == loads + 1,
            "rewind state: its context was lost");
      memset(wrapped, 0xEE, plain_len);
      memcpy(wrapped + CONTENT_REWIND_CORE_OFFSET,
            plain + CONTENT_REWIND_CORE_OFFSET, core_len);
      session_check(content_wrap_state_rewind(wrapped, plain_len, core_len, 2)
            && !memcmp(wrapped, plain, plain_len),
            "rewind state: wrapping made another state");
      session_check(!content_wrap_state_rewind(wrapped, plain_len, core_len - 1, 2)
            && !content_wrap_state_rewind(wrapped, plain_len - 1, core_len, 2),
            "rewind state: one of another size was wrapped");
      session_check(!content_deserialize_state(plain, plain_len),
            "rewind state: a fast one loaded as an ordinary one");
      savestate_context = 0;
      content_serialize_state_rewind(plain, plain_len);
      core0_unser       = loads;
      free(wrapped);
   }

   session_pending = 3;
   cut_len = cons2 + 8 + 20;
   if (cut_len > (size_t)written)
      cut_len = (size_t)written;
   cut = (uint8_t*)malloc(cut_len);
   memcpy(cut, buf, cut_len);
   session_check(!content_deserialize_state(cut, cut_len)
         && core0_unser == 2 && session_unser[1] == 1,
         "session blocks: a short state unserialized a console");
   free(cut);

   /* console 1's block in console 2's place: the count and sizes hold */
   dup_len = (size_t)written;
   dup     = (uint8_t*)malloc(dup_len);
   memcpy(dup, buf, dup_len);
   if (dup_len == expect)
   {
      memcpy(dup + cons2, buf + cons1, cons2 - cons1);
      memcpy(dup + cons2 + (cons2 - cons1), "END \0\0\0\0", 8);
      dup_len = cons2 + (cons2 - cons1) + 8;
   }
   session_check(!content_deserialize_state(dup, dup_len)
         && core0_unser == 2 && session_unser[1] == 1,
         "session blocks: a console's block loaded twice");
   free(dup);

   /* console 1's block holding 24 bytes where its state has 16 */
   big_len = (size_t)written;
   big     = (uint8_t*)malloc(big_len + 8);
   memcpy(big, buf, big_len);
   if (big_len == expect)
   {
      memcpy(big + cons1 + 16 + 24, buf + cons2, big_len - cons2);
      memset(big + cons1 + 16, 0xA1, 24);
      big[cons1 + 4] = 8 + 24;
      big_len       += 8;
   }
   session_check(!content_deserialize_state(big, big_len)
         && core0_unser == 2 && session_unser[1] == 1,
         "session blocks: an oversized console block unserialized a console");
   free(big);

   raw = (uint8_t*)malloc(mem);
   memcpy(raw, core_mem, mem);
   session_check(!content_deserialize_state(plain, plain_len)
         && !content_deserialize_state(raw, mem)
         && core0_unser == 2,
         "session blocks: a state without the console blocks loaded");
   free(raw);
   free(plain);

   session_check(!content_auto_save_state(auto_path)
         && file_size(auto_path) < 0,
         "session blocks: an auto state was saved in a session");

   session_len[2] = 0;
   session_check(content_get_serialized_size() == 0,
         "session blocks: states on with a console that cannot serialize");
   session_len[2] = 24;

   if (!session_failed)
      ok("session blocks: consoles 1+ save, load and check as CONS blocks");

   session_pending = 0;
   free(file_buf);
   filestream_delete(path);
   filestream_delete(auto_path);
}

static int run_default_lane(void)
{
   printf("== task_save.c I/O regression oracle ==\n");
   printf("   quantum %d B, tick budget %d us\n\n",
         TEST_SAVE_STATE_CHUNK, TEST_TICK_BUDGET_US);

   task_queue_init(false, msg_push_stub);

   test_budget_unlimited();
   test_budget_exhausted();
   test_roundtrip(0, "round-trip is byte-exact with an unexpired budget");
   test_roundtrip(TEST_TICK_BUDGET_US,
         "round-trip is byte-exact at one quantum per tick");
   test_close_waits_for_save();
   test_serialize_failure();
   test_failed_save_keeps_old();
   test_background_serialize_timing();
   test_background_blocks(false, false);
#ifdef HAVE_COMPRESSION
   test_background_blocks(true, false);
#endif
   test_open_failure();
   test_truncated_state();
   test_ruined_state();
   test_short_file();
   test_blocking_exclusion();
   test_undo_snapshot_reuses();
   test_undo_snapshot_grows();
   test_undo_snapshot_failure_keeps_previous();
   test_undo_allocates_nothing();
   test_notify_without_allocation();
   test_overwrite_keeps_slot(false);
   test_load_held_behind_save();
   test_load_waits_for_frames(false);
   test_pending_file_ownership();
   test_pruned_queued_backup();
   test_queued_conversion_failure();
   test_close_with_pending_load(false);
   test_close_after_backup(false);
   test_task_failure_recovery(false);
   test_ram_flush_retry(false);
   test_failed_save_keeps_thumbnail();
   test_refused_state_is_told();
   test_ram_load_keeps_sram();
   test_automatic_save_waits();
   test_unread_auto_state();
   test_kept_states();
   test_kept_states_drive();
   test_state_sized_once();
#ifdef HAVE_COMPRESSION
   test_undo_save_restores_file(false);
#endif
   test_backup_ownership(false);
   test_load_handoff(false, false);
#ifdef HAVE_COMPRESSION
   test_load_handoff(false, true);
#endif
   test_session_blocks();

   content_reset_savestate_backups();
   task_queue_deinit();
   free(core_mem);
   core_mem = NULL;
   return failures;
}

static int run_threaded_lane(void)
{
   printf("== task_save.c I/O regression oracle (threaded queue) ==\n\n");

   task_queue_init(true, msg_push_stub);

   test_threaded_roundtrip();
   test_state_synced();
   test_background_blocks(false, true);
#ifdef HAVE_COMPRESSION
   test_background_blocks(true, true);
#endif
   test_load_waits_for_frames(true);
   test_overwrite_keeps_slot(true);
   test_close_with_pending_load(true);
   test_close_after_backup(true);
   test_task_failure_recovery(true);
   test_ram_flush_retry(true);
#ifdef HAVE_COMPRESSION
   test_undo_save_restores_file(true);
#endif
   test_backup_ownership(true);
   test_load_handoff(true, false);
#ifdef HAVE_COMPRESSION
   test_load_handoff(true, true);
#endif

   content_reset_savestate_backups();
   task_queue_deinit();
   free(core_mem);
   core_mem = NULL;
   return failures;
}

int main(int argc, char *argv[])
{
   if (argc > 1 && strcmp(argv[1], "conc") == 0)
      run_threaded_lane();
   else
      run_default_lane();

   printf("\n%s\n", failures ? "FAILURES" : "all checks passed");
   return failures;
}
