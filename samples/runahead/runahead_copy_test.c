/* The run-ahead core-copy protocol, driven directly.
 *
 * The fragment of runahead.c between its BEGIN/END markers is
 * extracted verbatim at build time and included here. The VFS copy
 * it runs through is a stub that records every destination path it
 * is asked to open and can be told to refuse the open, so the
 * temporary-name generation is observable, and that hands its bytes
 * out one bounded step at a time, so the per-pass stepping is too;
 * the task queue and the shared I/O window are the real ones, the
 * queue built without threads so a pushed task runs when this thread
 * calls task_queue_check(). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include <boolean.h>
#include <streams/file_stream.h>
#include <queues/task_queue.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <dynamic/dylib.h>

#include "../../runloop.h"
#include "../../input/input_defines.h"
#include "../../runahead.h"
#include "../../core_instance.h"

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* --- the file system, stubbed ------------------------------------------ */

#define MAX_DST 64
/* Ten megabytes of source, so the 4MB step bound is reached more than
 * once and a copy cannot finish in a single step. */
#define COPY_SRC_BYTES  ((int64_t)10 * 1024 * 1024)

static char     *dst_paths[MAX_DST];
static unsigned  dst_count;
static unsigned  refuse_opens;       /* refuse the next N copy opens */
static unsigned  deleted;
static char      last_deleted[512];
static unsigned  copy_steps;         /* filestream_copy_step calls    */
static int64_t   copy_step_bound;    /* max_bytes of the last step    */
static unsigned  copy_closed_unfinished;
static char      copy_src[512];      /* the last copy's source        */

struct retro_vfs_copy_handle { int64_t left; bool done; };

struct retro_vfs_copy_handle *filestream_copy_begin(const char *src_path,
      const char *dst_path, unsigned flags)
{
   struct retro_vfs_copy_handle *c;
   (void)flags;
   strlcpy(copy_src, src_path, sizeof(copy_src));
   if (dst_count < MAX_DST)
      dst_paths[dst_count++] = strdup(dst_path);
   if (refuse_opens)
   {
      refuse_opens--;
      return NULL;
   }
   c       = (struct retro_vfs_copy_handle*)calloc(1, sizeof(*c));
   c->left = COPY_SRC_BYTES;
   return c;
}

int filestream_copy_step(struct retro_vfs_copy_handle *c, int64_t max_bytes,
      int64_t *bytes_done, int64_t *bytes_total)
{
   int64_t n = (max_bytes > 0 && max_bytes < c->left) ? max_bytes : c->left;
   copy_steps++;
   copy_step_bound = max_bytes;
   c->left        -= n;
   if (bytes_total)
      *bytes_total = COPY_SRC_BYTES;
   if (bytes_done)
      *bytes_done  = COPY_SRC_BYTES - c->left;
   if (c->left > 0)
      return RETRO_VFS_COPY_RUNNING;
   c->done = true;
   return RETRO_VFS_COPY_DONE;
}

/* Closing an unfinished copy removes the partial destination, which
 * the real VFS does itself rather than through filestream_delete -
 * counted separately here for the same reason. */
int filestream_copy_close(struct retro_vfs_copy_handle *c)
{
   int ret;
   if (!c)
      return -1;
   ret = c->done ? 0 : -1;
   if (!c->done)
      copy_closed_unfinished++;
   free(c);
   return ret;
}

/* The ELF reader's file calls, on the real file */
static unsigned file_opens, file_closes;
struct RFILE { FILE *fp; };

RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
   RFILE *f;
   FILE *fp;
   (void)mode;
   (void)hints;
   if (!(fp = fopen(path, "rb")))
      return NULL;
   if (!(f = (RFILE*)malloc(sizeof(*f))))
   {
      fclose(fp);
      return NULL;
   }
   f->fp = fp;
   file_opens++;
   return f;
}

int64_t filestream_seek(RFILE *f, int64_t offset, int seek_position)
{
   int whence = seek_position == RETRO_VFS_SEEK_POSITION_END ? SEEK_END
      : seek_position == RETRO_VFS_SEEK_POSITION_CURRENT ? SEEK_CUR : SEEK_SET;
   return fseek(f->fp, (long)offset, whence) == 0 ? 0 : -1;
}

int64_t filestream_read(RFILE *f, void *data, int64_t len)
{
   size_t n = fread(data, 1, (size_t)len, f->fp);
   return ferror(f->fp) ? -1 : (int64_t)n;
}

int filestream_close(RFILE *f)
{
   if (!f)
      return -1;
   fclose(f->fp);
   free(f);
   file_closes++;
   return 0;
}

/* The library calls, stubbed: a handle is a counter value, and every
 * open, close and delete is logged in order, so a test can see that a
 * library was closed before its file was deleted. */
static unsigned  lib_loads;
static unsigned  lib_closes;
static unsigned  lib_refuse;         /* refuse the next N opens       */
static char      last_loaded[512];
static char      fs_log[64];         /* 'L' open, 'C' close, 'D' delete */
static unsigned  fs_log_len;

static void fs_log_put(char c)
{
   if (fs_log_len < sizeof(fs_log) - 1)
   {
      fs_log[fs_log_len++] = c;
      fs_log[fs_log_len]   = '\0';
   }
}

dylib_t dylib_load(const char *path)
{
   strlcpy(last_loaded, path, sizeof(last_loaded));
   fs_log_put('L');
   if (lib_refuse)
   {
      lib_refuse--;
      return NULL;
   }
   return (dylib_t)(uintptr_t)(0x1000 + ++lib_loads);
}

dylib_t runloop_core_dylib_open(const char *path, bool quiet)
{
   return dylib_load(path);
}

void dylib_close(dylib_t lib)
{
   if (lib)
   {
      lib_closes++;
      fs_log_put('C');
   }
}

#ifdef HAVE_CORE_LOAD_CHECK
#include "../../core_load_check.h"

/* The load check's side: what the copy must match, and whether it does */
static enum core_load_copy copy_mode = CORE_LOAD_COPY_OFF;
static int      match_result;
static unsigned matches_made, matches_freed, match_steps;
static char     warned[160];
static char     match_src[512];   /* the running core's file to hash */

struct core_load_match { int left; char path[512]; };

enum core_load_copy core_load_check_copy_source(const char *path,
      struct core_load_source *src)
{
   (void)path;
   memset(src, 0, sizeof(*src));
   return copy_mode;
}

core_load_match_t *core_load_match_new(const char *copy_path,
      const char *src_path, const struct core_load_source *src)
{
   core_load_match_t *m = (core_load_match_t*)calloc(1, sizeof(*m));
   (void)src;
   if (!m)
      return NULL;
   strlcpy(match_src, src_path, sizeof(match_src));
   m->left = 3;
   strlcpy(m->path, copy_path, sizeof(m->path));
   matches_made++;
   return m;
}

int core_load_match_step(core_load_match_t *m)
{
   match_steps++;
   return --m->left > 0 ? 1 : match_result;
}

dylib_t core_load_match_load(core_load_match_t *m)
{
   return dylib_load(m->path);
}

void core_load_match_free(core_load_match_t *m)
{
   if (!m)
      return;
   matches_freed++;
   free(m);
}

void RARCH_WARN(const char *fmt, ...)
{
   strlcpy(warned, fmt, sizeof(warned));
}
#endif

#ifdef RUNAHEAD_INSTANCE_LOAD
#include "../../core_load_file.h"

