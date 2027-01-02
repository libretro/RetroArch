/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (bsv_replay_init_test.c).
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

/* Regression oracle for replay (.replay / .bsv) start-up and shutdown
 * in tasks/task_movie.c and input/bsv/bsvmovie.c - issue #19622.
 *
 * The units under test are the shipping tasks/task_movie.c and
 * input/bsv/bsvmovie.c translation units, compiled from the tree and
 * driven through the real task queue, intfstream and VFS against a
 * stub core.  The build matches the iOS one where the bug was
 * reported: HAVE_RZSTD on, HAVE_STATESTREAM off, so a checkpoint is a
 * RAW-encoded state under Zstandard compression.
 *
 * The runloop is not linked.  What it does with a replay is two
 * lines, mirrored verbatim in frame() below:
 *
 *    bsv_movie_dequeue_next(input_st);           runloop.c:8312
 *    ...core runs...
 *    bsv_movie_next_frame(input_st, ...);
 *    if (flags & BSV_FLAG_MOVIE_END)
 *    {
 *       movie_stop(input_st);
 *       command_event(CMD_EVENT_PAUSE, NULL);    runloop.c:8615
 *    }
 *
 * and Close Content is movie_stop() again (runloop.c:4968).  If
 * runloop.c changes that protocol, frame() must follow.
 *
 * The bug
 * -------
 * bsv_movie_init_playback() reads the first checkpoint and the first
 * frame's events before the handle is installed.  Every short-read
 * branch on that path sets BSV_FLAG_MOVIE_END on the global input
 * state.  When init then failed, the handle was freed and never
 * enqueued, so MOVIE_END was left set with no PLAYBACK flag beside
 * it.  The runloop line above then fired movie_stop() + PAUSE after
 * every frame, and movie_stop() only clears MOVIE_END on the
 * PLAYBACK/RECORDING branches, so the flag was permanent: a pause
 * toggle ran exactly one frame and re-paused, and Close Content
 * carried the flag into the next content.  Only a process restart
 * cleared it.
 *
 * Two files reach that path: a replay truncated inside its first
 * checkpoint, and a replay the recorder itself produces when
 * recording is halted before a single frame has run - header plus
 * checkpoint, no frames.  The second is not a corrupt file; the
 * player just has to treat "no frames" as a replay that ends on
 * frame one, the way it ends any other replay.
 *
 * Lanes
 * -----
 *  roundtrip  record N frames, halt, play back, run to the end:
 *             playback ends through movie_stop_playback(), pausing
 *             exactly once, the flags are clear afterwards, and the
 *             core is back at the state it had when recording began
 *             (the checkpoint restore).  Run compressed (zstd) and
 *             uncompressed.  Guards the fixture: the other lanes are
 *             only meaningful if a good replay plays.
 *  truncated  same file cut inside the first checkpoint: playback
 *             start fails, the user is told, MOVIE_END is not left
 *             set, no frame pauses, Close Content leaves it clear.
 *  empty      record, halt before any frame, play: starts, ends on
 *             the first frame through the normal end-of-replay path,
 *             pauses once, flags clear.
 *  stray      MOVIE_END set with no movie active (any future init
 *             path that forgets to clear it): movie_stop() clears it.
 *  checkpoint damaged uncompressed checkpoints fed straight to
 *             bsv_movie_load_checkpoint(), whose read lands in
 *             cur_save itself: one cut short, one whose stored length
 *             exceeds its state size, one whose zstd-decoded length does,
 *             one whose zstd-decoded length falls short of it,
 *             one skipped with a larger declared size.  Each must fail or skip without freeing,
 *             overrunning or over-reporting cur_save; run under the
 *             sweep's ASan build to catch the memory errors.  Also: a
 *             header cut short records no size (valgrind shows the
 *             uninitialised read), a load leaves last_save_size describing last_save, and a
 *             legacy checkpoint frame too large to allocate ends the
 *             movie without reading into a NULL buffer.
 *  statestream  (STATESTREAM=1 builds only) damaged deduplicated
 *             checkpoints: an encoded length past the stored bytes, a
 *             superblock sequence longer than the previous one, and
 *             a superblock or block index that was never defined.
 *  skips      a legacy checkpoint whose size wraps or runs past the
 *             file: a seek finds no checkpoint in it, and a timeline
 *             compare does not call it the same timeline.
 *  legacy_short  a legacy checkpoint frame cut short: no buffer, and no
 *             size left claiming one.
 *  event_counts  a frame with more events than a frame holds, or cut
 *             short, is refused and leaves none for the input calls.
 *  no_next_checkpoint  a skip with no checkpoint ahead moves nothing.
 *  record_after_load   a recording scanned back from its file does not
 *             put the last scanned frame's events in its next one.
 *  long_replay   past 2 GiB: no savestate block, and a rewind that lands.
 *  short_block   a savestate's replay block shorter than a replay
 *             header is refused before the header is read.
 *  write_oom  a checkpoint the core asks too much memory for records no
 *             size for the buffer it could not get.
 *  lend       a raw uncompressed state - a checkpoint, a legacy
 *             checkpoint frame, a version-1 replay's initial state -
 *             reaches the core from where the stream lends it, with no
 *             copy in cur_save; a stream that declines, when the
 *             checkpoint is read or when the core takes it, is read.
 *  decode_fail_invalid  (STATESTREAM) a recorder's handle whose decode
 *             fails no longer claims cur_save matches its sequence.
 *  index_hash_missing   (STATESTREAM) collecting an object whose hash
 *             its map no longer holds adds nothing to the map.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_endianness.h>
#include <streams/file_stream.h>
#include <streams/interface_stream.h>
#include <file/file_path.h>
#include <queues/task_queue.h>
#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <encodings/rzstd.h>

#include "../../../configuration.h"
#include "../../../runloop.h"
#include "../../../core.h"
#include "../../../msg_hash.h"
#include "../../../input/input_driver.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../input/bsv/bsvmovie.h"
#ifdef HAVE_STATESTREAM
#include "../../../input/bsv/uint32s_index.h"
#endif

/* The checkpoint lane asks for more memory than exists and expects
 * malloc to return NULL.  ThreadSanitizer aborts on that size unless
 * told otherwise; TSAN_OPTIONS from the environment still applies on
 * top of this. */
#if defined(__SANITIZE_THREAD__)
#define BSV_TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define BSV_TEST_TSAN 1
#endif
#endif
#ifdef BSV_TEST_TSAN
const char *__tsan_default_options(void);
const char *__tsan_default_options(void)
{
   return "allocator_may_return_null=1";
}
#endif

/* ---- stub frontend ------------------------------------------------ */

#define STATE_SIZE (48 * 1024)   /* NES-sized */

static uint8_t core_state[STATE_SIZE];
static settings_t settings;
static runloop_state_t runloop_st;
static input_driver_state_t input_st;

static unsigned msgs_failed_load = 0;
static unsigned msgs_ended       = 0;
static unsigned msgs_cut_short, msgs_record_failed;
static unsigned n_pause          = 0;
static unsigned n_fail           = 0;

#define CHECK(cond, ...) do { if (!(cond)) { \
   fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); n_fail++; } } while (0)

void RARCH_LOG(const char *fmt, ...)  { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
void RARCH_WARN(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
void RARCH_ERR(const char *fmt, ...)  { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }

settings_t *config_get_ptr(void) { return &settings; }
runloop_state_t *runloop_state_get_ptr(void) { return &runloop_st; }
/* the two things the replay code asks the run loop by name */
uint32_t runloop_get_flags(void) { return runloop_st.flags; }
bool runloop_key_event_is_frontend(void)
{ return runloop_st.key_event && runloop_st.key_event == runloop_st.frontend_key_event; }
input_driver_state_t *input_state_get_ptr(void) { return &input_st; }
/* the replay is over: the frontend's call for it, on the state above */
void bsv_movie_set_end(void) { input_st.bsv_movie_state.flags |= BSV_FLAG_MOVIE_END; }
/* A state load in flight, and who asks about it: the record task waits
 * for the load to retire, which happens on the main thread. */
static int       load_pending        = 0;
static uintptr_t main_tid            = 0;
static unsigned  load_asks           = 0;
static unsigned  load_asks_off_main  = 0;
bool content_load_state_in_progress(void *data)
{
   (void)data;
   if (main_tid && sthread_get_current_thread_id() != main_tid)
      __atomic_fetch_add(&load_asks_off_main, 1, __ATOMIC_RELAXED);
   else
      load_asks++;
   return __atomic_load_n(&load_pending, __ATOMIC_RELAXED) != 0;
}
/* Every truncation the replay code asks of its file, counted. */
static unsigned n_truncate = 0;
int64_t __real_intfstream_truncate(intfstream_internal_t *intf, uint64_t len);
int64_t __wrap_intfstream_truncate(intfstream_internal_t *intf, uint64_t len);
int64_t __wrap_intfstream_truncate(intfstream_internal_t *intf, uint64_t len)
{
   n_truncate++;
   return __real_intfstream_truncate(intf, len);
}

/* While set, the replay's streams lend nothing. */
static bool view_declines = false;
int64_t __real_intfstream_view(intfstream_internal_t *intf, uint64_t len,
      const uint8_t **ptr);
int64_t __wrap_intfstream_view(intfstream_internal_t *intf, uint64_t len,
      const uint8_t **ptr);
int64_t __wrap_intfstream_view(intfstream_internal_t *intf, uint64_t len,
      const uint8_t **ptr)
{
   if (view_declines)
      return -1;
   return __real_intfstream_view(intf, len, ptr);
}

/* the core's key path, the shipping one */
#include "core_key_event.inc"

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MSG_FAILED_TO_LOAD_MOVIE_FILE: return "failed-to-load";
      case MSG_MOVIE_PLAYBACK_ENDED:      return "playback-ended";
      case MSG_RECORDING_STOPPED_BY_ERROR: return "record-cut-short";
      case MSG_FAILED_TO_START_MOVIE_RECORD: return "record-failed";
      default:                            return "msg";
   }
}

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)len; (void)prio; (void)duration; (void)flush; (void)title; (void)icon; (void)category;
   if (!strcmp(msg, "failed-to-load"))
      msgs_failed_load++;
   else if (!strcmp(msg, "playback-ended"))
      msgs_ended++;
   else if (!strcmp(msg, "record-cut-short"))
      msgs_cut_short++;
   else if (!strcmp(msg, "record-failed"))
      msgs_record_failed++;
}

/* The write_checkpoint lane has the core ask for more than exists. */
static size_t serialize_size_override = 0;
size_t core_serialize_size(void)
{
   return serialize_size_override ? serialize_size_override : STATE_SIZE;
}
static unsigned n_serialize;

bool core_serialize(retro_ctx_serialize_info_t *info)
{
   n_serialize++;
   memcpy(info->data, core_state, STATE_SIZE);
   return true;
}
bool core_unserialize(retro_ctx_serialize_info_t *info)
{
   if (info->size != STATE_SIZE)
      return false;
   memcpy(core_state, info->data_const, STATE_SIZE);
   return true;
}

/* The core: a state that changes every frame, and is compressible
 * the way a real one is (mostly RAM with a few bytes moving). */
static void stub_core_run(unsigned frame)
{
   core_state[frame % STATE_SIZE] ^= (uint8_t)(0x5a + frame);
   core_state[(frame * 7919) % STATE_SIZE] += 1;
}

