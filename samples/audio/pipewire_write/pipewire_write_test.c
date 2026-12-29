/* audio/drivers/pipewire.c's write, against its own ring.
 *
 * A write longer than the ring's high-water mark used to log an error and
 * take nothing, on every call: at a low latency setting a frame of audio
 * is longer than the mark, so the stream went silent and the log filled
 * at the frame rate. A write now takes what the ring has room for, in
 * whole frames, and blocking waits for the rest in parts. The process
 * callbacks, on the graph's thread, count a cycle with no buffer to
 * take rather than logging it.
 *
 * The driver is this translation unit, built against the system's
 * PipeWire headers; the pw_* calls are stand-ins, and the loop wait is
 * the graph: each wait consumes a quantum from the ring. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "../../../audio/drivers/pipewire.c"

/* The shared half too, beside the stand-ins the driver calls. */
#define pipewire_loop_wait_ms      core_loop_wait_ms
#define pipewire_core_init         core_core_init
#define pipewire_core_deinit       core_core_deinit
#define pipewire_core_wait_resync  core_core_wait_resync
#define pipewire_stream_set_active core_stream_set_active
#include "../../../audio/common/pipewire.c"
#undef pipewire_loop_wait_ms
#undef pipewire_core_init
#undef pipewire_core_deinit
#undef pipewire_core_wait_resync
#undef pipewire_stream_set_active

static unsigned failures  = 0;
static unsigned log_lines = 0;

#define CHECK(cond, msg, a, b) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s (%ld, %ld)\n", __FILE__, __LINE__, \
               msg, (long)(a), (long)(b)); \
         failures++; \
      } \
   } while (0)

/* The audio the graph takes a wait, and the stream it plays from. */
static pipewire_audio_t *g_audio;
static uint32_t          g_quantum = 1024 * 8;   /* 1024 float stereo frames */
static unsigned          g_waits;

/* The frontend's logging, counted: the write path is to say nothing. */
void RARCH_LOG(const char *fmt, ...)  { (void)fmt; log_lines++; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; log_lines++; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; log_lines++; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }

/* The graph: a wait plays one quantum out of the ring. */
bool pipewire_loop_wait_ms(pipewire_core_t *loop, unsigned ms)
{
   uint32_t idx;
   int32_t  avail;
   (void)loop;
   (void)ms;
   g_waits++;
   avail = spa_ringbuffer_get_read_index(&g_audio->ring, &idx);
   if (avail > 0)
   {
      uint32_t n = (uint32_t)avail < g_quantum ? (uint32_t)avail : g_quantum;
      spa_ringbuffer_read_update(&g_audio->ring, idx + n);
   }
   return true;
}

static enum pw_stream_state g_state = PW_STREAM_STATE_STREAMING;
static unsigned             g_locks;
enum pw_stream_state pw_stream_get_state(struct pw_stream *stream, const char **error)
{
   (void)stream;
   if (error)
      *error = NULL;
   return g_state;
}
void pw_thread_loop_lock(struct pw_thread_loop *loop)   { (void)loop; g_locks++; }
void pw_thread_loop_unlock(struct pw_thread_loop *loop) { (void)loop; }
void pw_thread_loop_signal(struct pw_thread_loop *loop, bool wait) { (void)loop; (void)wait; }

/* The rest of the surface the driver refers to; the write path reaches
 * none of it. */