/* What the running core draws with */
static struct retro_hw_render_callback hw_context;
struct retro_hw_render_callback *video_driver_get_hw_context(void)
{
   return &hw_context;
}

/* Android 6+'s second instance from the running core's own file: the
 * file the check hands over (NULL: none to load from), then the linker,
 * which can load a new instance (1), refuse (0), or hand back the
 * running one (2), as one that ignored the request would. */
static int      instance_file_mode;
static int      instance_lib_mode;
static unsigned instance_files, instance_closes, instance_loads;
static char     instance_path[512];
/* the path the check hands over, which the forced load reads */
static const char *instance_load_path = "/real/a_libretro.so";
static void     primary_run(void) { }
static void     instance_run(void) { }

core_file_t *core_load_check_instance_file(const char *path,
      char **load_path)
{
   *load_path = NULL;
   if (!instance_file_mode)
      return NULL;
   instance_files++;
   strlcpy(instance_path, path, sizeof(instance_path));
   *load_path = strdup(instance_load_path);
   return (core_file_t*)(uintptr_t)(0x3000 + instance_files);
}

void core_file_close(core_file_t *f)
{
   if (f)
      instance_closes++;
}

static char instance_loaded_by[512];

dylib_t core_load_file_instance(core_file_t *f, const char *path)
{
   (void)f;
   strlcpy(instance_loaded_by, path, sizeof(instance_loaded_by));
   instance_loads++;
   if (!instance_lib_mode)
      return NULL;
   return (dylib_t)(uintptr_t)(instance_lib_mode == 2 ? 0x1fff : 0x2000);
}

/* On the thread that will call into it, as it is handed over */
static unsigned instance_adopts;
void core_load_file_instance_adopt(dylib_t lib)
{
   if ((uintptr_t)lib == 0x2000)
      instance_adopts++;
}

function_t dylib_proc(dylib_t lib, const char *proc)
{
   (void)proc;
   return (uintptr_t)lib == 0x1fff ? primary_run : instance_run;
}

/* A refusal says why, once: the linker's reason as dylib_error has it */
static unsigned instance_refusals_logged;
char *dylib_error(void) { return (char*)"no namespace left"; }
void RARCH_LOG(const char *fmt, ...)
{
   if (strstr(fmt, "No second instance"))
      instance_refusals_logged++;
}

static void reset_instance(int file_mode, int lib_mode)
{
   instance_file_mode = file_mode;
   instance_lib_mode  = lib_mode;
   instance_files     = instance_closes = instance_loads = 0;
   instance_refusals_logged = 0;
   instance_adopts    = 0;
   instance_path[0]   = '\0';
}

/* Android's check of a core's path: refused, or resolved to
 * resolved_to (the path itself when NULL) */
static bool        resolve_refused;
static const char *resolved_to;
bool android_core_path_resolve(const char *path, char *s, size_t len)
{
   if (resolve_refused || !path || !*path)
   {
      if (len)
         *s = '\0';
      return false;
   }
   return strlcpy(s, resolved_to ? resolved_to : path, len) < len;
}
#endif

int filestream_delete(const char *path) { deleted++; fs_log_put('D'); strlcpy(last_deleted, path, sizeof(last_deleted)); return 0; }
bool path_mkdir(const char *dir) { (void)dir; return true; }

static runloop_state_t test_runloop;
runloop_state_t *runloop_state_get_ptr(void) { return &test_runloop; }

/* The two static helpers the fragment leans on from above it. The
 * temp dir is the one the harness names. */
static void strcat_alloc(char **dst, const char *s)
{
   size_t dl = *dst ? strlen(*dst) : 0, sl = s ? strlen(s) : 0;
   char *tmp = (char*)realloc(*dst, dl + sl + 1);
   if (!tmp) return;
   memcpy(tmp + dl, s ? s : "", sl + 1);
   *dst = tmp;
}
static char *get_tmpdir_alloc(const char *override_dir)
{
   return strdup(override_dir ? override_dir : "/tmpdir");
}
/* Whether the temp dir counts as ours alone; a case clears it. */
static bool tmp_dir_private = true;
static bool runahead_tmp_dir_private(const char *dir)
{
   (void)dir;
   return tmp_dir_private;
}

/* The fragment's clock, which seeds its temporary names: pinned, so a
 * case can try the seconds a name generator would trip on. */
static time_t test_now = 1763300000;
static time_t test_time(time_t *t)
{
   if (t)
      *t = test_now;
   return test_now;
}

/* The fragment, verbatim from runahead.c; the instance build is
 * Android's */
#define time(t) test_time(t)
#ifdef RUNAHEAD_INSTANCE_LOAD
#define ANDROID 1
#else
/* the copy alone, as a build with no second instance from the file */
#undef CORE_LOAD_FILE_INSTANCE
#endif
#include "runahead_copy_fragment.c"
#undef time
#undef ANDROID
/* The preempt analog-mask bit rule, verbatim from runahead.c. */
#include "preempt_mask_fragment.c"
/* The dense input cache and the preempt slab, verbatim from runahead.c. */
#include "dense_cache_fragment.c"
#include "preempt_slab_fragment.c"

/* The input list, verbatim from runahead.c, with its reallocs routed
 * through one that can be told to fail the Nth call. */
static unsigned list_realloc_fail_at;
static unsigned list_realloc_calls;
static void *list_realloc(void *ptr, size_t len)
{
   list_realloc_calls++;
   if (list_realloc_fail_at && list_realloc_calls == list_realloc_fail_at)
      return NULL;
   return realloc(ptr, len);
}
#define realloc list_realloc
#include "input_list_fragment.c"
#undef realloc

/* The dense cache: every common tuple has a slot, distinct per tuple;
 * everything else is refused to the list; a set then get reads back. */