/* Mirror of the runloop's per-frame replay protocol; see the header. */
static void frame(unsigned n)
{
   bsv_movie_dequeue_next(&input_st);
   stub_core_run(n);
   /* the two replay settings, as the run loop hands them over */
   bsv_movie_next_frame(&input_st,
         settings.uints.replay_checkpoint_interval,
         settings.bools.replay_checkpoint_deserialize);
   if (input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END)
   {
      movie_stop(&input_st);
      runloop_st.flags |= RUNLOOP_FLAG_PAUSED;
      n_pause++;
   }
}

/* The user hits pause toggle; the runloop runs frames again. */
static void unpause(void) { runloop_st.flags &= ~RUNLOOP_FLAG_PAUSED; }
static bool paused(void)  { return !!(runloop_st.flags & RUNLOOP_FLAG_PAUSED); }

/* Close Content, as far as replays are concerned (runloop.c:4968). */
static void close_content(void) { movie_stop(&input_st); }

static unsigned n_fail_at_lane_start = 0;

static void reset_counters(void)
{
   msgs_failed_load = msgs_ended = n_pause = 0;
   msgs_cut_short = msgs_record_failed = 0;
   runloop_st.flags = 0;
   n_fail_at_lane_start = n_fail;
}

static void lane_done(const char *name, const char *variant)
{
   printf("[%s] %s%s%s\n", n_fail == n_fail_at_lane_start ? "ok" : "FAIL",
         name, variant ? " " : "", variant ? variant : "");
}

/* ---- fixtures ------------------------------------------------------ */

static void fill_state(unsigned seed)
{
   unsigned i;
   uint32_t x = 0x9e3779b9u ^ seed;
   /* mostly-quiet RAM with a noisy stripe, so zstd has something to do */
   memset(core_state, 0, STATE_SIZE);
   for (i = 0; i < STATE_SIZE / 8; i++)
   {
      x ^= x << 13; x ^= x >> 17; x ^= x << 5;
      core_state[i] = (uint8_t)x;
   }
}

/* Record @frames frames to @path through the real task path.
 * Returns the core state as of the first recorded frame in @start. */
static void record(const char *path, unsigned frames, bool compress,
      uint8_t *start)
{
   unsigned i;
   settings.bools.savestate_file_compression = compress;
   fill_state(frames);
   memcpy(start, core_state, STATE_SIZE);

   CHECK(movie_start_record(&input_st, (char*)path), "start_record");
   task_queue_check();   /* runs the record task and its callback */
   CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING,
         "recording flag not set after task");
   for (i = 0; i < frames; i++)
      frame(i);
   CHECK(movie_stop(&input_st), "halt");
   CHECK(!(input_st.bsv_movie_state.flags
            & (BSV_FLAG_MOVIE_RECORDING | BSV_FLAG_MOVIE_END)),
         "flags after halt: %x", input_st.bsv_movie_state.flags);
   CHECK(!input_st.bsv_movie_state_handle && !input_st.bsv_movie_state_next_handle,
         "handle left after halt");
}

/* Play Replay from the menu: the command pushes the task; the task
 * queue runs it and its callback installs (or fails to install) the
 * handle. */
static bool play(const char *path)
{
   bool ret = movie_start_playback(&input_st, (char*)path);
   task_queue_check();
   return ret;
}

static void truncate_file(const char *path, int64_t len)
{
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ_WRITE
         | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f != NULL, "open for truncate");
   if (f)
   {
      CHECK(filestream_truncate(f, len) == 0, "truncate");
      filestream_close(f);
   }
}

/* ---- lanes ----------------------------------------------------------- */

/* A recording cuts its file short only when it writes behind where
 * the file reaches: not on every frame, and still after a seek back,
 * which must leave nothing of the old timeline behind it. */
static void lane_record_truncates(const char *path)
{
   unsigned i, played;
   int64_t long_size, seek_size;
   uint8_t start[STATE_SIZE];

   reset_counters();
   settings.bools.savestate_file_compression = false;
   settings.uints.replay_checkpoint_interval = 0;
   fill_state(7);
   memcpy(start, core_state, STATE_SIZE);
   CHECK(movie_start_record(&input_st, (char*)path), "start_record");
   task_queue_check();
   n_truncate = 0;
   for (i = 0; i < 40; i++)
   {
      if (i == 10)
         input_st.bsv_movie_state.flags |= BSV_FLAG_MOVIE_FORCE_CHECKPOINT;
      frame(i);
   }
   CHECK(n_truncate <= 1, "%u truncations over 40 frames written in order",
         n_truncate);
   long_size = intfstream_get_size(input_st.bsv_movie_state_handle->file);

   /* back to the checkpoint, then five frames of a new timeline */
   CHECK(movie_seek_to_frame(&input_st, 20), "seek back while recording");
   n_truncate = 0;
   for (i = 0; i < 6; i++)
      frame(100 + i);
   CHECK(n_truncate >= 1, "no truncation after the seek back");
   seek_size = intfstream_get_size(input_st.bsv_movie_state_handle->file);
   CHECK(seek_size < long_size,
         "the old timeline left behind: %d bytes, %d before the seek",
         (int)seek_size, (int)long_size);
   CHECK(movie_stop(&input_st), "halt");

   /* and it plays back to its own end */
   CHECK(play(path), "play the cut recording");
   for (played = 0; played < 60 && !paused(); played++)
      frame(200 + played);
   CHECK(paused() && played < 30,
         "the cut recording played %u frames", played);
   unpause();
   close_content();
   lane_done("record_truncates", NULL);
}

/* On the threaded queue, a recording started while a state load is in
 * flight waits for it from the main thread, once per check, and starts
 * once the load is through. */
static void lane_record_waits_for_load(const char *path)
{
   unsigned i;

   reset_counters();
   settings.bools.savestate_file_compression = false;
   fill_state(1);
   task_queue_deinit();
   task_queue_init(true, NULL);
   main_tid           = sthread_get_current_thread_id();
   load_asks          = 0;
   __atomic_store_n(&load_asks_off_main, 0, __ATOMIC_RELAXED);
   __atomic_store_n(&load_pending, 1, __ATOMIC_RELAXED);

   CHECK(movie_start_record(&input_st, (char*)path), "start_record");
   for (i = 0; i < 20; i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(__atomic_load_n(&load_asks_off_main, __ATOMIC_RELAXED) == 0,
         "the record task asked about the load off the main thread %u times",
         __atomic_load_n(&load_asks_off_main, __ATOMIC_RELAXED));
   CHECK(load_asks <= 21, "asked about the load %u times in 20 checks",
         load_asks);
   CHECK(!(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING),
         "recording before the load went through");

   __atomic_store_n(&load_pending, 0, __ATOMIC_RELAXED);
   for (i = 0; i < 20
         && !(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING); i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING,
         "recording did not start once the load went through");
   CHECK(movie_stop(&input_st), "halt");

   task_queue_deinit();
   task_queue_init(false, NULL);
   main_tid = 0;
   lane_done("record_waits_for_load", NULL);
}

static void lane_roundtrip(const char *path, bool compress)
{
   uint8_t start[STATE_SIZE];
   unsigned i;
   const unsigned frames = 40;

   reset_counters();
   record(path, frames, compress, start);

   /* Run on a bit so the core is somewhere else when playback starts;
    * the checkpoint restore must bring it back. */
   for (i = 0; i < 10; i++)
      stub_core_run(1000 + i);
   CHECK(memcmp(core_state, start, STATE_SIZE) != 0, "core did not move");

   CHECK(play(path), "play (%s)", compress ? "zstd" : "raw");
   CHECK(msgs_failed_load == 0, "failed-to-load message on a good replay");
   CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK,
         "playback flag not set");
   /* First frame promotes the handle and restores the checkpoint. */
   frame(0);
   /* The recorded frame 0 input... we do not replay input here; what
    * the checkpoint restore gives us is the state at record start with
    * frame 0 applied on top by stub_core_run(0) - same as the recorder. */
   {
      static uint8_t want[STATE_SIZE];
      memcpy(want, core_state, STATE_SIZE);
      memcpy(core_state, start, STATE_SIZE);
      stub_core_run(0);
      CHECK(memcmp(want, core_state, STATE_SIZE) == 0,
            "checkpoint restore did not bring back the recorded state");
      memcpy(core_state, want, STATE_SIZE);
   }
   for (i = 1; i <= frames + 2 && !paused(); i++)
      frame(i);
   /* The movie ends on the frame after its last recorded one: frame
    * frames-1 pauses, so the loop stops with i == frames. */
   CHECK(i == frames, "playback ended with i == %u, want %u", i, frames);
   CHECK(paused(), "playback did not end");
   CHECK(n_pause == 1, "paused %u times, want 1", n_pause);
   CHECK(msgs_ended == 1, "playback-ended messages: %u", msgs_ended);
   CHECK(!(input_st.bsv_movie_state.flags
            & (BSV_FLAG_MOVIE_PLAYBACK | BSV_FLAG_MOVIE_END)),
         "flags after end: %x", input_st.bsv_movie_state.flags);
   CHECK(!input_st.bsv_movie_state_handle, "handle left after end");

   /* And the user regains control: unpause, run, nothing re-pauses. */
   unpause();
   for (i = 0; i < 5; i++)
      frame(2000 + i);
   CHECK(!paused(), "re-paused after playback ended");
   close_content();
   CHECK(input_st.bsv_movie_state.flags == 0, "flags after close: %x",
         input_st.bsv_movie_state.flags);
   lane_done("roundtrip", compress ? "zstd" : "raw");
}

static void lane_truncated(const char *path)
{
   uint8_t start[STATE_SIZE];
   unsigned i;
   int64_t size;

   reset_counters();
   record(path, 40, true, start);
   size = path_get_size(path);
   CHECK(size > 64, "replay size %lld", (long long)size);
   /* Cut inside the first checkpoint's compressed data: past the
    * header, the compression/encoding bytes and the three size words,
    * so the reader gets a declared size it cannot fill (bsvmovie.c
    * "Truncated checkpoint").  The failed start must not leave
    * MOVIE_END set. */
   CHECK(size > REPLAY_HEADER_LEN_BYTES + 2 + 12 + 64, "replay too small to cut");
   truncate_file(path, REPLAY_HEADER_LEN_BYTES + 2 + 12 + 16);

   play(path);
   CHECK(msgs_failed_load == 1, "failed-to-load messages: %u", msgs_failed_load);
   CHECK(!(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END),
         "MOVIE_END left set by failed playback init");
   CHECK(!(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK),
         "PLAYBACK set without a handle");
   CHECK(!input_st.bsv_movie_state_handle && !input_st.bsv_movie_state_next_handle,
         "handle installed for a truncated replay");

   for (i = 0; i < 10; i++)
      frame(i);
   CHECK(!paused(), "paused after failed playback start");
   CHECK(n_pause == 0, "paused %u times", n_pause);

   close_content();
   for (i = 0; i < 10; i++)
      frame(100 + i);
   CHECK(!paused(), "pause carried across Close Content");
   CHECK(input_st.bsv_movie_state.flags == 0, "flags after close: %x",
         input_st.bsv_movie_state.flags);
   lane_done("truncated", NULL);
}