settings_t *config_get_ptr(void) { static settings_t s; return &s; }
uint32_t audio_driver_requested_layout(void) { return 0x3; }
void audio_driver_set_device_latency(size_t frames) { (void)frames; }
unsigned audio_layout_channels(uint32_t layout) { (void)layout; return 2; }
static audio_driver_state_t g_audio_st;
audio_driver_state_t *audio_state_get_ptr(void) { return &g_audio_st; }
static pipewire_core_t *g_core; /* what an init is given, if anything */
bool pipewire_core_init(pipewire_core_t **pw, const char *n, const struct pw_registry_events *e) { (void)n; (void)e; *pw = g_core; return g_core != NULL; }
void pipewire_core_deinit(pipewire_core_t *pw) { (void)pw; }
bool pipewire_core_wait_resync(pipewire_core_t *pw) { (void)pw; return true; }
static unsigned g_deactivated;
bool pipewire_stream_set_active(struct pw_thread_loop *l, struct pw_stream *s, bool a) { (void)l; (void)s; if (!a) g_deactivated++; return true; }
struct pw_properties *pw_properties_new(const char *key, ...) { (void)key; return NULL; }
int pw_properties_set(struct pw_properties *p, const char *k, const char *v) { (void)p; (void)k; (void)v; return 0; }
int pw_properties_setf(struct pw_properties *p, const char *k, const char *f, ...) { (void)p; (void)k; (void)f; return 0; }
void pw_stream_add_listener(struct pw_stream *s, struct spa_hook *l, const struct pw_stream_events *e, void *d) { (void)s; (void)l; (void)e; (void)d; }
int pw_stream_connect(struct pw_stream *s, enum spa_direction d, uint32_t t, enum pw_stream_flags f, const struct spa_pod **p, uint32_t n) { (void)s; (void)d; (void)t; (void)f; (void)p; (void)n; return -1; }
static struct pw_buffer *available_buffer;
static unsigned buffers_queued;
struct pw_buffer *pw_stream_dequeue_buffer(struct pw_stream *s)
{
   struct pw_buffer *b = available_buffer;
   (void)s;
   available_buffer = NULL;
   return b;
}
/* libpipewire's own destroy dereferences the stream: a NULL here is a
 * crash on a real system, so it is counted as one. */
static unsigned null_destroys = 0;
void pw_stream_destroy(struct pw_stream *s) { if (!s) null_destroys++; }
int pw_stream_get_time_n(struct pw_stream *s, struct pw_time *t, size_t z) { (void)s; (void)t; (void)z; return -1; }
struct pw_stream *pw_stream_new(struct pw_core *c, const char *n, struct pw_properties *p) { (void)c; (void)n; (void)p; return NULL; }
int pw_stream_queue_buffer(struct pw_stream *s, struct pw_buffer *b) { (void)s; available_buffer = b; buffers_queued++; return 0; }
const char *pw_stream_state_as_string(enum pw_stream_state st) { (void)st; return ""; }
void pw_init(int *argc, char **argv[]) { (void)argc; (void)argv; }
void pw_deinit(void) { }
struct pw_thread_loop *pw_thread_loop_new(const char *n, const struct spa_dict *p) { (void)n; (void)p; return NULL; }
void pw_thread_loop_destroy(struct pw_thread_loop *l) { (void)l; }
int pw_thread_loop_start(struct pw_thread_loop *l) { (void)l; return -1; }
void pw_thread_loop_wait(struct pw_thread_loop *l) { (void)l; }
void pw_thread_loop_stop(struct pw_thread_loop *l) { (void)l; }
struct pw_loop *pw_thread_loop_get_loop(struct pw_thread_loop *l) { (void)l; return NULL; }
int pw_thread_loop_get_time(struct pw_thread_loop *l, struct timespec *t, int64_t n) { (void)l; (void)t; (void)n; return 0; }
int pw_thread_loop_timed_wait_full(struct pw_thread_loop *l, const struct timespec *t) { (void)l; (void)t; return -1; }
struct pw_context *pw_context_new(struct pw_loop *l, struct pw_properties *p, size_t n) { (void)l; (void)p; (void)n; return NULL; }
void pw_context_destroy(struct pw_context *c) { (void)c; }
struct pw_core *pw_context_connect(struct pw_context *c, struct pw_properties *p, size_t n) { (void)c; (void)p; (void)n; return NULL; }
int pw_core_disconnect(struct pw_core *c) { (void)c; return 0; }
void pw_proxy_destroy(struct pw_proxy *p) { (void)p; }
int pw_stream_set_active(struct pw_stream *s, bool a) { (void)s; (void)a; return 0; }