static void t_dense_cache(void)
{
   runahead_dense_cache_t *c = (runahead_dense_cache_t*)calloc(1, sizeof(*c));
   unsigned port, id, index;
   int16_t *slot;
   printf("   input_set_get: the dense cache's slots and its refusals\n");
   for (port = 0; port < MAX_USERS; port++)
   {
      for (id = 0; id < 16; id++)
      {
         slot = runahead_dense_slot(c, port, RETRO_DEVICE_JOYPAD, 0, id);
         CHECK(slot != NULL, "joypad port %u id %u has no slot", port, id);
         if (slot) *slot = (int16_t)(port * 100 + id);
      }
      slot = runahead_dense_slot(c, port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
      CHECK(slot != NULL, "joypad port %u mask has no slot", port);
      for (index = 0; index < 3; index++)
         for (id = 0; id < 16; id++)
            CHECK(runahead_dense_slot(c, port, RETRO_DEVICE_ANALOG, index, id) != NULL,
                  "analog port %u index %u id %u has no slot", port, index, id);
   }
   for (port = 0; port < MAX_USERS; port++)
      for (id = 0; id < 16; id++)
         CHECK(*runahead_dense_slot(c, port, RETRO_DEVICE_JOYPAD, 0, id) == (int16_t)(port * 100 + id),
               "joypad port %u id %u read back wrong", port, id);
   /* Distinct: the mask slot is not a button's, analog is not joypad's. */
   CHECK(runahead_dense_slot(c, 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK)
         != runahead_dense_slot(c, 0, RETRO_DEVICE_JOYPAD, 0, 15), "the mask shares a button's slot");
   CHECK(runahead_dense_slot(c, 0, RETRO_DEVICE_ANALOG, 0, 0)
         != runahead_dense_slot(c, 0, RETRO_DEVICE_JOYPAD, 0, 0), "analog shares joypad's slot");
   /* Refused to the list: subclassed devices, other indexes and ids,
    * ports past the table, keyboards and pointers. */
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_JOYPAD, 1, 0), "joypad index 1 was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_JOYPAD, 0, 16), "joypad id 16 was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_JOYPAD, 0, 255), "joypad id 255 was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_ANALOG, 3, 0), "analog index 3 was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_ANALOG, 0, 16), "analog id 16 was given a slot");
   CHECK(!runahead_dense_slot(c, MAX_USERS, RETRO_DEVICE_JOYPAD, 0, 0), "port MAX_USERS was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_KEYBOARD, 0, 0), "a keyboard was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_POINTER, 0, 0), "a pointer was given a slot");
   CHECK(!runahead_dense_slot(c, 0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 1), 0, 0), "a subclassed joypad was given a slot");
   CHECK(!runahead_dense_slot(NULL, 0, RETRO_DEVICE_JOYPAD, 0, 0), "a NULL cache gave a slot");
   /* A frame of polls as a core makes them: informational timing. */
   {
      struct timespec t0, t1;
      unsigned rep, polls = 0;
      volatile int16_t sink = 0;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      for (rep = 0; rep < 20000; rep++)
         for (port = 0; port < 2; port++)
            for (id = 0; id < 16; id++)
            {
               int16_t *sl = runahead_dense_slot(c, port, RETRO_DEVICE_JOYPAD, 0, id);
               sink += *sl; *sl = sink; polls++;
            }
      clock_gettime(CLOCK_MONOTONIC, &t1);
      printf("      %.1f ns per poll, two joypads, get then set (informational)\n",
            ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / polls);
   }
   free(c);
}

/* The slab: N buffers inside one allocation, contiguous at state_size
 * strides, freed by freeing the first; an impossible product refused. */
static void t_preempt_slab(void)
{
   void *buffer[MAX_RUNAHEAD_FRAMES];
   unsigned i;
   size_t ss = 1000;
   printf("   preempt_slab: one allocation for all frames\n");
   memset(buffer, 0, sizeof(buffer));
   CHECK(preempt_slab_alloc(buffer, 6, ss), "a slab of six was refused");
   for (i = 1; i < 6; i++)
      CHECK((uint8_t*)buffer[i] == (uint8_t*)buffer[0] + i * ss, "buffer %u is not at its stride", i);
   for (i = 0; i < 6; i++)
      memset(buffer[i], (int)i, ss);
   for (i = 0; i < 6; i++)
      CHECK(((uint8_t*)buffer[i])[ss - 1] == (uint8_t)i, "buffer %u's bytes were shared", i);
   free(buffer[0]);
   CHECK(!preempt_slab_alloc(buffer, 0, ss), "zero frames was accepted");
   CHECK(!preempt_slab_alloc(buffer, 6, 0), "a zero state size was accepted");
   CHECK(!preempt_slab_alloc(buffer, 6, ((size_t)-1) / 2), "a product past SIZE_MAX was accepted");
}

/* RA-01: an (index, id) with no bit is rejected, never folded onto a
 * bit that exists; the valid ones land where the reader looks. */
static void t_analog_mask_bit(void)
{
   unsigned bit;
   printf("   shift_reject: analog (index, id) pairs with no bit are refused\n");
   CHECK(preempt_analog_mask_bit(0, 0, &bit) && bit == 0, "left X");
   CHECK(preempt_analog_mask_bit(0, 1, &bit) && bit == 1, "left Y");
   CHECK(preempt_analog_mask_bit(1, 0, &bit) && bit == 2, "right X");
   CHECK(preempt_analog_mask_bit(1, 1, &bit) && bit == 3, "right Y");
   CHECK(preempt_analog_mask_bit(2, 0, &bit) && bit == 4, "button 0");
   CHECK(preempt_analog_mask_bit(2, 15, &bit) && bit == 19, "button 15");
   CHECK(!preempt_analog_mask_bit(2, 16, &bit), "button 16 has no bit");
   CHECK(!preempt_analog_mask_bit(0, 2, &bit), "stick id 2 has no bit");
   CHECK(!preempt_analog_mask_bit(3, 0, &bit), "index 3 has no bit");
   CHECK(!preempt_analog_mask_bit(~0u, 0, &bit), "index ~0 has no bit");
   CHECK(!preempt_analog_mask_bit(0, ~0u, &bit), "id ~0 has no bit");
   /* The old expression: id + index * 2 with index 16 and id 0 is a
    * shift of 32, undefined; with index 15, id 1, bit 31 aliased a
    * button. Neither is a bit now. */
   CHECK(!preempt_analog_mask_bit(16, 0, &bit), "(16, 0) has no bit");
   CHECK(!preempt_analog_mask_bit(15, 1, &bit), "(15, 1) has no bit");
}

static void reset_fs(void)
{
   unsigned i;
   for (i = 0; i < dst_count; i++) free(dst_paths[i]);
   dst_count = 0; refuse_opens = 0; deleted = 0; last_deleted[0] = '\0';
   copy_steps = 0; copy_step_bound = 0; copy_closed_unfinished = 0;
   copy_src[0] = '\0';
   lib_loads = 0; lib_closes = 0; lib_refuse = 0; last_loaded[0] = '\0';
   fs_log[0] = '\0'; fs_log_len = 0;
}

/* The handler opens on its first pass and only then moves bytes, so a
 * copy is never done in one pass; run the queue until the callback
 * that frees the pipeline has run. */
static void run_copy_to_completion(void)
{
   unsigned pass;
   for (pass = 0; pass < 16 && runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT]; pass++)
      task_queue_check();
}

/* --- cases ------------------------------------------------------------ */

/* RA-02: successive attempts must try distinct names. Locked once the
 * generator advances; until then reported, not failed. */
static bool names_advance = true;

static void t_lcg_names(void)
{
   char *tmp = NULL;
   struct retro_vfs_copy_handle *copy;
   unsigned i, distinct = 0;
   printf("   lcg_collision_walk: the first four candidates refused, the fifth taken\n");
   reset_fs();
   refuse_opens = 4;
   tmp = strdup("core_libretro.so");
   copy = copy_begin_with_random_name(&tmp, "/tmpdir", "/cores/core_libretro.so");
   CHECK(copy != NULL, "no copy was opened once a candidate was free");
   CHECK(dst_count == 5, "%u candidates tried, expected 5", dst_count);
   CHECK(copy_steps == 0, "%u bytes-moving steps ran inside the open", copy_steps);
   for (i = 1; i < dst_count; i++)
      if (strcmp(dst_paths[i], dst_paths[0]) != 0) distinct++;
   if (names_advance)
      CHECK(distinct == dst_count - 1, "only %u of %u candidates differed from the first", distinct, dst_count - 1);
   else if (distinct != dst_count - 1)
      printf("      (candidates did not advance: %u of %u distinct - generator not yet fixed)\n", distinct + 1, dst_count);
   CHECK(tmp && strstr(tmp, "/tmpdir" PATH_DEFAULT_SLASH() "tmp") && strstr(tmp, ".so"), "the chosen path is %s", tmp ? tmp : "(null)");
   if (copy)
      filestream_copy_close(copy);
   free(tmp);
}