static void lane_empty(const char *path)
{
   uint8_t start[STATE_SIZE];
   unsigned i;

   reset_counters();
   /* Record and halt before a single frame runs: the recorder writes
    * header + checkpoint and nothing else.  That is a valid replay of
    * zero frames. */
   record(path, 0, true, start);

   CHECK(play(path), "play empty");
   CHECK(msgs_failed_load == 0, "empty replay reported as failed to load");
   CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK,
         "playback flag not set for empty replay");

   for (i = 0; i < 5 && !paused(); i++)
      frame(i);
   CHECK(paused(), "empty replay did not end");
   CHECK(n_pause == 1, "paused %u times, want 1", n_pause);
   CHECK(msgs_ended == 1, "playback-ended messages: %u", msgs_ended);
   CHECK(!(input_st.bsv_movie_state.flags
            & (BSV_FLAG_MOVIE_PLAYBACK | BSV_FLAG_MOVIE_END)),
         "flags after empty end: %x", input_st.bsv_movie_state.flags);

   unpause();
   for (i = 0; i < 5; i++)
      frame(100 + i);
   CHECK(!paused(), "re-paused after empty replay ended");
   close_content();
   lane_done("empty", NULL);
}

static void lane_stray(void)
{
   unsigned i;
   reset_counters();
   input_st.bsv_movie_state.flags = BSV_FLAG_MOVIE_END;
   close_content();
   CHECK(input_st.bsv_movie_state.flags == 0,
         "movie_stop left stray MOVIE_END: %x", input_st.bsv_movie_state.flags);
   for (i = 0; i < 5; i++)
      frame(i);
   CHECK(!paused(), "stray MOVIE_END paused the runloop");
   lane_done("stray", NULL);
}

void bsv_movie_free(bsv_movie_t *handle);   /* tasks/task_movie.c */
bool bsv_movie_handle_read_input_event(bsv_movie_t *movie,
      uint8_t port, uint8_t dev, uint8_t idx, uint16_t id, int16_t *val);

/* One checkpoint body: the three size words, then @payload_len bytes. */
static bsv_movie_t *checkpoint_handle(uint8_t *buf, uint32_t size,
      uint32_t encoded_size, uint32_t stored_size, size_t payload_len)
{
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));
   uint32_t words[3];
   size_t i;
   words[0] = swap_if_big32(size);
   words[1] = swap_if_big32(encoded_size);
   words[2] = swap_if_big32(stored_size);
   memcpy(buf, words, sizeof(words));
   for (i = 0; i < payload_len; i++)
      buf[sizeof(words) + i] = (uint8_t)i;
   h->file = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(words) + payload_len);
   return h;
}

/* Points @h's stream at the first @len bytes of @buf instead. */
static void checkpoint_rebind(bsv_movie_t *h, uint8_t *buf, size_t len)
{
   intfstream_close(h->file);
   free(h->file);
   h->file = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, len);
}

/* A checkpoint whose stored data is @raw_len zero bytes, packed with
 * Zstandard, under the sizes @size and @encoded_size.  NULL if the
 * fixture cannot be built: CHECK does not stop the test, so nothing
 * may be copied into @buf then. */
static bsv_movie_t *zstd_checkpoint_handle(uint8_t *buf, size_t buf_len,
      uint32_t size, uint32_t encoded_size, size_t raw_len)
{
   static const uint8_t zeros[4096];
   bsv_movie_t *h;
   size_t packed = 0;
   size_t bound  = rzstd_compress_bound(raw_len);
   uint8_t *pack = (uint8_t*)malloc(bound);
   if (!(raw_len <= sizeof(zeros) && pack
         && rzstd_encode(pack, bound, zeros, raw_len, 3, &packed)
            == RZSTD_PROCESS_END && packed <= buf_len - 12))
   {
      CHECK(0, "zstd fixture");
      free(pack);
      return NULL;
   }
   memcpy(buf + 12, pack, packed);
   free(pack);
   /* Writes the size words only; the packed bytes follow them. */
   h = checkpoint_handle(buf, size, encoded_size, (uint32_t)packed, 0);
   checkpoint_rebind(h, buf, 12 + packed);
   return h;
}

static void lane_checkpoint(void)
{
   static uint8_t buf[12 + 4096];
   bsv_movie_t *h;
   bool ret;

   reset_counters();

   /* Cut short: 64 bytes declared, 10 present.  The read lands in
    * cur_save, which must still be the handle's to free afterwards. */
   input_st.bsv_movie_state.flags = 0;
   h   = checkpoint_handle(buf, 64, 64, 64, 10);
   ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
   CHECK(!ret, "short checkpoint loaded");
   CHECK(!(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END),
         "the loader ended the movie itself; that is its caller's call");
   CHECK(!h->checkpoint_ready, "short checkpoint marked ready");
   bsv_movie_free(h);

   /* A 16-byte state stored as 4096 bytes: there is no room for it. */
   input_st.bsv_movie_state.flags = 0;
   h   = checkpoint_handle(buf, 16, 16, 4096, 4096);
   ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
   CHECK(!ret, "oversized checkpoint loaded");
   CHECK(!h->checkpoint_ready, "oversized checkpoint marked ready");
   bsv_movie_free(h);

   /* A 16-byte state whose stored data really does decode to 4096.
    * The sizes agree, so only the decoder's bound on cur_save stops it:
    * Zstandard, so the decoded copy into cur_save is not in place. */
   input_st.bsv_movie_state.flags = 0;
   if ((h = zstd_checkpoint_handle(buf, sizeof(buf), 16, 16, 4096)))
   {
      ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_ZSTD,
            REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
      CHECK(!ret, "checkpoint decoding past its state loaded");
      CHECK(!h->checkpoint_ready, "over-long checkpoint marked ready");
      CHECK(h->cur_save_size <= 16, "cur_save_size %u for a 16-byte buffer",
            (unsigned)h->cur_save_size);
      bsv_movie_free(h);
   }

   /* A 4096-byte state whose stored data decodes to 64: the rest
    * would be restored as whatever the decode buffer held. */
   input_st.bsv_movie_state.flags = 0;
   if ((h = zstd_checkpoint_handle(buf, sizeof(buf), 4096, 4096, 64)))
   {
      ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_ZSTD,
            REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
      CHECK(!ret, "checkpoint decoding short of its state loaded");
      CHECK(!h->checkpoint_ready, "short-decoding checkpoint marked ready");
      bsv_movie_free(h);
   }

   /* Skipping a checkpoint allocates nothing, so the 16-byte buffer
    * must not come out claiming the skipped one's 4096. */
   input_st.bsv_movie_state.flags = 0;
   h   = checkpoint_handle(buf, 4096, 4096, 4, 4);
   h->cur_save      = (uint8_t*)calloc(16, 1);
   h->cur_save_cap  = 16;
   h->cur_save_size = 16;
   bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_SKIP);
   CHECK(h->cur_save_size <= 16, "cur_save_size %u for a 16-byte buffer",
         (unsigned)h->cur_save_size);
   bsv_movie_free(h);

   /* And an intact one still loads, in place. */
   input_st.bsv_movie_state.flags = 0;
   h   = checkpoint_handle(buf, 64, 64, 64, 64);
   view_declines = true;
   ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
   view_declines = false;
   CHECK(ret, "intact checkpoint failed to load");
   CHECK(h->checkpoint_ready, "intact checkpoint not ready");
   CHECK(h->cur_save && h->cur_save_size == 64
         && !memcmp(h->cur_save, buf + 12, 64), "intact checkpoint contents");
   bsv_movie_free(h);

   /* Cut short inside its size words: no size was read, so none may be
    * recorded.  `make sweep` runs this under valgrind, which reports the
    * uninitialised read. */
   input_st.bsv_movie_state.flags = 0;
   h   = checkpoint_handle(buf, 8, 8, 8, 0);
   checkpoint_rebind(h, buf, 2);
   h->cur_save      = (uint8_t*)calloc(16, 1);
   h->cur_save_cap  = 16;
   h->cur_save_size = 16;
   ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
   CHECK(!ret, "checkpoint with a cut-short header loaded");
   CHECK(h->cur_save_size == 16, "cur_save_size %u after a cut-short header",
         (unsigned)h->cur_save_size);
   bsv_movie_free(h);

   /* Loading resizes cur_save only; last_save_size must go on
    * describing last_save, which the recorder later swaps back in. */
   input_st.bsv_movie_state.flags = 0;
   h   = checkpoint_handle(buf, 4096, 4096, 4096, 4096);
   h->last_save      = (uint8_t*)calloc(16, 1);
   h->last_save_size = 16;
   ret = bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
   CHECK(ret, "4096-byte checkpoint failed to load");
   CHECK(h->last_save_size <= 16, "last_save_size %u for a 16-byte buffer",
         (unsigned)h->last_save_size);
   bsv_movie_free(h);

   /* A legacy checkpoint frame asking for more memory than exists:
    * the allocation fails, and nothing may be read into it. */
   {
      static uint8_t legacy[1 + 1 + 8 + 16];
      uint64_t huge = swap_if_big64((uint64_t)1 << 62);
      legacy[0] = 0;                              /* no key events */
      legacy[1] = REPLAY_TOKEN_CHECKPOINT_FRAME;
      memcpy(legacy + 2, &huge, sizeof(huge));
      input_st.bsv_movie_state.flags = 0;
      h       = (bsv_movie_t*)calloc(1, sizeof(*h));
      h->file = intfstream_open_memory(legacy, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(legacy));
      ret = bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE, true);
      CHECK(!ret, "unallocatable legacy checkpoint loaded");
      CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END,
            "unallocatable legacy checkpoint did not end the movie");
      CHECK(!h->cur_save && h->cur_save_size == 0,
            "cur_save_size %u with no buffer", (unsigned)h->cur_save_size);
      bsv_movie_free(h);
   }

   input_st.bsv_movie_state.flags = 0;
   lane_done("checkpoint", NULL);
}

#ifdef HAVE_STATESTREAM
/* Point @h at a statestream checkpoint for a 64-byte state: four
 * 16-byte blocks in two superblocks.  A new handle's index tables hold
 * only entry 0, the all-zero block and superblock. */
static bsv_movie_t *statestream_handle(bsv_movie_t *h, uint8_t *buf,
      const uint8_t *payload, size_t payload_len, uint32_t encoded_size)
{
   uint32_t words[3];
   words[0] = swap_if_big32(64);
   words[1] = swap_if_big32(encoded_size);
   words[2] = swap_if_big32((uint32_t)payload_len);
   memcpy(buf, words, sizeof(words));
   memcpy(buf + sizeof(words), payload, payload_len);
   if (!h)
   {
      h              = (bsv_movie_t*)calloc(1, sizeof(*h));
      h->blocks      = uint32s_index_new(4, 4, 2);
      h->superblocks = uint32s_index_new(2, 4, 2);
   }
   else
   {
      intfstream_close(h->file);
      free(h->file);
   }
   h->file = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(words) + payload_len);
   return h;
}

static bool load_statestream(bsv_movie_t *h)
{
   return bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_STATESTREAM, REPLAY_CPBEHAVIOR_DESERIALIZE);
}