#define FRAME     8u            /* float stereo */
#define HIGHWATER (768u * FRAME) /* 16 ms at 48 kHz */

static float samples[2 * 8192];

int main(void)
{
   pipewire_core_t core;
   ssize_t  w;
   uint32_t idx;
   int32_t  filled;

   memset(&core, 0, sizeof(core));
   g_audio = (pipewire_audio_t*)calloc(1, sizeof(*g_audio));
   if (!g_audio)
      return 1;
   g_audio->pw             = &core;
   g_audio->frame_size     = FRAME;
   g_audio->highwater_mark = HIGHWATER;
   spa_ringbuffer_init(&g_audio->ring);

   /* Non-blocking, a frame of 60 Hz audio - longer than the mark: what
    * fits goes in, said in bytes, and nothing is logged. */
   core.nonblock = true;
   w      = pwire_write(g_audio, samples, 800 * FRAME);
   filled = spa_ringbuffer_get_write_index(&g_audio->ring, &idx);
   CHECK(w == (ssize_t)HIGHWATER, "a write past the mark takes the mark", w, HIGHWATER);
   CHECK(filled == (int32_t)HIGHWATER, "the ring holds what the write took", filled, HIGHWATER);
   CHECK(log_lines == 0, "the write path logs nothing", log_lines, 0);

   /* Full: a non-blocking write takes nothing, and says so. */
   w = pwire_write(g_audio, samples, 64 * FRAME);
   CHECK(w == 0, "a full ring takes nothing", w, 0);

   /* Blocking, four times the mark: it goes in parts as the graph
    * plays quanta out, all of it. */
   core.nonblock = false;
   g_waits       = 0;
   w = pwire_write(g_audio, samples, 4 * HIGHWATER);
   CHECK(w == (ssize_t)(4 * HIGHWATER), "a blocking write past the mark takes it all",
         w, 4 * HIGHWATER);
   CHECK(g_waits > 0, "and waited on the graph for it", g_waits, 1);
   CHECK(log_lines == 0, "the write path logs nothing", log_lines, 0);

   /* Whole frames only. */
   core.nonblock = true;
   pipewire_loop_wait_ms(NULL, 0);
   w = pwire_write(g_audio, samples, 1027);
   CHECK(w % FRAME == 0, "a write takes whole frames", w, 1024);

   /* The capture callback with no buffer to take: counted, not logged
    * - it runs on the graph's thread. */
   {
      pipewire_microphone_t *mic = (pipewire_microphone_t*)calloc(1, sizeof(*mic));
      if (mic)
      {
         mic->pw   = &core;
         log_lines = 0;
         pwire_capture_process_cb(mic);
         CHECK(retro_atomic_load_acquire_size(&mic->xruns) == 1,
               "a capture cycle with no buffer is counted",
               retro_atomic_load_acquire_size(&mic->xruns), 1);
         CHECK(log_lines == 0, "the capture callback logs nothing", log_lines, 0);
         free(mic);
      }
   }

   /* A mic open that fails cleans up after itself: with no driver
    * context there is no mic to close, and with one the open fails
    * before a stream exists (pw_properties_new is NULL here), so the
    * close has no stream to destroy. */
   {
      unsigned new_rate = 0;
      CHECK(pwire_microphone_open_mic(NULL, NULL, 48000, 64, &new_rate) == NULL,
            "a mic open without a driver context fails", 0, 0);
      CHECK(pwire_microphone_open_mic(&core, NULL, 48000, 64, &new_rate) == NULL,
            "a mic open that cannot make its stream fails", 0, 0);
      CHECK(null_destroys == 0, "a failed mic open destroys no NULL stream",
            null_destroys, 0);
   }

   /* The daemon going away asks for the driver to be opened again; an
    * error on one object, or on a core nobody reopens, does not. */
   {
      unsigned new_rate = 0;
      pipewire_core_t lost;
      memset(&lost, 0, sizeof(lost));
      core_error_cb(&lost, PW_ID_CORE, 0, -EPIPE, "");
      CHECK(lost.error, "a lost daemon is an error", lost.error, 1);
      g_core = &lost;
      CHECK(pwire_init(NULL, 48000, 32, &new_rate) == NULL,
            "an init that cannot make its stream fails", 0, 0);
      core_error_cb(&lost, 5, 0, -ENOENT, "");
      CHECK(!retro_atomic_load_acquire_int(&g_audio_st.reinit_request),
            "an object's error asks for nothing", 1, 0);
      core_error_cb(&lost, PW_ID_CORE, 0, -EPIPE, "");
      CHECK(retro_atomic_load_acquire_int(&g_audio_st.reinit_request) == 1,
            "a lost daemon asks for a reopen", 0, 1);
      g_core = NULL;
   }

   /* Ten seconds nobody read, then a core that reads a frame at a time:
    * what it gets is recent, in order from there, and a read within the
    * mark loses nothing. */
   {
      static int16_t in[480], out[800];
      pipewire_microphone_t *mic = (pipewire_microphone_t*)calloc(1, sizeof(*mic));
      if (mic)
      {
         unsigned k, n, at = 0;
         uint32_t widx;
         mic->pw             = &core;
         mic->stream         = (struct pw_stream*)(uintptr_t)1;
         mic->frame_size     = 2;
         mic->highwater_mark = 16800 * 2;        /* 350 ms at 48 kHz */
         for (k = 0; k < 1000; k++)
         {
            for (n = 0; n < 480; n++, at++)
               in[n] = (int16_t)(at / 480);
            spa_ringbuffer_get_write_index(&mic->ring, &widx);
            spa_ringbuffer_write_data(&mic->ring, mic->buffer, RINGBUFFER_SIZE,
                  widx & RINGBUFFER_MASK, in, sizeof(in));
            spa_ringbuffer_write_update(&mic->ring, widx + sizeof(in));
         }
         CHECK(pwire_microphone_wait_readable(&core, mic, 4096) == 16800,
               "a backlog goes down to half the mark",
               pwire_microphone_wait_readable(&core, mic, 4096), 16800);
         CHECK(pwire_microphone_read(&core, mic, out, sizeof(out)) == (int)sizeof(out),
               "the read is filled", 0, 0);
         CHECK(out[0] == 982, "and starts 175 ms back", out[0], 982);
         k = (unsigned)out[799];
         pwire_microphone_read(&core, mic, out, sizeof(out));
         CHECK((unsigned)out[0] - k <= 1, "the next goes on from it", out[0], k);
         CHECK(pwire_microphone_wait_readable(&core, mic, 2) == 16800 - 2 * sizeof(out),
               "with nothing more dropped",
               pwire_microphone_wait_readable(&core, mic, 2), 16800 - 2 * sizeof(out));
         free(mic);
      }
   }

   /* The playback callback with no buffer to take: counted too. */
   log_lines = 0;
   pwire_playback_process_cb(g_audio);
   CHECK(retro_atomic_load_acquire_size(&g_audio->xruns) == 1,
         "a playback cycle with no buffer is counted",
         retro_atomic_load_acquire_size(&g_audio->xruns), 1);
   CHECK(log_lines == 0, "the playback callback logs nothing", log_lines, 0);

   /* A buffer without mapped samples must remain available next cycle. */
   {
      struct spa_chunk chunk = {0};
      struct spa_data plane = {0};
      struct spa_buffer spa = {0};
      struct pw_buffer buffer = {0};
      plane.chunk = &chunk;
      spa.n_datas = 1;
      spa.datas = &plane;
      buffer.buffer = &spa;
      available_buffer = &buffer;
      chunk.size = 128;
      pwire_capture_process_cb(g_audio);
      CHECK(available_buffer == &buffer && buffers_queued == 1,
            "capture recycles an unmapped buffer", buffers_queued, 1);
      pwire_playback_process_cb(g_audio);
      CHECK(available_buffer == &buffer && buffers_queued == 2 && !chunk.size,
            "playback recycles an unmapped buffer empty", buffers_queued, 2);
      available_buffer = NULL;
   }

   /* Capture lends the ring's own bytes, whole and in one piece or not
    * at all. A stop while a loan or a read is out moves nothing under
    * it: the reader drops what is stale when it next looks. */
   {
      pipewire_microphone_t *mic = (pipewire_microphone_t*)calloc(1, sizeof(*mic));
      if (mic)
      {
         static uint8_t in[512], out[512];
         const uint8_t *lent;
         uint32_t widx, ridx, i;
         mic->pw             = &core;
         mic->stream         = (struct pw_stream*)(uintptr_t)1;
         mic->frame_size     = 4;
         mic->highwater_mark = 65536;
         for (i = 0; i < sizeof(in); i++)
            in[i] = (uint8_t)(i * 7);
         core.nonblock = true;
#define MIC_PUT(n) do { \
         spa_ringbuffer_get_write_index(&mic->ring, &widx); \
         spa_ringbuffer_write_data(&mic->ring, mic->buffer, RINGBUFFER_SIZE, \
               widx & RINGBUFFER_MASK, in, (n)); \
         spa_ringbuffer_write_update(&mic->ring, widx + (n)); } while (0)
         MIC_PUT(512);
         lent = (const uint8_t*)pwire_microphone_borrow(mic, 256);
         CHECK(lent == mic->buffer && !memcmp(lent, in, 256),
               "capture lends its ring", 0, 0);
         CHECK(!pwire_microphone_borrow(mic, 516), "not more than it has", 0, 0);
         CHECK(!pwire_microphone_borrow(mic, 254), "nor part of a sample", 0, 0);
         g_state = PW_STREAM_STATE_PAUSED;
         CHECK(!pwire_microphone_borrow(mic, 256), "nor while paused", 0, 0);
         g_state = PW_STREAM_STATE_STREAMING;
         /* started, a stream the graph pauses is still ours */
         CHECK(!pwire_microphone_mic_alive(&core, mic), "not alive before a start", 0, 0);
         pwire_microphone_start_mic(&core, mic);
         g_state = PW_STREAM_STATE_PAUSED;
         CHECK(pwire_microphone_mic_alive(&core, mic), "alive while relinked", 0, 1);
         g_state = PW_STREAM_STATE_ERROR;
         CHECK(!pwire_microphone_mic_alive(&core, mic), "not after an error", 1, 0);
         g_state = PW_STREAM_STATE_PAUSED;
         g_deactivated = 0;
         pwire_microphone_stop_mic(&core, mic);
         CHECK(g_deactivated == 1 && !pwire_microphone_mic_alive(&core, mic),
               "a stop reaches a stream the graph has paused", g_deactivated, 1);
         g_state = PW_STREAM_STATE_STREAMING;
         pwire_microphone_wait_readable(&core, mic, 1);
         mic->ring.readindex = 0;
         pwire_microphone_release(mic, 256);
         CHECK(pwire_microphone_borrow(mic, 256) == mic->buffer + 256,
               "the next loan follows the last", 0, 0);

         /* stopped with that loan out, and started again */
         pwire_microphone_stop_mic(&core, mic);
         pwire_microphone_release(mic, 256);
         CHECK(spa_ringbuffer_get_read_index(&mic->ring, &ridx) == 0,
               "a loan returned after a stop leaves the ring whole",
               spa_ringbuffer_get_read_index(&mic->ring, &ridx), 0);
         MIC_PUT(128);
         memset(out, 0, sizeof(out));
         CHECK(pwire_microphone_read(&core, mic, out, 128) == 128
               && !memcmp(out, in, 128), "new capture is read whole", 0, 0);

         /* stopped with stale samples queued */
         MIC_PUT(300);
         pwire_microphone_stop_mic(&core, mic);
         MIC_PUT(64);
         CHECK(pwire_microphone_wait_readable(&core, mic, 64) == 64,
               "only what followed the stop is left",
               pwire_microphone_wait_readable(&core, mic, 64), 64);
         CHECK(pwire_microphone_read(&core, mic, out, 64) == 64
               && !memcmp(out, in, 64), "and reads back", 0, 0);

         /* two samples short of the wrap */
         mic->ring.readindex = mic->ring.writeindex = RINGBUFFER_SIZE - 8;
         MIC_PUT(64);
         CHECK(!pwire_microphone_borrow(mic, 64), "no loan across the wrap", 0, 0);
         CHECK(pwire_microphone_read(&core, mic, out, 64) == 64
               && !memcmp(out, in, 64), "which read() crosses", 0, 0);
#undef MIC_PUT
         free(mic);
      }
      else
         CHECK(0, "the capture loan's mic", 0, 0);
   }

   /* The lend pair: the ring's span to its wrap, published as a write
    * would put it, with no loop lock; refused while not streaming, and
    * on a full ring; abandoned, nothing. */
   {
      static uint8_t back[HIGHWATER];
      uint8_t *region = NULL;
      size_t   got, i;
      uint32_t ridx;
      g_audio->stream = (struct pw_stream*)(uintptr_t)1;
      spa_ringbuffer_init(&g_audio->ring);
      /* Two frames short of the ring's wrap, so the span stops there. */
      g_audio->ring.readindex  = RINGBUFFER_SIZE - 2 * FRAME;
      g_audio->ring.writeindex = RINGBUFFER_SIZE - 2 * FRAME;
      g_locks = 0;
      got = pwire_write_begin(g_audio, 64 * FRAME, (void**)&region);
      CHECK(region && got == 2 * FRAME, "a lend stops at the ring's wrap", got, 2 * FRAME);
      if (region)
         memset(region, 0x5a, got);
      CHECK(pwire_write_end(g_audio, got) == (ssize_t)got, "and publishes it", got, got);
      got = pwire_write_begin(g_audio, 64 * FRAME, (void**)&region);
      CHECK(region && got == 64 * FRAME, "the next starts at the ring's head", got, 64 * FRAME);
      for (i = 0; region && i < got; i++)
         region[i] = (uint8_t)i;
      pwire_write_end(g_audio, got);
      CHECK(g_locks == 0, "the lend takes no loop lock", g_locks, 0);
      filled = spa_ringbuffer_get_read_index(&g_audio->ring, &ridx);
      CHECK(filled == (int32_t)(66 * FRAME), "both spans are in the ring", filled, 66 * FRAME);
      spa_ringbuffer_read_data(&g_audio->ring, g_audio->buffer, RINGBUFFER_SIZE,
            ridx & RINGBUFFER_MASK, back, 66 * FRAME);
      CHECK(back[0] == 0x5a && back[2 * FRAME - 1] == 0x5a, "the first reads back", back[0], 0x5a);
      for (i = 0; i < 64 * FRAME; i++)
         if (back[2 * FRAME + i] != (uint8_t)i)
            break;
      CHECK(i == 64 * FRAME, "the second reads back across the wrap", i, 64 * FRAME);
      spa_ringbuffer_read_update(&g_audio->ring, ridx + 66 * FRAME);

      got = pwire_write_begin(g_audio, 16 * FRAME, (void**)&region);
      pwire_write_end(g_audio, 0);
      filled = spa_ringbuffer_get_write_index(&g_audio->ring, &idx);
      CHECK(got && filled == 0, "an abandoned lend publishes nothing", filled, 0);

      core.nonblock = true;
      pwire_write(g_audio, samples, HIGHWATER);
      CHECK(!pwire_write_begin(g_audio, FRAME, (void**)&region) && !region,
            "a ring at the mark lends nothing", 0, 0);
      pipewire_loop_wait_ms(NULL, 0);
      g_state = PW_STREAM_STATE_PAUSED;
      CHECK(!pwire_write_begin(g_audio, FRAME, (void**)&region) && !region,
            "a paused stream lends nothing", 0, 0);
      g_state = PW_STREAM_STATE_STREAMING;
      g_audio->stream = NULL;
   }

   free(g_audio);

   if (failures)
   {
      printf("[fail] pipewire_write_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] pipewire_write_test\n");
   return 0;
}