static void t_lcg_all_fail(void)
{
   char *tmp = strdup("core_libretro.so");
   struct retro_vfs_copy_handle *copy;
   printf("   lcg_all_fail: every candidate refused\n");
   reset_fs();
   refuse_opens = 1000;
   copy = copy_begin_with_random_name(&tmp, "/tmpdir", "/cores/core_libretro.so");
   CHECK(!copy, "a copy was opened with every candidate refused");
   CHECK(dst_count == 30, "%u attempts, expected 30", dst_count);
   free(tmp);
}

/* Every one of the 30 tries is a name not tried before, whatever second
 * seeds them: the seeds include ones where a generator stepping its own
 * state repeats a name within five tries, and a sweep around them. */
static void t_lcg_names_distinct(void)
{
   static const time_t seeds[] = { 1763301810, 1763302847, 1763309908,
      1763319426, 1763354342 };
   time_t   saved = test_now;
   unsigned s, i, j, repeats = 0, first = 0;
   time_t   bad   = 0;
   printf("   lcg_names_distinct: 30 distinct names for every seed\n");
   for (s = 0; s < sizeof(seeds) / sizeof(seeds[0]) + 4000; s++)
   {
      char *tmp = strdup("core_libretro.so");
      struct retro_vfs_copy_handle *copy;
      test_now = s < sizeof(seeds) / sizeof(seeds[0])
         ? seeds[s] : (time_t)1763300000 + (time_t)s * 7;
      reset_fs();
      refuse_opens = 1000;
      copy = copy_begin_with_random_name(&tmp, "/tmpdir",
            "/cores/core_libretro.so");
      if (copy)
         filestream_copy_close(copy);
      for (i = 0; i < dst_count; i++)
         for (j = i + 1; j < dst_count; j++)
            if (!strcmp(dst_paths[i], dst_paths[j]))
            {
               if (!repeats++)
               {
                  bad   = test_now;
                  first = j;
               }
            }
      free(tmp);
   }
   test_now = saved;
   reset_fs();
   CHECK(!repeats, "%u repeated names; seed %ld repeats one at try %u",
         repeats, (long)bad, first + 1);
}

/* The protocol: poll pushes a task; the task runs in task_queue_check;
 * the callback publishes; the next poll returns the path. */
static void t_copy_protocol(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   copy protocol: pending, then ready, one task at a time\n");
   reset_fs();
   task_queue_init(false, NULL);
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "first poll returned %d, not PENDING", (int)st);
   CHECK(runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT], "a task was not marked pending");
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "second poll before the task ran returned %d", (int)st);
   task_queue_check();                                     /* pass one: the destination is opened */
   CHECK(runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT], "the task finished in the pass that only opens the copy");
   CHECK(lib_loads == 0, "the library was opened before its copy existed");
   CHECK(dst_count == 1, "%u copies opened for one poll sequence", dst_count);
   CHECK(copy_steps == 0, "%u bytes-moving steps ran in the opening pass", copy_steps);
   run_copy_to_completion();                               /* the copy runs, the callback publishes */
   CHECK(!runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT], "pending still set after the task ran");
   CHECK(dst_count == 1, "%u copies made for one poll sequence", dst_count);
   /* Every step is bounded: a 10MB source cannot be one 10MB call. */
   CHECK(copy_steps >= 3, "a %lldMB source was moved in %u step(s)",
         (long long)(COPY_SRC_BYTES >> 20), copy_steps);
   CHECK(copy_step_bound == RUNAHEAD_COPY_STEP_BYTES,
         "a step was offered %lld bytes, not the step bound", (long long)copy_step_bound);
   /* The task opened the copy, once, before the callback published */
   CHECK(lib_loads == 1, "the copy was opened %u times by the task", lib_loads);
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && out != NULL, "poll after completion returned %d", (int)st);
   CHECK(lib != NULL, "the opened copy was not handed over");
   CHECK(out && string_is_equal(last_loaded, out),
         "the task opened %s, not the copy %s", last_loaded, out ? out : "(null)");
   CHECK(lib_loads == 1 && lib_closes == 0,
         "handing over opened or closed a library (%u opens, %u closes)",
         lib_loads, lib_closes);
   if (out) free(out);
   task_queue_deinit();
}

/* A copy the task cannot open is still published, with no handle:
 * the caller opens the path itself and reports the loader's error. */
static void t_open_refused(void)
{
   char *out   = NULL;
   dylib_t lib = (dylib_t)1;
   enum runahead_copy_status st;
   printf("   open_refused: the copy is published without a handle\n");
   reset_fs();
   task_queue_init(false, NULL);
   lib_refuse = 1;
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && out != NULL,
         "a copy that would not open was not published: %d", (int)st);
   CHECK(lib == NULL, "a handle was handed over for a refused open");
   CHECK(deleted == 0, "the copy was deleted");
   if (out) free(out);
   task_queue_deinit();
}