static void lane_statestream(void)
{
   /* msgpack: start token, frame 0, then a superblock sequence. */
   static const uint8_t seq1[]     = { 0x00, 0x00, 0x03, 0x91, 0x00 };
   static const uint8_t seq2[]     = { 0x00, 0x00, 0x03, 0x92, 0x00, 0x00 };
   static const uint8_t headonly[] = { 0x00, 0x00 };
   static const uint8_t no_sb[]    = { 0x00, 0x00, 0x03, 0x91, 0x05 };
   /* Superblock 1 is blocks 7 and 7, which were never defined. */
   static const uint8_t no_block[] = { 0x00, 0x00, 0x02, 0x01, 0x92, 0x07,
      0x07, 0x03, 0x91, 0x01 };
   static uint8_t buf[12 + 64];
   bsv_movie_t *h;

   reset_counters();

   /* Uncompressed, so the stored bytes are the encoded ones: a damaged
    * encoded length must not send the decoder past the two bytes held. */
   input_st.bsv_movie_state.flags = 0;
   h = statestream_handle(NULL, buf, headonly, sizeof(headonly), 4096);
   CHECK(!load_statestream(h), "encoded length past the stored bytes loaded");
   bsv_movie_free(h);

   /* A one-entry sequence, then a two-entry one on the same handle:
    * the second must not write past what the first allocated. */
   input_st.bsv_movie_state.flags = 0;
   h = statestream_handle(NULL, buf, seq1, sizeof(seq1), sizeof(seq1));
   CHECK(load_statestream(h), "one-entry sequence failed to load");
   statestream_handle(h, buf, seq2, sizeof(seq2), sizeof(seq2));
   CHECK(load_statestream(h), "two-entry sequence failed to load");
   CHECK(h->cur_save && h->cur_save[0] == 0 && h->cur_save[63] == 0,
         "two-entry sequence contents");
   bsv_movie_free(h);

   /* Indexes a damaged file never defined. */
   input_st.bsv_movie_state.flags = 0;
   h = statestream_handle(NULL, buf, no_sb, sizeof(no_sb), sizeof(no_sb));
   CHECK(!load_statestream(h), "sequence naming an unknown superblock loaded");
   bsv_movie_free(h);

   input_st.bsv_movie_state.flags = 0;
   h = statestream_handle(NULL, buf, no_block, sizeof(no_block), sizeof(no_block));
   CHECK(!load_statestream(h), "superblock naming an unknown block loaded");
   bsv_movie_free(h);

   input_st.bsv_movie_state.flags = 0;
   lane_done("statestream", NULL);
}

/* Looking up a block the index has garbage collected walks the
 * additions log to report the frame the block came from.  The walk
 * must stay inside the log. */
static void lane_index_gc(void)
{
   uint32s_index_t *idx = uint32s_index_new(1, 2, 2);
   uint64_t frame;
   uint32_t obj;

   reset_counters();

   /* One new object a frame, each used once, below the threshold of 2:
    * commit collects each one a frame later.  Stop when the log is
    * full, so a read one past its end lands past its allocation. */
   for (frame = 1; frame < 1000; frame++)
   {
      obj = (uint32_t)frame;
      uint32s_index_insert(idx, &obj, frame);
      uint32s_index_commit(idx);
      if (idx->objects[1].data == NULL
            && idx->additions_size.count == idx->additions_size.capacity)
         break;
   }
   CHECK(frame < 1000, "additions log never filled with block 1 collected");
   CHECK(!uint32s_index_get(idx, 1), "collected block 1 returned");

   uint32s_index_free(idx);
   lane_done("index_gc", NULL);
}

/* A commit interval of 1 comes from the file's config word.  Commit
 * must not read the addition one past the end of its log. */
static void lane_index_interval1(void)
{
   uint32s_index_t *idx = uint32s_index_new(1, 1, 2);
   uint64_t frame;
   uint32_t obj;

   reset_counters();
   for (frame = 1; frame < 1000; frame++)
   {
      obj = (uint32_t)frame;
      uint32s_index_insert(idx, &obj, frame);
      uint32s_index_commit(idx);
      if (idx->additions_size.count == idx->additions_size.capacity)
         break;
   }
   CHECK(uint32s_index_get(idx, 1) != NULL, "interval 1 collected block 1");
   uint32s_index_free(idx);
   lane_done("index_interval1", NULL);
}

/* Rewinding pops objects off the index; each popped object is freed
 * (LeakSanitizer reports it otherwise). */
static void lane_index_pop(void)
{
   uint32s_index_t *idx = uint32s_index_new(1, 4, 2);
   uint64_t frame;
   uint32_t obj;

   reset_counters();
   for (frame = 1; frame <= 10; frame++)
   {
      obj = (uint32_t)frame;
      uint32s_index_insert(idx, &obj, frame);
   }
   uint32s_index_remove_after(idx, 0);
   CHECK(uint32s_index_count(idx) == 1, "pop left %u objects",
         (unsigned)uint32s_index_count(idx));
   uint32s_index_free(idx);
   lane_done("index_pop", NULL);
}

/* Block and superblock sizes come from the replay header.  A size the
 * index cannot use is refused before any index is built. */
static void lane_header_sizes(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 2];
   uint32_t words[REPLAY_HEADER_LEN];
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));

   reset_counters();
   memset(words, 0, sizeof(words));
   words[REPLAY_HEADER_BLOCK_SIZE_INDEX]        = swap_if_big32(2);
   words[REPLAY_HEADER_SUPERBLOCK_SIZE_INDEX]   = swap_if_big32(0);
   words[REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX] = swap_if_big32((4u << 24) | (2u << 16));
   memcpy(buf, words, sizeof(words));
   h->version = 2;
   h->file    = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(buf));
   CHECK(!bsv_movie_reset_playback(h), "bad sizes loaded");
   CHECK(!h->blocks && !h->superblocks, "index built from bad sizes");
   bsv_movie_free(h);
   lane_done("header_sizes", NULL);
}

/* A recorder built without statestream writes both block sizes as 0
 * and RAW checkpoints.  Such a replay plays on a statestream build,
 * with no index built for it. */
static void lane_header_no_layout(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 2 + 12 + STATE_SIZE];
   uint32_t words[REPLAY_HEADER_LEN];
   uint32_t sizes[3];
   uint8_t *p = buf;
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));

   reset_counters();
   memset(buf, 0, sizeof(buf));
   memset(words, 0, sizeof(words));
   memcpy(p, words, sizeof(words));
   p       += sizeof(words);
   *p++     = REPLAY_CHECKPOINT2_COMPRESSION_NONE;
   *p++     = REPLAY_CHECKPOINT2_ENCODING_RAW;
   sizes[0] = swap_if_big32(STATE_SIZE);
   sizes[1] = sizes[0];
   sizes[2] = sizes[0];
   memcpy(p, sizes, sizeof(sizes));
   h->version = 2;
   h->file    = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(buf));
   CHECK(bsv_movie_reset_playback(h), "replay without a block layout refused");
   CHECK(!h->blocks && !h->superblocks, "index built without a block layout");
   bsv_movie_free(h);
   lane_done("header_no_layout", NULL);
}

/* A version-1 header builds no block index; a statestream checkpoint
 * in that replay must fail, not read through the missing index. */
static void lane_no_index(void)
{
   static const uint8_t seq[] = { 0x00, 0x00, 0x03, 0x91, 0x00 };
   static uint8_t buf[12 + 64];
   bsv_movie_t *h;

   reset_counters();
   input_st.bsv_movie_state.flags = 0;
   h = statestream_handle(NULL, buf, seq, sizeof(seq), sizeof(seq));
   uint32s_index_free(h->blocks);
   uint32s_index_free(h->superblocks);
   h->blocks      = NULL;
   h->superblocks = NULL;
   CHECK(!load_statestream(h), "statestream decoded with no index");
   bsv_movie_free(h);
   lane_done("no_index", NULL);
}

/* A statestream checkpoint that fails to decode ends playback rather
 * than playing on against indexes that no longer line up. */
static void lane_decode_fail_ends(void)
{
   /* Superblock 5 was never defined. */
   static const uint8_t bad[] = { 0x00, 0x00, 0x03, 0x91, 0x05 };
   static uint8_t buf[4 + 1 + 2 + 1 + 2 + 12 + sizeof(bad)];
   uint32_t words[3];
   uint8_t *p = buf;
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));

   reset_counters();
   memset(buf, 0, sizeof(buf));
   p += 4 + 1 + 2;                /* backref, no keys, no inputs */
   *p++ = REPLAY_TOKEN_CHECKPOINT2_FRAME;
   *p++ = REPLAY_CHECKPOINT2_COMPRESSION_NONE;
   *p++ = REPLAY_CHECKPOINT2_ENCODING_STATESTREAM;
   words[0] = swap_if_big32(64);
   words[1] = swap_if_big32((uint32_t)sizeof(bad));
   words[2] = swap_if_big32((uint32_t)sizeof(bad));
   memcpy(p, words, sizeof(words));
   memcpy(p + sizeof(words), bad, sizeof(bad));
   h->version     = 2;
   h->blocks      = uint32s_index_new(4, 4, 2);
   h->superblocks = uint32s_index_new(2, 4, 2);
   h->file        = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(buf));
   input_st.bsv_movie_state.flags = 0;
   bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE, true);
   CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END,
         "failed checkpoint did not end the movie");
   input_st.bsv_movie_state.flags = 0;
   bsv_movie_free(h);
   lane_done("decode_fail_ends", NULL);
}

#endif

/* A damaged checkpoint ends playback only when the reader asks: a
 * seek reads with end_movie false, reports the failure and plays on. */
static void lane_damage_end_rule(void)
{
   static uint8_t buf[4 + 1 + 2 + 1 + 2 + 12 + 10];
   uint32_t words[3];
   uint8_t *p;
   int end_movie;

   reset_counters();
   for (end_movie = 0; end_movie < 2; end_movie++)
   {
      bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));
      memset(buf, 0, sizeof(buf));
      p    = buf + 4 + 1 + 2;     /* backref, no keys, no inputs */
      *p++ = REPLAY_TOKEN_CHECKPOINT2_FRAME;
      *p++ = REPLAY_CHECKPOINT2_COMPRESSION_NONE;
      *p++ = REPLAY_CHECKPOINT2_ENCODING_RAW;
      words[0] = words[1] = words[2] = swap_if_big32(64); /* 10 present */
      memcpy(p, words, sizeof(words));
      h->version = 2;
      h->file    = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(buf));
      input_st.bsv_movie_state.flags = 0;
      CHECK(!bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE,
               end_movie != 0), "cut-short checkpoint read");
      CHECK(!(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END)
            == !end_movie, "end_movie %d: MOVIE_END %s", end_movie,
            end_movie ? "not raised" : "raised by the loader");
      bsv_movie_free(h);
   }
   input_st.bsv_movie_state.flags = 0;
   lane_done("damage_end_rule", NULL);
}

#ifdef HAVE_STATESTREAM
/* A recorder's handle has cur_save matching its superblock sequence
 * (cur_save_valid).  A decode that fails part way has updated the
 * sequence but not cur_save, so the claim no longer holds. */
static void lane_decode_fail_invalid(void)
{
   static const uint8_t seq1[]  = { 0x00, 0x00, 0x03, 0x91, 0x00 };
   static const uint8_t no_sb[] = { 0x00, 0x00, 0x03, 0x91, 0x05 };
   static uint8_t buf[12 + 64];
   bsv_movie_t *h;

   reset_counters();
   input_st.bsv_movie_state.flags = 0;
   h = statestream_handle(NULL, buf, seq1, sizeof(seq1), sizeof(seq1));
   CHECK(load_statestream(h), "one-entry sequence failed to load");
   /* as the recorder leaves it after writing a checkpoint */
   h->cur_save_valid = true;
   statestream_handle(h, buf, no_sb, sizeof(no_sb), sizeof(no_sb));
   CHECK(!load_statestream(h), "sequence naming an unknown superblock loaded");
   CHECK(!h->cur_save_valid,
         "cur_save still claimed valid after a failed decode");
   input_st.bsv_movie_state.flags = 0;
   bsv_movie_free(h);
   lane_done("decode_fail_invalid", NULL);
}