static void t_generation_discard(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   copy_generation_discard: a reset while the task is in flight\n");
   reset_fs();
   task_queue_init(false, NULL);
   st = runahead_copy_poll("/cores/b_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "poll returned %d", (int)st);
   runahead_copy_reset(true);          /* generation bumps; the in-flight result must be dropped */
   run_copy_to_completion();
   CHECK(!runahead_copy_slot_done[CORE_INSTANCE_SHADOW_SLOT], "a stale result was published after a reset");
   CHECK(deleted >= 1, "the stale temp file was not deleted");
   CHECK(string_is_equal(fs_log, "LCD"),
         "the stale copy went %s, not opened, closed, then deleted", fs_log);
   st = runahead_copy_poll("/cores/b_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "poll after a discarded result returned %d, not a fresh PENDING", (int)st);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/b_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY, "the fresh copy did not complete: %d", (int)st);
   if (out) free(out);
   task_queue_deinit();
}

static void t_stale_src(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   stale_src_reset: a result for core A is dropped when core B is polled\n");
   reset_fs();
   task_queue_init(false, NULL);
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   CHECK(runahead_copy_slot_done[CORE_INSTANCE_SHADOW_SLOT], "core A's copy did not publish");
   st = runahead_copy_poll("/cores/b_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "polling core B returned %d, not PENDING", (int)st);
   CHECK(deleted >= 1, "core A's temp file was not deleted");
   CHECK(string_is_equal(fs_log, "LCD"),
         "core A's copy went %s, not opened, closed, then deleted", fs_log);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/b_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY, "core B's copy did not complete: %d", (int)st);
   if (out) free(out);
   task_queue_deinit();
}

/* RETR-0006: a temp dir someone else could write to (a shared /tmp
 * where another user made retroarch_temp first) is never copied into. */
static void t_tmp_dir_not_private(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   tmp_dir_not_private: no copy into a temp dir others can write\n");
   reset_fs();
   task_queue_init(false, NULL);
   tmp_dir_private = false;
   runahead_copy_poll("/cores/c_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   CHECK(dst_count == 0, "%u copies opened in a temp dir that is not private", dst_count);
   st = runahead_copy_poll("/cores/c_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st != RUNAHEAD_COPY_READY, "a copy was reported ready");
   CHECK(lib == NULL, "a core was loaded from a temp dir that is not private");
   tmp_dir_private = true;
   if (out) free(out);
   runahead_copy_reset(true);
   run_copy_to_completion();
   task_queue_deinit();
}

/* Values the input logging recorded read back per tuple and id: past
 * the list's first growths, across a state that grows under ids it
 * already holds, and with unknown tuples and ids reading 0. */
static void t_input_list(void)
{
   unsigned port;
   runahead_input_list_t *list = &runahead_input_list;

   printf("   input_list: tuples outside the dense cache read back\n");
   list_realloc_fail_at = 0;
   runahead_dense       = (runahead_dense_cache_t*)calloc(1, sizeof(*runahead_dense));

   for (port = 0; port < 20; port++)
      runahead_input_state_set_last(port,
            RETRO_DEVICE_KEYBOARD, 0, 300, (int16_t)(1000 + port));
   runahead_input_state_set_last(0, RETRO_DEVICE_POINTER, 0, 3, 7);
   runahead_input_state_set_last(0, RETRO_DEVICE_POINTER, 0, 100, 9);
   runahead_input_state_set_last(1, RETRO_DEVICE_JOYPAD, 0, 4, 5);

   CHECK(list->size == 21, "list holds %u tuples, expected 21", list->size);
   for (port = 0; port < 20; port++)
      CHECK(input_state_get_last(port, RETRO_DEVICE_KEYBOARD, 0, 300) == (int16_t)(1000 + port),
            "keyboard port %u read back wrong", port);
   CHECK(input_state_get_last(0, RETRO_DEVICE_POINTER, 0, 3)   == 7,
         "pointer id 3 lost when the state grew for id 100");
   CHECK(input_state_get_last(0, RETRO_DEVICE_POINTER, 0, 100) == 9, "pointer id 100");
   CHECK(input_state_get_last(0, RETRO_DEVICE_POINTER, 0, 50)  == 0, "unset id read nonzero");
   CHECK(input_state_get_last(0, RETRO_DEVICE_POINTER, 0, 60000) == 0, "id past the state read nonzero");
   CHECK(input_state_get_last(5, RETRO_DEVICE_POINTER, 0, 3)   == 0, "unknown tuple read nonzero");
   CHECK(input_state_get_last(1, RETRO_DEVICE_JOYPAD, 0, 4)    == 5, "dense tuple");
   CHECK(!runahead_input_list_find(list, 1, RETRO_DEVICE_JOYPAD, 0),
         "a dense tuple went to the list");

   runahead_input_list_free(list);
   CHECK(!list->elems && !list->size && !list->cap, "free left the list set");
   free(runahead_dense);
   runahead_dense = NULL;
}

/* Every realloc the list makes, failing in turn: the write is dropped,
 * nothing reads freed or unallocated memory, and later writes land. */
static void t_input_list_oom(void)
{
   unsigned n, port, total;
   runahead_input_list_t *list = &runahead_input_list;

   printf("   input_list: every realloc failing in turn\n");

   list_realloc_fail_at = 0;
   list_realloc_calls   = 0;
   for (port = 0; port < 12; port++)
      runahead_input_state_set_last(port,
            RETRO_DEVICE_POINTER, 0, port * 20, 1);
   total = list_realloc_calls;
   runahead_input_list_free(list);

   for (n = 1; n <= total; n++)
   {
      list_realloc_fail_at = n;
      list_realloc_calls   = 0;
      for (port = 0; port < 12; port++)
      {
         runahead_input_state_set_last(port,
               RETRO_DEVICE_POINTER, 0, port * 20, 1);
         (void)input_state_get_last(port, RETRO_DEVICE_POINTER, 0, port * 20);
      }
      list_realloc_fail_at = 0;
      for (port = 0; port < 12; port++)
      {
         runahead_input_state_set_last(port,
               RETRO_DEVICE_POINTER, 0, port * 20, 2);
         CHECK(input_state_get_last(port, RETRO_DEVICE_POINTER, 0, port * 20) == 2,
               "realloc %u failed: port %u not recorded afterwards", n, port);
      }
      runahead_input_list_free(list);
   }
}

#ifdef HAVE_CORE_LOAD_CHECK
static void t_check_match(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   check_match: the copy loads once it matches, from the file hashed\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode    = CORE_LOAD_COPY_CHECK;
   match_result = 0;
   matches_made = matches_freed = match_steps = 0;
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && lib != NULL, "a matching copy was not handed over: %d", (int)st);
   CHECK(matches_made == 1 && matches_freed == 1, "%u matches made, %u freed", matches_made, matches_freed);
   CHECK(match_steps >= 3, "the match ran in %u step(s)", match_steps);
   CHECK(lib_loads == 1, "the copy was opened %u times", lib_loads);
   if (out) free(out);
   copy_mode = CORE_LOAD_COPY_OFF;
   task_queue_deinit();
}

static void t_check_mismatch(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   check_mismatch: no second instance, the copy deleted\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode    = CORE_LOAD_COPY_CHECK;
   match_result = -1;
   warned[0]    = '\0';
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE, "a copy that didn't match gave %d", (int)st);
   CHECK(lib_loads == 0, "a copy that didn't match was opened");
   CHECK(deleted == 1, "the copy that didn't match was left on disk (%u deletes)", deleted);
   CHECK(strstr(warned, "doesn't match") != NULL, "no log line said why");
   copy_mode = CORE_LOAD_COPY_OFF;
   task_queue_deinit();
}

/* Never READY without a library: secondary_core_create() would open the
 * copy by path, through the gate, as a load of its own */
static void t_check_noload(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   check_noload: a matching copy that won't load is not handed over\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode    = CORE_LOAD_COPY_CHECK;
   match_result = 0;
   lib_refuse   = 1;
   warned[0]    = '\0';
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE, "a copy that won't load gave %d", (int)st);
   CHECK(deleted == 1, "the copy that won't load was left on disk (%u deletes)", deleted);
   CHECK(strstr(warned, "won't load") != NULL, "no log line said why");
   copy_mode = CORE_LOAD_COPY_OFF;
   task_queue_deinit();
}

#ifdef RUNAHEAD_INSTANCE_LOAD
/* A new instance of the running core's file: no copy opened, nothing
 * hashed, READY with no path, and nothing deleted at teardown */
static void t_instance_load(void)
{
   char *out   = (char*)1;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   instance_load: the second instance from the core's own file\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode    = CORE_LOAD_COPY_CHECK;
   matches_made = matches_freed = match_steps = 0;
   reset_instance(1, 1);
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "first poll returned %d", (int)st);
   CHECK(instance_files == 1 && string_is_equal(instance_path, "/cores/a_libretro.so"),
         "%u instance files taken, for %s", instance_files, instance_path);
   task_queue_check();
   CHECK(!runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT], "the load took more than its one pass");
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY, "poll after the load returned %d", (int)st);
   CHECK(out == NULL, "an instance was handed over with a path to delete");
   CHECK((uintptr_t)lib == 0x2000, "the new instance was not handed over");
   CHECK(dst_count == 0 && copy_steps == 0, "%u copies opened, %u steps", dst_count, copy_steps);
   CHECK(matches_made == 0, "%u matches made for an instance", matches_made);
   CHECK(instance_loads == 1 && instance_closes == 1,
         "%u loads, %u file closes", instance_loads, instance_closes);
   CHECK(string_is_equal(instance_loaded_by, "/real/a_libretro.so"),
         "loaded by %s, not the path the check gave", instance_loaded_by);
   runahead_copy_reset(true);
   CHECK(deleted == 0, "%u files deleted for an instance", deleted);
   copy_mode = CORE_LOAD_COPY_OFF;
   reset_instance(0, 0);
   task_queue_deinit();
}

/* An older linker refuses, one that ignored the request hands back the
 * running instance (closed again), or there is no file to load from:
 * the copy is made as before */
static void t_instance_fallback(int file_mode, int lib_mode, const char *what)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   instance_fallback: %s, the copy made\n", what);
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode    = CORE_LOAD_COPY_CHECK;
   match_result = 0;
   matches_made = matches_freed = match_steps = 0;
   reset_instance(file_mode, lib_mode);
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && out != NULL && lib != NULL,
         "the copy was not handed over: %d", (int)st);
   CHECK(dst_count == 1 && matches_made == 1, "%u copies, %u matches", dst_count, matches_made);
   CHECK(instance_loads == (file_mode ? 1u : 0u), "%u instance loads", instance_loads);
   CHECK(instance_closes == instance_files, "%u files taken, %u closed",
         instance_files, instance_closes);
   CHECK(lib_closes == (lib_mode == 2 ? 1u : 0u),
         "%u libraries closed", lib_closes);
   CHECK(instance_refusals_logged == (file_mode && !lib_mode ? 1u : 0u),
         "%u refusals logged", instance_refusals_logged);
   if (out) free(out);
   copy_mode = CORE_LOAD_COPY_OFF;
   reset_instance(0, 0);
   task_queue_deinit();
}

/* With no running retro_run to tell them apart, an instance is never
 * taken: it could be the running one */
static void t_instance_no_primary(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   instance_no_primary: nothing to compare with, the copy made\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode    = CORE_LOAD_COPY_CHECK;
   match_result = 0;
   reset_instance(1, 1);
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && out != NULL, "the copy was not made: %d", (int)st);
   CHECK(lib_closes == 1, "the unverified instance was kept (%u closes)", lib_closes);
   if (out) free(out);
   copy_mode = CORE_LOAD_COPY_OFF;
   reset_instance(0, 0);
   task_queue_deinit();
}

/* A teardown before the load's callback: the instance is closed, and
 * no file deleted, as it has no path */
static void t_instance_discard(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   printf("   instance_discard: a reset while the load is in flight\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode = CORE_LOAD_COPY_CHECK;
   reset_instance(1, 1);
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   runahead_copy_reset(true);
   run_copy_to_completion();
   CHECK(!runahead_copy_slot_done[CORE_INSTANCE_SHADOW_SLOT], "a stale instance was published");
   CHECK(lib_closes == 1 && deleted == 0, "%u closes, %u deletes", lib_closes, deleted);
   CHECK(instance_closes == 1, "%u file closes", instance_closes);
   copy_mode = CORE_LOAD_COPY_OFF;
   reset_instance(0, 0);
   task_queue_deinit();
}

/* No instance: the copy reads, and with checks on the match hashes,
 * the file the core's path resolves to now, as the core's open did,
 * under the core's own name; none once the path no longer resolves
 * into the app's folders */
static void t_android_copy_resolved(enum core_load_copy mode)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   android_copy_resolved: the copy reads the core's resolved path%s\n",
         mode == CORE_LOAD_COPY_CHECK ? ", the match hashes it" : "");
   reset_fs();
   task_queue_init(false, NULL);
   reset_instance(0, 0);
   copy_mode    = mode;
   match_result = 0;
   match_src[0] = '\0';
   resolved_to  = "/data/user/0/pkg/lib/liba.so";
   runahead_copy_poll("/data/data/pkg/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/data/data/pkg/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && out != NULL, "the copy was not handed over: %d", (int)st);
   CHECK(string_is_equal(copy_src, resolved_to), "the copy read %s, not %s", copy_src, resolved_to);
   CHECK(out && string_is_equal(path_basename(out), "a_libretro.so"), "the copy is %s", out ? out : "(null)");
   CHECK(mode != CORE_LOAD_COPY_CHECK || string_is_equal(match_src, resolved_to),
         "the match hashed %s, not %s", match_src, resolved_to);
   if (out) free(out);
   copy_mode   = CORE_LOAD_COPY_OFF;
   resolved_to = NULL;
   task_queue_deinit();
}

static void t_android_copy_refused(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   android_copy_refused: no copy of a path the check refuses\n");
   reset_fs();
   task_queue_init(false, NULL);
   reset_instance(0, 0);
   warned[0]       = '\0';
   resolve_refused = true;
   runahead_copy_poll("/data/data/pkg/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/data/data/pkg/cores/a_libretro.so", "/tmpdir",
         (function_t)primary_run, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE, "poll gave %d", (int)st);
   CHECK(dst_count == 0 && lib_loads == 0, "%u copies opened, %u libraries", dst_count, lib_loads);
   CHECK(strstr(warned, "own folders") != NULL, "no log line said why");
   if (out) free(out);
   resolve_refused = false;
   task_queue_deinit();
}
#endif

static void t_check_unknown(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   enum runahead_copy_status st;
   printf("   check_unknown: no copy of a core the check doesn't know\n");
   reset_fs();
   task_queue_init(false, NULL);
   copy_mode = CORE_LOAD_COPY_NONE;
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", NULL, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE, "poll gave %d", (int)st);
   CHECK(!runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT], "a copy task was pushed");
   CHECK(dst_count == 0, "%u copies opened", dst_count);
   copy_mode = CORE_LOAD_COPY_OFF;
   task_queue_deinit();
}
#endif

/* --- session consoles: a load per target slot ------------------------ */

#ifdef RUNAHEAD_INSTANCE_LOAD
#define TEST_PRIMARY_RUN ((function_t)primary_run)
#else
#define TEST_PRIMARY_RUN NULL
#endif

static bool consoles_pending(void)
{
   return runahead_copy_task_pending[2] || runahead_copy_task_pending[3]
      || runahead_copy_task_pending[4];
}

static void run_consoles_to_completion(void)
{
   unsigned pass;
   for (pass = 0; pass < 32 && consoles_pending(); pass++)
      task_queue_check();
}

#ifdef __ELF__
/* A minimal ELF32 image in host byte order: the null section, a string
 * table, and a dynamic symbol table of the null symbol and one bound
 * bind */
static bool write_elf32(const char *path, unsigned bind)
{
   uint8_t img[52 + 3 * 40 + 2 * 16];
   uint16_t v16;
   uint32_t v32;
   const uint16_t one = 1;
   uint8_t *dynsym    = img + 52 + 2 * 40;
   FILE *fp;
   memset(img, 0, sizeof(img));
   memcpy(img, "\177ELF", 4);
   img[4] = 1;                                 /* 32-bit */
   img[5] = *(const uint8_t*)&one ? 1 : 2;     /* host byte order */
   img[6] = 1;
   v32 = 52;           memcpy(img + 32, &v32, 4);     /* e_shoff */
   v16 = 40;           memcpy(img + 46, &v16, 2);     /* e_shentsize */
   v16 = 3;            memcpy(img + 48, &v16, 2);     /* e_shnum */
   v32 = 3;            memcpy(img + 52 + 40 + 4, &v32, 4);  /* SHT_STRTAB */
   v32 = 11;           memcpy(dynsym + 4, &v32, 4);   /* SHT_DYNSYM */
   v32 = 52 + 3 * 40;  memcpy(dynsym + 16, &v32, 4);  /* sh_offset */
   v32 = 2 * 16;       memcpy(dynsym + 20, &v32, 4);  /* sh_size */
   v32 = 16;           memcpy(dynsym + 36, &v32, 4);  /* sh_entsize */
   img[52 + 3 * 40 + 16 + 12] = (uint8_t)((bind << 4) | 1);  /* st_info */
   if (!(fp = fopen(path, "wb")))
      return false;
   v32 = (uint32_t)fwrite(img, 1, sizeof(img), fp);
   return fclose(fp) == 0 && v32 == sizeof(img);
}