/* Collecting an already unlinked object must not recreate its chain link. */
static void lane_index_hash_missing(void)
{
   uint32s_index_t *idx = uint32s_index_new(1, 2, 2);
   uint32_t obj;
   uint32_t *link;
   size_t keys;

   reset_counters();
   /* frame 1: object 1; frame 2: object 2, the one collected; frame 3:
    * object 3, which closes frame 2 for the commit */
   obj = 0x11; uint32s_index_insert(idx, &obj, 1);
   obj = 0x22; uint32s_index_insert(idx, &obj, 2);
   obj = 0x33; uint32s_index_insert(idx, &obj, 3);
   link = &idx->heads[idx->objects[2].hash & (idx->head_count - 1)];
   while (*link && *link != 3)
      link = &idx->objects[*link - 1].next;
   CHECK(*link == 3, "object missing before fixture removal");
   if (*link)
   {
      *link = idx->objects[2].next;
      idx->live--;
   }
   keys = idx->live;
   uint32s_index_commit(idx);
   CHECK(idx->objects[2].data == NULL, "object 2 was not collected");
   CHECK(idx->live == keys, "collecting an unlinked object changed the index size");
   uint32s_index_free(idx);
   lane_done("index_hash_missing", NULL);
}

/* The checkpoint-config word is stored little-endian, like every other
 * header field: byte 3 the commit interval, byte 2 the threshold.  A
 * little-endian machine passes these two lanes with or without the
 * swap; they guard big-endian builds, which would otherwise write and
 * read the word in the other order. */
static void lane_config_read_order(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 2 + 12 + STATE_SIZE];
   uint32_t sizes[3];
   uint8_t *p = buf + REPLAY_HEADER_LEN_BYTES;
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));

   reset_counters();
   memset(buf, 0, sizeof(buf));
   buf[REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX * 4 + 2] = 5;
   buf[REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX * 4 + 3] = 7;
   *p++     = REPLAY_CHECKPOINT2_COMPRESSION_NONE;
   *p++     = REPLAY_CHECKPOINT2_ENCODING_RAW;
   sizes[0] = swap_if_big32(STATE_SIZE);
   sizes[1] = sizes[0];
   sizes[2] = sizes[0];
   memcpy(p, sizes, sizeof(sizes));
   h->version = 2;
   h->file    = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(buf));
   CHECK(bsv_movie_reset_playback(h), "replay with a commit config refused");
   CHECK(h->commit_interval == 7 && h->commit_threshold == 5,
         "commit config read as interval %u threshold %u, not 7 and 5",
         (unsigned)h->commit_interval, (unsigned)h->commit_threshold);
   bsv_movie_free(h);
   lane_done("config_read_order", NULL);
}

static void lane_config_write_order(const char *path)
{
   uint8_t start[STATE_SIZE];
   void *data  = NULL;
   int64_t len = 0;
   uint8_t *cfg;

   reset_counters();
   record(path, 2, false, start);
   CHECK(filestream_read_file(path, &data, &len)
         && len >= REPLAY_HEADER_LEN_BYTES, "read recorded replay");
   if (data && len >= REPLAY_HEADER_LEN_BYTES)
   {
      cfg = (uint8_t*)data + REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX * 4;
      /* byte 0 is unused and byte 3 holds the (non-zero) interval */
      CHECK(cfg[0] == 0 && cfg[3] != 0,
            "commit config written as bytes %u %u %u %u",
            cfg[0], cfg[1], cfg[2], cfg[3]);
   }
   free(data);
   lane_done("config_write_order", NULL);
}
#endif

/* A version-1 replay whose initial state is cut short is refused, and
 * the buffer the state was read into is freed (ASan reports a leak). */
static void lane_v1_short_state(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 16];
   uint32_t words[REPLAY_HEADER_LEN];
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));

   reset_counters();
   memset(words, 0, sizeof(words));
   words[REPLAY_HEADER_STATE_SIZE_INDEX] = swap_if_big32(64);
   memcpy(buf, words, sizeof(words));
   h->version = 1;
   h->file    = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(buf));
   CHECK(!bsv_movie_reset_playback(h), "short version-1 state loaded");
   bsv_movie_free(h);
   lane_done("v1_short_state", NULL);
}

/* Defined in bsvmovie.c; no header declares it. */
bool replay_check_same_timeline(bsv_movie_t *movie,
      uint8_t *other_movie, int64_t other_len);

/* A handle over an in-memory replay, positioned at its start. */
static bsv_movie_t *mem_handle(uint8_t *buf, size_t len, uint32_t version)
{
   bsv_movie_t *h  = (bsv_movie_t*)calloc(1, sizeof(*h));
   h->version      = version;
   h->min_file_pos = REPLAY_HEADER_LEN_BYTES;
   h->frame_mask   = 3;          /* the ring every real handle carries */
   h->frame_pos    = (size_t*)calloc(4, sizeof(size_t));
   h->file         = intfstream_open_memory(buf,
         RETRO_VFS_FILE_ACCESS_READ_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE,
         len);
   return h;
}

/* Comparing timelines reads each frame's inputs into a fixed buffer;
 * a frame claiming more inputs than a frame can hold is refused. */
static void lane_timeline_inputs(void)
{
   const size_t len = REPLAY_HEADER_LEN_BYTES + 4 + 1 + 2
      + 60000 * sizeof(bsv_input_data_t) + 1;
   uint8_t *buf = (uint8_t*)calloc(1, len);
   bsv_movie_t *h = mem_handle(buf, len, 2);

   reset_counters();
   buf[REPLAY_HEADER_LEN_BYTES + 5] = 60000 & 0xff;
   buf[REPLAY_HEADER_LEN_BYTES + 6] = 60000 >> 8;
   intfstream_seek(h->file, (int64_t)len, SEEK_SET);
   CHECK(!replay_check_same_timeline(h, buf, len),
         "60000-input frame compared as the same timeline");
   bsv_movie_free(h);
   free(buf);
   lane_done("timeline_inputs", NULL);
}

/* Two copies of one replay are the same timeline: the frame count in
 * the header and the checkpoints' data are not compared, the inputs
 * are.  The other replay is compared where it lies in memory. */
static void lane_timeline_same(void)
{
   enum { FRAME = 4 + 1 + 2 + sizeof(bsv_input_data_t) + 1,
          CP2   = 4 + 1 + 2 + 1 + 2 + 12 + 8 };
   static uint8_t mine[REPLAY_HEADER_LEN_BYTES + 2 * FRAME + CP2];
   static uint8_t theirs[sizeof(mine)];
   uint32_t words[3];
   uint16_t one = swap_if_big16(1);
   uint8_t *p;
   bsv_movie_t *h;
   unsigned i;

   reset_counters();
   memset(mine, 0, sizeof(mine));
   p = mine + REPLAY_HEADER_LEN_BYTES;
   for (i = 0; i < 2; i++)
   {
      p += 4 + 1;                           /* backref, no keys */
      memcpy(p, &one, 2); p += 2;           /* one input */
      memset(p, 0x30 + i, sizeof(bsv_input_data_t));
      p += sizeof(bsv_input_data_t);
      *p++ = REPLAY_TOKEN_REGULAR_FRAME;
   }
   p += 4 + 1 + 2;                          /* no keys, no inputs */
   *p++ = REPLAY_TOKEN_CHECKPOINT2_FRAME;
   *p++ = REPLAY_CHECKPOINT2_COMPRESSION_NONE;
   *p++ = REPLAY_CHECKPOINT2_ENCODING_RAW;
   words[0] = words[1] = words[2] = swap_if_big32(8);
   memcpy(p, words, sizeof(words)); p += sizeof(words);
   memset(p, 0x77, 8);

   memcpy(theirs, mine, sizeof(mine));
   h = mem_handle(mine, sizeof(mine), 2);
   intfstream_seek(h->file, (int64_t)sizeof(mine), SEEK_SET);
   CHECK(replay_check_same_timeline(h, theirs, sizeof(theirs)),
         "a replay and its copy compared as different timelines");
   CHECK(intfstream_tell(h->file) == (int64_t)sizeof(mine),
         "the comparison moved the movie's position");

   ((uint32_t*)theirs)[REPLAY_HEADER_FRAME_COUNT_INDEX] = swap_if_big32(99);
   theirs[sizeof(theirs) - 1] ^= 0xFF;      /* checkpoint data */
   CHECK(replay_check_same_timeline(h, theirs, sizeof(theirs)),
         "frame count or checkpoint data made a different timeline");

   theirs[REPLAY_HEADER_LEN_BYTES + FRAME + 7] ^= 0xFF; /* frame 1 input */
   CHECK(!replay_check_same_timeline(h, theirs, sizeof(theirs)),
         "different inputs compared as the same timeline");

   /* a savestate taken earlier, two frames in, is the same timeline */
   memcpy(theirs, mine, sizeof(mine));
   CHECK(replay_check_same_timeline(h, theirs,
            REPLAY_HEADER_LEN_BYTES + 2 * FRAME),
         "an earlier savestate's replay compared as a different timeline");

   bsv_movie_free(h);
   lane_done("timeline_same", NULL);
}

/* A savestate's replay block declares its own length; it may not
 * claim more bytes than the block holds. */
static void lane_state_replay_len(void)
{
   static uint8_t file[1 << 16];
   const int64_t ident = 0x1234;
   uint8_t *block = (uint8_t*)calloc(1, 4 + REPLAY_HEADER_LEN_BYTES);
   int32_t loaded_len = swap_if_big32(1 << 15);
   int64_t ident_le   = swap_if_big64(ident);
   bsv_movie_t *h = mem_handle(file, sizeof(file), 2);

   reset_counters();
   memcpy(block, &loaded_len, 4);
   memcpy(block + 4 + REPLAY_HEADER_IDENTIFIER_INDEX * 4, &ident_le, 8);
   h->identifier = ident;
   input_st.bsv_movie_state_handle = h;
   input_st.bsv_movie_state.flags  = BSV_FLAG_MOVIE_RECORDING;
   CHECK(!replay_set_serialized_data(&input_st, block, 4 + REPLAY_HEADER_LEN_BYTES),
         "replay block longer than its savestate block accepted");
   input_st.bsv_movie_state_handle = NULL;
   input_st.bsv_movie_state.flags  = 0;
   bsv_movie_free(h);
   free(block);
   lane_done("state_replay_len", NULL);
}

/* A savestate copies the replay into its replay block.  A copy cut
 * short is refused, so the savestate is saved without a replay block
 * rather than with a damaged one.  The handle is placed past the end
 * of a file shorter than its position, the state a failed read
 * leaves. */
static bool serialize_from(const char *path, int64_t pos)
{
   static uint8_t block[4 + 256];
   bool ret        = true;
   bsv_movie_t *h  = (bsv_movie_t*)calloc(1, sizeof(*h));
   h->file = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(h->file != NULL, "open replay file");
   if (h->file)
   {
      intfstream_seek(h->file, pos, SEEK_SET);
      CHECK(intfstream_tell(h->file) == pos, "handle not placed at %d",
            (int)pos);
      input_st.bsv_movie_state_handle = h;
      input_st.bsv_movie_state.flags  = BSV_FLAG_MOVIE_RECORDING;
      ret = replay_get_serialized_data(&input_st, block);
      input_st.bsv_movie_state_handle = NULL;
      input_st.bsv_movie_state.flags  = 0;
   }
   bsv_movie_free(h);
   return ret;
}

static void lane_serialize_short(const char *path)
{
   static uint8_t data[256];

   reset_counters();
   CHECK(filestream_write_file(path, data, sizeof(data)), "write replay file");
   CHECK(serialize_from(path, sizeof(data)), "whole replay copy refused");
   truncate_file(path, sizeof(data) / 2);
   CHECK(!serialize_from(path, sizeof(data)),
         "replay copy cut short accepted");
   lane_done("serialize_short", NULL);
}