/* Both classes: the harness's two built cores, and 32-bit images */
static void t_elf_gnu_unique(void)
{
   static const char elf32[] = "elf32_unique_image.so";
   printf("   elf_gnu_unique: a GNU-unique symbol found, none in a plain core\n");
   file_opens = file_closes = 0;
   CHECK(runahead_elf_gnu_unique("unique_core.so") == 1, "GNU unique: not found");
   CHECK(runahead_elf_gnu_unique("plain_core.so") == 0, "GNU unique: found in a core without one");
   CHECK(runahead_elf_gnu_unique("no_such_core.so") == -1, "a missing file was read");
   CHECK(runahead_elf_gnu_unique("Makefile") == -1, "a text file was read as ELF");
   CHECK(write_elf32(elf32, 10), "the 32-bit image was not written");
   CHECK(runahead_elf_gnu_unique(elf32) == 1, "GNU unique: not found in a 32-bit image");
   CHECK(write_elf32(elf32, 1), "the 32-bit image was not written");
   CHECK(runahead_elf_gnu_unique(elf32) == 0, "GNU unique: found in a 32-bit image without one");
   remove(elf32);
   CHECK(file_opens == file_closes, "%u files opened, %u closed", file_opens, file_closes);
}
#endif

/* Three consoles loading at once, one result each, the shadow's left
 * alone: copies of their own, or instances of the core's own file */
static void t_console_loads(bool instance)
{
   char *path[3];
   dylib_t lib[3];
   bool unique[3];
   enum runahead_copy_status st[3];
   unsigned i;
   printf("   console_loads: slots 2, 3 and 4 at once, %s\n",
         instance ? "instances of the core's own file" : "copies");
   reset_fs();
   task_queue_init(false, NULL);
#ifdef RUNAHEAD_INSTANCE_LOAD
   reset_instance(instance ? 1 : 0, instance ? 1 : 0);
#endif
   for (i = 0; i < 3; i++)
   {
      path[i] = NULL;
      lib[i]  = NULL;
      st[i]   = runahead_console_load(2 + i, "plain_core.so", "/tmpdir",
            TEST_PRIMARY_RUN, &path[i], &lib[i], &unique[i]);
      CHECK(st[i] == RUNAHEAD_COPY_PENDING, "slot %u's first call gave %d", 2 + i, (int)st[i]);
   }
   CHECK(consoles_pending() && runahead_copy_task_pending[3]
         && runahead_copy_task_pending[4], "not every console's task was pushed");
   run_consoles_to_completion();
   for (i = 0; i < 3; i++)
      st[i] = runahead_console_load(2 + i, "plain_core.so", "/tmpdir",
            TEST_PRIMARY_RUN, &path[i], &lib[i], &unique[i]);
   CHECK(st[0] == RUNAHEAD_COPY_READY && st[1] == RUNAHEAD_COPY_READY
         && st[2] == RUNAHEAD_COPY_READY, "console loads: not all three landed");
   CHECK(lib[0] && lib[1] && lib[2], "a console's library was not handed over");
   CHECK(!runahead_copy_slot_done[CORE_INSTANCE_SHADOW_SLOT]
         && !runahead_copy_task_pending[CORE_INSTANCE_SHADOW_SLOT],
         "a console's load touched the shadow's result");
   if (!instance)
   {
      CHECK(path[0] && path[1] && path[2]
            && strcmp(path[0], path[1]) && strcmp(path[1], path[2])
            && strcmp(path[0], path[2]),
            "console loads: two consoles share a copy");
      CHECK(lib[0] != lib[1] && lib[1] != lib[2] && lib[0] != lib[2],
            "two consoles share a library");
      CHECK(dst_count == 3 && lib_loads == 3, "%u copies, %u opens for three consoles",
            dst_count, lib_loads);
   }
#ifdef RUNAHEAD_INSTANCE_LOAD
   else
   {
      CHECK(!path[0] && !path[1] && !path[2], "an instance came with a path");
      CHECK(instance_files == 3 && instance_loads == 3 && dst_count == 0,
            "%u files, %u instance loads, %u copies", instance_files,
            instance_loads, dst_count);
   }
#endif
   for (i = 0; i < 3; i++)
      free(path[i]);
#ifdef RUNAHEAD_INSTANCE_LOAD
   reset_instance(0, 0);
#endif
   task_queue_deinit();
}

/* A console cancelled while it and two others load: the others land,
 * it publishes nothing and leaves no file; a published result cancelled
 * goes too */
static void t_console_cancel(void)
{
   char *path[3];
   dylib_t lib[3];
   bool unique;
   enum runahead_copy_status st;
   unsigned i;
   printf("   console_cancel: slot 3 cancelled while 2, 3 and 4 load\n");
   reset_fs();
   task_queue_init(false, NULL);
#ifdef RUNAHEAD_INSTANCE_LOAD
   reset_instance(0, 0);
#endif
   for (i = 0; i < 3; i++)
   {
      path[i] = NULL;
      lib[i]  = NULL;
      runahead_console_load(2 + i, "plain_core.so", "/tmpdir",
            TEST_PRIMARY_RUN, &path[i], &lib[i], &unique);
   }
   task_queue_check();                     /* pass one opens each copy */
   CHECK(dst_count == 3, "%u copies opened for three consoles", dst_count);
   runahead_console_load_cancel(3);
   run_consoles_to_completion();
   CHECK(!runahead_copy_slot_done[3], "a cancelled console published its result");
   st = runahead_console_load(2, "plain_core.so", "/tmpdir",
         TEST_PRIMARY_RUN, &path[0], &lib[0], &unique);
   CHECK(st == RUNAHEAD_COPY_READY, "slot 2 did not land beside the cancel: %d", (int)st);
   st = runahead_console_load(4, "plain_core.so", "/tmpdir",
         TEST_PRIMARY_RUN, &path[2], &lib[2], &unique);
   CHECK(st == RUNAHEAD_COPY_READY, "slot 4 did not land beside the cancel: %d", (int)st);
   CHECK(deleted == 1 && lib_closes == 1 && strstr(fs_log, "CD"),
         "the cancelled copy went %s (%u deletes)", fs_log, deleted);
   CHECK(path[0] && path[2] && !string_is_equal(last_deleted, path[0])
         && !string_is_equal(last_deleted, path[2]),
         "a landed console's copy was deleted: %s", last_deleted);
   /* published and never taken, then cancelled */
   st = runahead_console_load(3, "plain_core.so", "/tmpdir",
         TEST_PRIMARY_RUN, &path[1], &lib[1], &unique);
   CHECK(st == RUNAHEAD_COPY_PENDING, "slot 3 after its cancel gave %d", (int)st);
   run_consoles_to_completion();
   CHECK(runahead_copy_slot_done[3], "slot 3's fresh load did not publish");
   runahead_console_load_cancel(3);
   CHECK(!runahead_copy_slot_done[3] && deleted == 2 && lib_closes == 2,
         "a published result outlived its cancel (%u deletes, %u closes)",
         deleted, lib_closes);
   free(path[0]);
   free(path[2]);
   task_queue_deinit();
}