/* Recording stages events in fixed arrays; a core that polls more
 * than they hold must not write past them. */
static void lane_event_capacity(void)
{
   unsigned i;
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));

   reset_counters();
   for (i = 0; i < 600; i++)
      bsv_movie_push_input_event(h, 0, 1, 0, (uint16_t)i, 1);
   for (i = 0; i < 200; i++)
      bsv_movie_push_key_event(h, 1, 0, i, i);
   CHECK(h->input_event_count == ARRAY_SIZE(h->input_events),
         "input events staged: %u", (unsigned)h->input_event_count);
   CHECK(h->key_event_count == ARRAY_SIZE(h->key_events),
         "key events staged: %u", (unsigned)h->key_event_count);
   free(h);
   lane_done("event_capacity", NULL);
}

/* While a replay plays, the core's keys are the recorded ones, given
 * back whatever the frontend's binds or Game Focus are now, and a key
 * pressed on the keyboard meanwhile is not passed on.  A recording
 * keeps what reached the core, and run-ahead's second instance gets
 * the same keys. */
struct core_key { bool down; unsigned code; uint32_t character; uint16_t mod; };
static struct core_key core_keys[8], second_keys[8];
static unsigned n_core_keys, n_second_keys;

static void core_key_cb(bool down, unsigned code, uint32_t character,
      uint16_t mod)
{
   if (n_core_keys < ARRAY_SIZE(core_keys))
   {
      core_keys[n_core_keys].down      = down;
      core_keys[n_core_keys].code      = code;
      core_keys[n_core_keys].character = character;
      core_keys[n_core_keys].mod       = mod;
   }
   n_core_keys++;
}

static void second_key_cb(bool down, unsigned code, uint32_t character,
      uint16_t mod)
{
   if (n_second_keys < ARRAY_SIZE(second_keys))
   {
      second_keys[n_second_keys].down      = down;
      second_keys[n_second_keys].code      = code;
      second_keys[n_second_keys].character = character;
      second_keys[n_second_keys].mod       = mod;
   }
   n_second_keys++;
}

static void lane_core_keys(void)
{
   bsv_movie_t *h               = (bsv_movie_t*)calloc(1, sizeof(*h));
   bsv_movie_t *saved_handle    = input_st.bsv_movie_state_handle;
   uint16_t saved_flags         = input_st.bsv_movie_state.flags;
   retro_keyboard_event_t saved_key      = runloop_st.key_event;
   retro_keyboard_event_t saved_frontend = runloop_st.frontend_key_event;
   retro_keyboard_event_t saved_second   = runloop_st.secondary_key_event;

   reset_counters();
   n_core_keys = n_second_keys        = 0;
   runloop_st.key_event               = core_key_cb;
   runloop_st.frontend_key_event      = core_key_cb;
   runloop_st.secondary_key_event     = second_key_cb;
   input_st.bsv_movie_state_handle    = h;

   /* recording: what reaches the core is kept */
   input_st.bsv_movie_state.flags     = BSV_FLAG_MOVIE_RECORDING;
   input_keyboard_event_core(true, RETROK_x, 'x', RETROKMOD_SHIFT, false);
   input_keyboard_event_core(false, RETROK_x, 0, 0, false);
   CHECK(n_core_keys == 2 && n_second_keys == 2,
         "recording: core saw %u keys, second instance %u",
         n_core_keys, n_second_keys);
   CHECK(h->key_event_count == 2, "recording kept %u keys",
         (unsigned)h->key_event_count);

   /* playback: the recorded keys go back to the core as they were */
   n_core_keys = n_second_keys        = 0;
   input_st.bsv_movie_state.flags     = BSV_FLAG_MOVIE_PLAYBACK;
   bsv_movie_poll(&input_st);
   CHECK(n_core_keys == 2 && n_second_keys == 2,
         "playback: core saw %u recorded keys, second instance %u",
         n_core_keys, n_second_keys);
   CHECK(   core_keys[0].down && core_keys[0].code == RETROK_x
         && core_keys[0].character == 'x'
         && core_keys[0].mod == RETROKMOD_SHIFT
         && !core_keys[1].down && core_keys[1].code == RETROK_x,
         "playback: recorded keys changed on their way to the core");
   CHECK(   second_keys[0].down && second_keys[0].code == RETROK_x
         && !second_keys[1].down,
         "playback: second instance missed the recorded keys");
   CHECK(h->key_event_count == 0, "playback left %u keys staged",
         (unsigned)h->key_event_count);

   /* playback: a key pressed on the keyboard does not reach the core */
   n_core_keys = n_second_keys        = 0;
   input_keyboard_event_core(true, RETROK_F1, 0, 0, false);
   input_keyboard_event_core(false, RETROK_F1, 0, 0, false);
   CHECK(n_core_keys == 0 && n_second_keys == 0,
         "playback: %u live keys reached the core", n_core_keys);

   /* the replay has ended: the keyboard's keys reach the core again */
   input_st.bsv_movie_state.flags    |= BSV_FLAG_MOVIE_END;
   input_keyboard_event_core(true, RETROK_F1, 0, 0, false);
   CHECK(n_core_keys == 1, "after the replay the core saw %u keys",
         n_core_keys);

   input_st.bsv_movie_state_handle    = saved_handle;
   input_st.bsv_movie_state.flags     = saved_flags;
   runloop_st.key_event               = saved_key;
   runloop_st.frontend_key_event      = saved_frontend;
   runloop_st.secondary_key_event     = saved_second;
   free(h);
   lane_done("core_keys", NULL);
}

static void lane_input_events(void)
{
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));
   int16_t value = 0;

   reset_counters();
   h->version = 2;
   bsv_movie_push_input_event(h, 0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_MASK, 8);
   bsv_movie_push_input_event(h, 1, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_MASK, 32);
   bsv_movie_push_input_event(h, 0, RETRO_DEVICE_ANALOG, 1, 0, -1234);
   CHECK(bsv_movie_handle_read_input_event(h, 0, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_MASK, &value) && value == 8,
         "first port joypad mask was not replayed");
   CHECK(bsv_movie_handle_read_input_event(h, 1, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_MASK, &value) && value == 32,
         "second port joypad mask was not replayed");
   CHECK(bsv_movie_handle_read_input_event(h, 0, RETRO_DEVICE_ANALOG, 1, 0,
            &value) && value == -1234,
         "signed analog input was not replayed");
   CHECK(!bsv_movie_handle_read_input_event(h, 0, RETRO_DEVICE_ANALOG, 0, 0,
            &value), "input from a different index was replayed");
   free(h);
   lane_done("input_events", NULL);
}

/* Seeking to a frame in a replay with no checkpoint before it has
 * nowhere to go, and says so. */
static void lane_seek_no_checkpoint(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES];
   bsv_movie_t *h = mem_handle(buf, sizeof(buf), 2);

   reset_counters();
   input_st.bsv_movie_state_handle = h;
   input_st.bsv_movie_state.flags  = 0;
   CHECK(!movie_seek_to_frame(&input_st, 5),
         "seek succeeded with no checkpoint");
   input_st.bsv_movie_state_handle = NULL;
   input_st.bsv_movie_state.flags  = 0;
   bsv_movie_free(h);
   lane_done("seek_no_checkpoint", NULL);
}

/* A checkpoint size from the file is unsigned; one too large to be
 * real must not seek backwards. */
static void lane_checkpoint_seek(void)
{
   static uint8_t buf[1 + 2 + 1 + 8 + 16];
   bsv_movie_t *h = mem_handle(buf, sizeof(buf), 1);
   bool ret;
   int i;

   reset_counters();
   buf[3] = REPLAY_TOKEN_CHECKPOINT_FRAME;
   buf[4] = 0xf8;                    /* 2^64 - 8, little-endian */
   for (i = 5; i < 12; i++)
      buf[i] = 0xff;
   intfstream_seek(h->file, 0, SEEK_SET);
   input_st.bsv_movie_state.flags = 0;
   ret = bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_UPDATE, false);
   CHECK(!(ret && intfstream_tell(h->file) < 12),
         "checkpoint size seeked backwards to %d",
         (int)intfstream_tell(h->file));
   bsv_movie_free(h);
   lane_done("checkpoint_seek", NULL);
}

/* A legacy checkpoint frame's size is the file's.  One that wraps
 * (2^64 - 8 seeks back into its own frame) or runs past the file
 * leaves nothing to seek to and nothing to compare. */
static void lane_skips(void)
{
   static uint8_t seekf[REPLAY_HEADER_LEN_BYTES + 4 + 8 + 16];
   static uint8_t timef[REPLAY_HEADER_LEN_BYTES + 4 + 8 + 4];
   uint64_t wrap = swap_if_big64(~(uint64_t)7);
   uint64_t past = swap_if_big64((uint64_t)1 << 62);
   uint8_t *p;
   bsv_movie_t *h;

   reset_counters();

   /* frame 0: no keys, no inputs, a checkpoint of 2^64 - 8 bytes */
   p    = seekf + REPLAY_HEADER_LEN_BYTES;
   p[3] = REPLAY_TOKEN_CHECKPOINT_FRAME;
   memcpy(p + 4, &wrap, sizeof(wrap));
   h = mem_handle(seekf, sizeof(seekf), 1);
   input_st.bsv_movie_state_handle = h;
   input_st.bsv_movie_state.flags  = 0;
   CHECK(!movie_seek_to_frame(&input_st, 5),
         "seek landed on a checkpoint whose size wraps");
   input_st.bsv_movie_state_handle = NULL;
   bsv_movie_free(h);

   /* a checkpoint of 2^62 bytes, then a regular frame; compared with
    * itself */
   p    = timef + REPLAY_HEADER_LEN_BYTES;
   p[3] = REPLAY_TOKEN_CHECKPOINT_FRAME;
   memcpy(p + 4, &past, sizeof(past));
   p[12 + 3] = REPLAY_TOKEN_REGULAR_FRAME;
   h = mem_handle(timef, sizeof(timef), 1);
   intfstream_seek(h->file, (int64_t)sizeof(timef), SEEK_SET);
   CHECK(!replay_check_same_timeline(h, timef, sizeof(timef)),
         "a checkpoint size past the file compared as the same timeline");
   bsv_movie_free(h);

   input_st.bsv_movie_state.flags = 0;
   lane_done("skips", NULL);
}

/* One frame of a version-1 replay at @p: @keys and @inputs events, the
 * first input @value, then @token. Returns its length. */
static size_t put_frame(uint8_t *p, uint8_t keys, uint16_t inputs,
      int16_t value, uint8_t token)
{
   size_t   n   = 0;
   uint16_t cnt = swap_if_big16(inputs);
   p[n++] = keys;
   if (keys <= 128)
   {
      memset(p + n, 0, keys * sizeof(bsv_key_data_t));
      n += keys * sizeof(bsv_key_data_t);
   }
   memcpy(p + n, &cnt, 2);
   n += 2;
   if (inputs && inputs <= BSV_MOVIE_MAX_INPUT_EVENTS)
   {
      bsv_input_data_t e;
      memset(p + n, 0, inputs * sizeof(e));
      memset(&e, 0, sizeof(e));
      e.device = RETRO_DEVICE_JOYPAD;
      e.value  = (int16_t)swap_if_big16((uint16_t)value);
      memcpy(p + n, &e, sizeof(e));
      n += inputs * sizeof(e);
   }
   p[n++] = token;
   return n;
}

/* A frame whose counts are more than a frame can hold is refused, and the
 * input calls of a movie that plays on - a seek met it - walk none of it. */