#ifdef __ELF__
/* A console's core with a GNU-unique symbol is refused before its copy
 * is opened; any other refusal is not that; the shadow's copy of that
 * core is made */
static void t_console_unique(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   bool unique = false;
   enum runahead_copy_status st;
   printf("   console_unique: a console refused a core with a GNU-unique symbol\n");
   reset_fs();
   task_queue_init(false, NULL);
#ifdef RUNAHEAD_INSTANCE_LOAD
   reset_instance(0, 0);
#endif
   runahead_console_load(2, "unique_core.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   run_consoles_to_completion();
   st = runahead_console_load(2, "unique_core.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE && unique,
         "UNAVAILABLE and gnu_unique: slot 2 gave %d, gnu_unique %d", (int)st, (int)unique);
   CHECK(dst_count == 0 && lib_loads == 0, "%u copies, %u opens of a refused core",
         dst_count, lib_loads);

   tmp_dir_private = false;
   runahead_console_load(2, "plain_core.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   run_consoles_to_completion();
   st = runahead_console_load(2, "plain_core.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE && !unique,
         "a refusal for another reason gave %d, gnu_unique %d", (int)st, (int)unique);
   tmp_dir_private = true;

   st = runahead_copy_poll("unique_core.so", "/tmpdir", TEST_PRIMARY_RUN, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_PENDING, "the shadow's first poll gave %d", (int)st);
   run_copy_to_completion();
   st = runahead_copy_poll("unique_core.so", "/tmpdir", TEST_PRIMARY_RUN, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && out && lib,
         "the shadow slot on unique_core.so gave %d, not READY as today", (int)st);
   free(out);
   task_queue_deinit();
}

#ifdef RUNAHEAD_INSTANCE_LOAD
/* Android 6+: a console's forced load is refused on the core's own file
 * before it is made, and no copy follows; the shadow's is made */
static void t_console_unique_instance(void)
{
   char *out   = NULL;
   dylib_t lib = NULL;
   bool unique = false;
   enum runahead_copy_status st;
   printf("   console_unique_instance: the core's own file read before the forced load\n");
   reset_fs();
   task_queue_init(false, NULL);
   reset_instance(1, 1);
   instance_load_path = "unique_core.so";
   runahead_console_load(2, "/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   run_consoles_to_completion();
   st = runahead_console_load(2, "/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   CHECK(st == RUNAHEAD_COPY_UNAVAILABLE && unique,
         "a forced load with a GNU-unique symbol gave %d, gnu_unique %d", (int)st, (int)unique);
   CHECK(instance_loads == 0 && dst_count == 0, "%u forced loads, %u copies",
         instance_loads, dst_count);
   CHECK(instance_closes == instance_files, "%u files taken, %u closed",
         instance_files, instance_closes);
   runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN, &out, &lib);
   run_copy_to_completion();
   st = runahead_copy_poll("/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN, &out, &lib);
   CHECK(st == RUNAHEAD_COPY_READY && !out && instance_loads == 1,
         "the shadow's forced load gave %d, %u loads", (int)st, instance_loads);
   runahead_copy_reset(true);
   instance_load_path = "/real/a_libretro.so";
   reset_instance(0, 0);
   task_queue_deinit();
}
#endif
#endif

#if defined(RUNAHEAD_INSTANCE_LOAD) && defined(__GLIBC__)
/* glibc: a console whose core draws with OpenGL is loaded from a copy,
 * in the frontend's namespace with its libGL; any other console, and the
 * shadow whatever it draws with, from the core's own file */
static void t_console_opengl_copied(void)
{
   dylib_t lib = NULL;
   char *out   = NULL;
   bool unique = false;
   enum runahead_copy_status st;
   printf("   console_opengl_copied: no forced load of a console that draws with OpenGL\n");
   reset_fs();
   task_queue_init(false, NULL);
   reset_instance(1, 1);
   hw_context.context_type = RETRO_HW_CONTEXT_OPENGL_CORE;
   runahead_console_load(2, "/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   run_consoles_to_completion();
   st = runahead_console_load(2, "/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   CHECK(st == RUNAHEAD_COPY_READY && out && !instance_loads && dst_count == 1,
         "an OpenGL console gave %d, %u forced loads, %u copies", (int)st,
         instance_loads, dst_count);
   free(out);
   CHECK(!runahead_console_needs_copy(CORE_INSTANCE_SHADOW_SLOT),
         "the shadow of an OpenGL core is copied");
   hw_context.context_type = RETRO_HW_CONTEXT_VULKAN;
   CHECK(!runahead_console_needs_copy(2), "a Vulkan console is copied");
   hw_context.context_type = RETRO_HW_CONTEXT_NONE;
   CHECK(!instance_adopts, "a copy was set up as an instance");
   out = NULL;
   lib = NULL;
   runahead_console_load(2, "/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   run_consoles_to_completion();
   st = runahead_console_load(2, "/cores/a_libretro.so", "/tmpdir", TEST_PRIMARY_RUN,
         &out, &lib, &unique);
   CHECK(st == RUNAHEAD_COPY_READY && !out && instance_loads == 1
         && instance_adopts == 1 && dst_count == 1,
         "a console drawn in software gave %d, %u forced loads, %u set up"
         " for this thread, %u copies", (int)st, instance_loads,
         instance_adopts, dst_count);
   free(out);
   reset_instance(0, 0);
   task_queue_deinit();
}
#endif

int main(void)
{
   /* A stray 'return false' from a status-returning function must
    * read as UNAVAILABLE. */
   { typedef char enum_false_is_unavailable[(RUNAHEAD_COPY_UNAVAILABLE == 0) ? 1 : -1]; (void)sizeof(enum_false_is_unavailable); }

   printf("runahead copy:\n");
   t_analog_mask_bit();
   t_dense_cache();
   t_input_list();
   t_input_list_oom();
   t_preempt_slab();
   t_lcg_names();
   t_lcg_all_fail();
   t_lcg_names_distinct();
   t_copy_protocol();
   t_open_refused();
   t_generation_discard();
   t_stale_src();
   t_tmp_dir_not_private();
#ifdef HAVE_CORE_LOAD_CHECK
   t_check_match();
   t_check_mismatch();
   t_check_noload();
   t_check_unknown();
#endif
#ifdef RUNAHEAD_INSTANCE_LOAD
   t_instance_load();
   t_instance_fallback(1, 0, "the linker refuses");
   t_instance_fallback(1, 2, "the running instance handed back");
   t_instance_fallback(0, 0, "no file to load from");
   t_instance_no_primary();
   t_instance_discard();
   t_android_copy_resolved(CORE_LOAD_COPY_OFF);
   t_android_copy_resolved(CORE_LOAD_COPY_CHECK);
   t_android_copy_refused();
#endif
#ifdef __ELF__
   t_elf_gnu_unique();
   t_console_unique();
#endif
   t_console_loads(false);
   t_console_cancel();
#ifdef RUNAHEAD_INSTANCE_LOAD
   t_console_loads(true);
#ifdef __GLIBC__
   t_console_opengl_copied();
#endif
#ifdef __ELF__
   t_console_unique_instance();
#endif
#endif
   reset_fs();
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("runahead copy: names advance, one task at a time, stale results dropped\n");
   return 0;
}