static void lane_event_counts(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 64];
   static const struct { uint8_t keys; uint16_t inputs; } bad[] = {
      { 129, 0 }, { 255, 0 }, { 0, BSV_MOVIE_MAX_INPUT_EVENTS + 1 },
      { 0, 65535 }, { 128, 0 }, { 0, BSV_MOVIE_MAX_INPUT_EVENTS } };
   size_t i;

   reset_counters();
   for (i = 0; i < ARRAY_SIZE(bad); i++)
   {
      /* the last two are within bounds, but the file ends first */
      uint8_t frame_buf[8];
      int16_t val    = 0;
      bsv_movie_t *h = mem_handle(buf, sizeof(buf), 1);
      frame_buf[0]   = bad[i].keys;
      frame_buf[1]   = (uint8_t)bad[i].inputs;
      frame_buf[2]   = (uint8_t)(bad[i].inputs >> 8);
      memset(buf, 0, sizeof(buf));
      memcpy(buf + REPLAY_HEADER_LEN_BYTES, frame_buf, 3);
      h->playback          = true;
      h->key_event_count   = 3;
      h->input_event_count = 3;
      intfstream_seek(h->file, REPLAY_HEADER_LEN_BYTES, SEEK_SET);
      CHECK(!bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_UPDATE, false),
            "counts %u: a damaged frame was read", (unsigned)i);
      CHECK(!h->key_event_count && !h->input_event_count,
            "counts %u: %u key and %u input events left", (unsigned)i,
            (unsigned)h->key_event_count, (unsigned)h->input_event_count);
      CHECK(!bsv_movie_handle_read_input_event(h, 9, 9, 9, 9, &val),
            "counts %u: an event was found", (unsigned)i);
      bsv_movie_free(h);
   }
   {
      bsv_movie_t *h = mem_handle(buf, sizeof(buf), 1);
      put_frame(buf, 0, 0, 0, 'x');
      intfstream_seek(h->file, 0, SEEK_SET);
      CHECK(!bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_UPDATE, false),
            "a frame of an unknown kind was read");
      bsv_movie_free(h);
   }
   /* A frame full to the last event is read whole */
   for (i = 0; i < 2; i++)
   {
      static uint8_t full[8 + 128 * sizeof(bsv_key_data_t)
         + BSV_MOVIE_MAX_INPUT_EVENTS * sizeof(bsv_input_data_t)];
      uint8_t  keys   = i ? 0 : 128;
      uint16_t inputs = i ? BSV_MOVIE_MAX_INPUT_EVENTS : 0;
      size_t   n      = put_frame(full, keys, inputs, 7,
            REPLAY_TOKEN_REGULAR_FRAME);
      bsv_movie_t *h  = mem_handle(full, n, 1);
      h->version      = 1;
      intfstream_seek(h->file, 0, SEEK_SET);
      CHECK(bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_UPDATE, false),
            "a full frame of %u keys, %u inputs was refused",
            (unsigned)keys, (unsigned)inputs);
      CHECK(h->key_event_count == keys && h->input_event_count == inputs
            && intfstream_tell(h->file) == (int64_t)n,
            "%u keys, %u inputs and %u bytes read of a full frame",
            (unsigned)h->key_event_count, (unsigned)h->input_event_count,
            (unsigned)intfstream_tell(h->file));
      bsv_movie_free(h);
   }
   lane_done("event_counts", NULL);
}

/* Skipping to the next checkpoint with none ahead leaves the replay where
 * it was, playing. */
static void lane_no_next_checkpoint(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 512];
   bsv_movie_t *h;
   size_t n = REPLAY_HEADER_LEN_BYTES;
   int64_t pos;
   unsigned i;

   reset_counters();
   for (i = 0; i < 20; i++)
      n += put_frame(buf + n, 0, 1, (int16_t)(100 + i),
            REPLAY_TOKEN_REGULAR_FRAME);
   h           = mem_handle(buf, n, 1);
   h->playback = true;
   intfstream_seek(h->file, REPLAY_HEADER_LEN_BYTES, SEEK_SET);
   bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_UPDATE, false);
   input_st.bsv_movie_state_handle = h;
   input_st.bsv_movie_state.flags  = BSV_FLAG_MOVIE_PLAYBACK
      | BSV_FLAG_MOVIE_NEXT_CHECKPOINT;
   bsv_movie_next_frame(&input_st, 0, true);
   pos = intfstream_tell(h->file);
   CHECK(pos == REPLAY_HEADER_LEN_BYTES + 2 * (int64_t)(1 + 2 + 8 + 1),
         "the replay moved to %d of %u", (int)pos, (unsigned)n);
   CHECK(h->frame_counter == 1, "at frame %u", (unsigned)h->frame_counter);
   CHECK(!(input_st.bsv_movie_state.flags
            & (BSV_FLAG_MOVIE_END | BSV_FLAG_MOVIE_SEEKING)),
         "flags %x", (unsigned)input_st.bsv_movie_state.flags);
   CHECK(bsv_movie_read_state(&input_st, 0, RETRO_DEVICE_JOYPAD, 0, 0) == 101,
         "the next frame's input is another's");
   input_st.bsv_movie_state_handle = NULL;
   input_st.bsv_movie_state.flags  = 0;
   bsv_movie_free(h);
   lane_done("no_next_checkpoint", NULL);
}

/* bsvmovie.c's own, for the state loader's use */
void bsv_movie_scan_from_start(bsv_movie_t *movie, int32_t len);

/* A recording rebuilt from its own file - a state load - starts its next
 * frame with that frame's events alone. */
static void lane_record_after_load(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 512];
   bsv_movie_t *h;
   size_t n = REPLAY_HEADER_LEN_BYTES;
   int16_t val = 0;
   unsigned i;

   reset_counters();
   for (i = 0; i < 4; i++)
      n += put_frame(buf + n, 0, 1, 1, REPLAY_TOKEN_REGULAR_FRAME);
   h = mem_handle(buf, sizeof(buf), 1);
   bsv_movie_scan_from_start(h, (int32_t)n);
   CHECK(h->frame_counter == 4 && intfstream_tell(h->file) == (int64_t)n,
         "scanned to frame %u at %d", (unsigned)h->frame_counter,
         (int)intfstream_tell(h->file));
   bsv_movie_push_input_event(h, 0, RETRO_DEVICE_JOYPAD, 0, 0, 0);
   CHECK(h->input_event_count == 1, "%u events in the new frame",
         (unsigned)h->input_event_count);
   CHECK(bsv_movie_handle_read_input_event(h, 0, RETRO_DEVICE_JOYPAD, 0, 0,
            &val) && val == 0, "the new frame would play back %d", (int)val);
   bsv_movie_free(h);
   lane_done("record_after_load", NULL);
}

/* A replay past what a savestate's 32-bit length can say is left out of
 * the savestate, and a rewind in one goes to where the frame is. */
static void lane_long_replay(const char *path)
{
   static uint8_t block[64];
   const int64_t base = (int64_t)3 << 30;
   bsv_movie_t *h     = mem_handle(block, sizeof(block), 1);

   reset_counters();
   intfstream_close(h->file);
   free(h->file);
   h->file = intfstream_open_file(path,
         RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(h->file != NULL, "open");
   /* Sparse where the file system can; one with no room for it, or no
    * such files, has no such replay either */
   if (     h->file
         && intfstream_truncate(h->file, (uint64_t)base + 24) == 0
         && intfstream_seek(h->file, base, SEEK_SET) >= 0
         && intfstream_tell(h->file) == base)
   {
      input_st.bsv_movie_state_handle = h;
      input_st.bsv_movie_state.flags  = BSV_FLAG_MOVIE_RECORDING;
      CHECK(replay_get_serialize_size(&input_st) == 0,
            "a 3 GiB replay asks for %u bytes",
            (unsigned)replay_get_serialize_size(&input_st));
      CHECK(!replay_get_serialized_data(&input_st, block),
            "a 3 GiB replay was copied to a savestate");
      if (sizeof(size_t) > 4)
      {
         h->frame_counter = 3;
         h->frame_pos[1]  = (size_t)base + 12;
         h->frame_pos[2]  = (size_t)base + 18;
         h->frame_pos[3]  = (size_t)base + 24;
         h->first_rewind  = false;
         intfstream_seek(h->file, base + 24, SEEK_SET);
         bsv_movie_frame_rewind(&input_st);
         CHECK(intfstream_tell(h->file) == base + 12
               && intfstream_get_size(h->file) == base + 12,
               "rewound to %.0f of %.0f, not %.0f",
               (double)intfstream_tell(h->file),
               (double)intfstream_get_size(h->file), (double)base + 12);
      }
   }
   input_st.bsv_movie_state_handle = NULL;
   input_st.bsv_movie_state.flags  = 0;
   bsv_movie_free(h);
   filestream_delete(path);
   lane_done("long_replay", NULL);
}

/* A legacy checkpoint frame cut short: the buffer it was read into is
 * freed, and no size may go on claiming it. */
static void lane_legacy_short(void)
{
   static uint8_t legacy[1 + 1 + 8 + 10];
   uint64_t size = swap_if_big64(64);
   bsv_movie_t *h;
   bool ret;

   reset_counters();
   legacy[0] = 0;                              /* no key events */
   legacy[1] = REPLAY_TOKEN_CHECKPOINT_FRAME;
   memcpy(legacy + 2, &size, sizeof(size));
   input_st.bsv_movie_state.flags = 0;
   h       = (bsv_movie_t*)calloc(1, sizeof(*h));
   h->file = intfstream_open_memory(legacy, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(legacy));
   ret = bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE, true);
   CHECK(!ret, "truncated legacy checkpoint loaded");
   CHECK(input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END,
         "truncated legacy checkpoint did not end the movie");
   CHECK(!h->cur_save && h->cur_save_size == 0,
         "cur_save_size %u with no buffer", (unsigned)h->cur_save_size);
   bsv_movie_free(h);
   input_st.bsv_movie_state.flags = 0;
   lane_done("legacy_short", NULL);
}

/* A raw uncompressed state is not copied on its way to the core where
 * the stream lends it.  @mode: 0 lent, 1 declined when the checkpoint
 * is read, 2 declined when the core takes it. */
static void lend_check(bsv_movie_t *h, const uint8_t *want, unsigned mode,
      const char *what)
{
   CHECK(!memcmp(core_state, want, STATE_SIZE),
         "%s %u: the core did not get the state", what, mode);
   if (mode == 0)
      CHECK(!h->cur_save, "%s: a lent state was copied", what);
   else
      CHECK(h->cur_save && h->cur_save_size == STATE_SIZE
            && !memcmp(h->cur_save, want, STATE_SIZE),
            "%s %u: a state not lent is not in cur_save", what, mode);
   CHECK(!h->ckpt_lent, "%s %u: still lent once taken", what, mode);
}

static void lane_lend(void)
{
   static uint8_t buf[REPLAY_HEADER_LEN_BYTES + 16 + STATE_SIZE];
   uint32_t words[REPLAY_HEADER_LEN];
   uint64_t size = swap_if_big64(STATE_SIZE);
   const uint8_t *want;
   bsv_movie_t *h;
   unsigned mode;

   reset_counters();
   for (mode = 0; mode < 3; mode++)
   {
      /* a checkpoint */
      input_st.bsv_movie_state.flags = 0;
      h    = checkpoint_handle(buf, STATE_SIZE, STATE_SIZE, STATE_SIZE,
            STATE_SIZE);
      want = buf + 12;
      memset(core_state, 0xEE, STATE_SIZE);
      view_declines = mode == 1;
      CHECK(bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
               REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE)
            && h->checkpoint_ready, "lend %u: checkpoint not ready", mode);
      CHECK(h->ckpt_lent == (mode != 1) && !h->cur_save == (mode != 1),
            "lend %u: checkpoint lent %d, cur_save %p", mode,
            (int)h->ckpt_lent, (void*)h->cur_save);
      view_declines = mode == 2;
      bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE, false);
      view_declines = false;
      lend_check(h, want, mode, "checkpoint");
      CHECK(intfstream_tell(h->file) == 12 + STATE_SIZE,
            "lend %u: stream left at %d", mode, (int)intfstream_tell(h->file));
      bsv_movie_free(h);

      /* a legacy checkpoint frame */
      buf[0] = 0;                              /* no key events */
      buf[1] = REPLAY_TOKEN_CHECKPOINT_FRAME;
      memcpy(buf + 2, &size, sizeof(size));
      want    = buf + 10;
      h       = (bsv_movie_t*)calloc(1, sizeof(*h));
      h->file = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE, 10 + STATE_SIZE);
      memset(core_state, 0xEE, STATE_SIZE);
      view_declines = mode == 1;
      CHECK(bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE, false)
            && h->checkpoint_ready, "lend %u: legacy frame not ready", mode);
      CHECK(h->ckpt_lent == (mode != 1), "lend %u: legacy frame lent %d",
            mode, (int)h->ckpt_lent);
      view_declines = mode == 2;
      bsv_movie_read_next_events(h, REPLAY_CPBEHAVIOR_DESERIALIZE, false);
      view_declines = false;
      lend_check(h, want, mode, "legacy frame");
      bsv_movie_free(h);

      /* a version-1 replay's initial state: the core takes it at once */
      if (mode == 2)
         continue;
      memset(words, 0, sizeof(words));
      words[REPLAY_HEADER_STATE_SIZE_INDEX] = swap_if_big32(STATE_SIZE);
      memcpy(buf, words, sizeof(words));
      want       = buf + REPLAY_HEADER_V0V1_LEN_BYTES;
      h          = (bsv_movie_t*)calloc(1, sizeof(*h));
      h->version = 1;
      h->file    = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE,
            REPLAY_HEADER_V0V1_LEN_BYTES + STATE_SIZE);
      memset(core_state, 0xEE, STATE_SIZE);
      view_declines = mode == 1;
      CHECK(bsv_movie_reset_playback(h), "lend %u: version-1 replay", mode);
      view_declines = false;
      lend_check(h, want, mode, "initial state");
      bsv_movie_free(h);
   }
   input_st.bsv_movie_state.flags = 0;
   lane_done("lend", NULL);
}

/* A savestate's replay block shorter than a replay header: refused
 * before the header is read past the block's end (ASan reports the
 * read). */
static void lane_short_block(void)
{
   static uint8_t file[1 << 12];
   uint8_t *block = (uint8_t*)malloc(8);
   int32_t loaded_len = swap_if_big32(REPLAY_HEADER_LEN_BYTES);
   bsv_movie_t *h = mem_handle(file, sizeof(file), 2);

   reset_counters();
   memcpy(block, &loaded_len, 4);
   memset(block + 4, 0, 4);
   h->identifier = 0;
   input_st.bsv_movie_state_handle = h;
   input_st.bsv_movie_state.flags  = BSV_FLAG_MOVIE_RECORDING;
   CHECK(!replay_set_serialized_data(&input_st, block, 8),
         "an 8-byte replay block was accepted");
   input_st.bsv_movie_state_handle = NULL;
   input_st.bsv_movie_state.flags  = 0;
   bsv_movie_free(h);
   free(block);
   lane_done("short_block", NULL);
}

/* The core asks for more state than can be allocated: the checkpoint
 * fails, and no size is left on the buffer it could not get (the exit
 * swaps it into last_save). */
static void lane_write_oom(void)
{
   bsv_movie_t *h = (bsv_movie_t*)calloc(1, sizeof(*h));
   int64_t ret;

   reset_counters();
   serialize_size_override = (size_t)1 << (sizeof(size_t) * 8 - 2);
   ret = bsv_movie_write_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW);
   serialize_size_override = 0;
   CHECK(ret < 0, "an unallocatable checkpoint was written");
   CHECK(!h->cur_save && !h->last_save
         && h->cur_save_size == 0 && h->last_save_size == 0,
         "sizes %u/%u left for buffers that were never allocated",
         (unsigned)h->cur_save_size, (unsigned)h->last_save_size);
   bsv_movie_free(h);
   lane_done("write_oom", NULL);
}

/* The name of the file recorded to is known from before the file is made
 * until it is closed, and one that a reader has mapped is replaced, not
 * cut to nothing under it. */
static void lane_record_in_use(const char *path)
{
   uint8_t start[STATE_SIZE];
   uint8_t *was, *seen;
   const uint8_t *view = NULL;
   int64_t len, got;
   RFILE *f;
   unsigned i;

   reset_counters();
   settings.uints.replay_checkpoint_interval = 0;
   record(path, 40, false, start);
   CHECK(!movie_is_recorded_to(path), "a finished recording is in use");
   CHECK(filestream_read_file(path, (void**)&was, &len) && was, "read");
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);

   CHECK(movie_start_record(&input_st, (char*)path), "start_record");
   task_queue_check();
   CHECK(movie_is_recorded_to(path), "not in use");
   CHECK(movie_is_recorded_to("/elsewhere/BSV_REPLAY_INIT_TEST.replay"), "not by name");
   CHECK(!movie_is_recorded_to("bsv_replay_init_test.replay1"), "another in use");
   CHECK(!movie_is_recorded_to(""), "no name in use");
   for (i = 0; i < 3; i++)
      frame(i);

   got  = f ? filestream_view(f, (uint64_t)len, &view) : -1;
   seen = (uint8_t*)malloc((size_t)len);
   if (got < 0 && f)
      got = filestream_read(f, seen, len);
   else if (view)
      memcpy(seen, view, (size_t)got);
   CHECK(got == len && !memcmp(seen, was, (size_t)len),
         "the reader lost the file it had");
   if (f)
      filestream_close(f);
   free(seen);
   free(was);
   CHECK(movie_stop(&input_st), "halt");
   CHECK(!movie_is_recorded_to(path), "in use after halt");
   lane_done("record_in_use", NULL);
}

#ifndef _WIN32
#include <signal.h>
#include <sys/resource.h>

static void disk_room(rlim_t bytes)
{
   struct rlimit limit;
   getrlimit(RLIMIT_FSIZE, &limit);
   limit.rlim_cur = bytes == RLIM_INFINITY ? limit.rlim_max : bytes;
   setrlimit(RLIMIT_FSIZE, &limit);
}

static unsigned frames_played(const char *path, unsigned frames)
{
   unsigned played;
   unpause();
   CHECK(play(path), "start_playback");
   for (played = 0; played <= frames + 2 && !paused(); played++)
      frame(played);
   close_content();
   unpause();
   return played;
}

/* A disk that fills up as a replay is recorded: it stops, and what is
 * there plays, every frame of it and no more. The room that comes back
 * leaves no gap. */
static void lane_record_full_disk(const char *path, bool compress,
      unsigned interval)
{
   unsigned room, i, frames, played, whole, kept = 0, gone = 0;
   int64_t len;
   uint8_t start[STATE_SIZE];

   reset_counters();
   signal(SIGXFSZ, SIG_IGN);
   settings.bools.savestate_file_compression = compress;
   settings.uints.replay_checkpoint_interval = interval;
   for (room = 0; room < 400000; room += 9973)
   {
      uint32_t *file = NULL;
      unpause();
      fill_state(room);
      disk_room(room);
      CHECK(movie_start_record(&input_st, (char*)path), "start_record");
      task_queue_check();
      for (i = 0; i < 60000 && !paused()
            && (input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING); i++)
         frame(i);
      disk_room(RLIM_INFINITY);
      CHECK(i < 60000, "%u bytes: still recording", room);
      CHECK(!input_st.bsv_movie_state_handle
            && !input_st.bsv_movie_state_next_handle, "handle left");
      CHECK(!movie_is_recorded_to(path), "still in use");
      if (!path_is_valid(path))
      {
         gone++;
         continue;
      }
      kept++;
      CHECK(filestream_read_file(path, (void**)&file, &len) && file, "read");
      frames = swap_if_big32(file[REPLAY_HEADER_FRAME_COUNT_INDEX]);
      free(file);
      CHECK(frames && frames <= i, "%u frames of %u", frames, i);
      CHECK(len <= room, "%d bytes in %u", (int)len, room);
      played = frames_played(path, frames);
      CHECK(!msgs_failed_load, "%u bytes: does not play", room);
      /* as one that was stopped there plays */
      record(path, frames, compress, start);
      CHECK(compress || path_get_size(path) == len,
            "%u bytes: a part of a frame is left", room);
      whole = frames_played(path, frames);
      CHECK(played == whole && whole + 1 >= frames,
            "%u bytes: %u frames, %u played, not %u", room, frames, played, whole);
   }
   CHECK(kept > 20 && gone, "%u kept, %u gone", kept, gone);
   CHECK(msgs_cut_short == kept && msgs_record_failed == gone,
         "%u said to be cut short, %u to have failed",
         msgs_cut_short, msgs_record_failed);
   settings.uints.replay_checkpoint_interval = 0;
   lane_done("record_full_disk", compress ? "zstd" : "raw");
}
#endif

#ifdef BSV_TEST_NETPLAY
#include "bsv_netplay_test.inc"
#endif

int main(int argc, char **argv)
{
   const char *path = "bsv_replay_init_test.replay";
   (void)argc; (void)argv;

   task_queue_init(false, NULL);
   settings.uints.replay_checkpoint_interval   = 0;
   settings.bools.replay_checkpoint_deserialize = true;

   lane_roundtrip(path, false);
   lane_roundtrip(path, true);
   lane_truncated(path);
   lane_empty(path);
   lane_stray();
   lane_checkpoint();
   lane_damage_end_rule();
#ifdef HAVE_STATESTREAM
   lane_statestream();
   lane_index_gc();
   lane_index_interval1();
   lane_index_pop();
   lane_header_sizes();
   lane_header_no_layout();
   lane_no_index();
   lane_decode_fail_ends();
   lane_decode_fail_invalid();
   lane_index_hash_missing();
   lane_config_read_order();
   lane_config_write_order(path);
#endif
   lane_timeline_inputs();
   lane_timeline_same();
   lane_state_replay_len();
   lane_serialize_short(path);
   lane_event_capacity();
   lane_input_events();
   lane_core_keys();
   lane_seek_no_checkpoint();
   lane_checkpoint_seek();
   lane_skips();
   lane_event_counts();
   lane_no_next_checkpoint();
   lane_record_after_load();
   lane_long_replay(path);
   lane_legacy_short();
   lane_lend();
   lane_v1_short_state();
   lane_short_block();
   lane_write_oom();
   lane_record_waits_for_load(path);
   lane_record_truncates(path);
   lane_record_in_use(path);
#ifndef _WIN32
   lane_record_full_disk(path, false, 0);
   lane_record_full_disk(path, true, 1);
#endif
#ifdef BSV_TEST_NETPLAY
   lane_netplay();
#endif

   filestream_delete(path);
   task_queue_deinit();

   if (n_fail)
   {
      fprintf(stderr, "%u failure(s)\n", n_fail);
      return 1;
   }
   puts("bsv_replay_init_test: all lanes pass");
   return 0;
}
