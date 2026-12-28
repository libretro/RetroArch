/* The discrete multi-channel path: a core's 5.1 through the batch
 * entry to a 5.1 device without the fold and the upmix in between.
 *
 * A scripted 6-channel device captures every write. The core sends a
 * frame set with a different tone on every channel, through
 * audio_driver_sample_batch_multi_float and _int16, at a resampling
 * ratio off unity so the extras go through their own resampler
 * instances. Each device channel must carry its core channel's tone
 * and none of the others' - which the fold-and-upmix cannot do, its
 * rears being the fronts at -3 dB. Then the same to a stereo device:
 * the fold, both channels carrying every tone at the BS.775 gains.
 *
 * Includes audio/audio_driver.c so the shipping flush runs. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <pthread.h>

#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <formats/rac3.h>
#include <formats/iec61937.h>
#include "fake_wasapi.h"

#include <memalign.h>
static bool transport_fail_output, transport_fail_stage, transport_track;
static unsigned transport_allocations, transport_frees;
static bool canonical_fail, canonical_track;
static unsigned canonical_reallocations;
static void *canonical_test_realloc(void *ptr, size_t bytes)
{
   if (canonical_track) canonical_reallocations++;
   if (canonical_fail) return NULL;
   return realloc(ptr, bytes);
}
static void *transport_test_alloc(size_t alignment, size_t size)
{
   void *p;
   if (transport_fail_output) return NULL;
   p = memalign_alloc(alignment, size);
   if (p && transport_track) transport_allocations++;
   return p;
}
static void transport_test_free(void *p)
{
   if (p && transport_track) transport_frees++;
   memalign_free(p);
}
/* Stage creation, hooked: the driver's call goes through a function-like
 * macro to the wrapper below, which reaches the real, static stage by its
 * parenthesised name. */
#include <retro_spsc.h>
#include "../../../audio/audio_pipeline_layout.h"
static struct audio_pipeline_stretch *transport_test_new(unsigned rate,
      unsigned channels, bool floating, uint32_t search,
      retro_spsc_t *ring, audio_pipeline_layout_t *metadata,
      void *output, size_t frames);
#define memalign_alloc transport_test_alloc
#define memalign_free transport_test_free
#define audio_pipeline_stretch_new(...) transport_test_new(__VA_ARGS__)
#define realloc canonical_test_realloc
/* The consumer's bound on an idle wait, a second in the frontend, is
 * what the scheduler cases run into when they call a pass with nothing
 * queued: eight of them, eight seconds of nothing. 20 ms is still far
 * past what any case here waits for. */
#define AUDIO_PIPE_WAIT_MAX_US       20000
/* The resamplers the driver makes come from a table cache (below): a
 * sibling of one parent per configuration, so the hundreds of audio
 * re-inits here build each set of sinc tables once rather than every
 * time. The header's prototypes take the new names along. */
#define retro_resampler_realloc_hq   test_resampler_realloc_hq
#define retro_resampler_int16_new    test_resampler_int16_new
/* The driver's clock: real time unless a case steps it itself. */
#include <features/features_cpu.h>
static bool fake_clock;
static retro_time_t fake_now;
static retro_time_t harness_time_usec(void)
{
   return fake_clock ? fake_now : cpu_features_get_time_usec();
}
#include <rthreads/retro_eventcount.h>
static retro_eventcount_t *tracked_retry_event;
static unsigned retry_parks;
static bool test_commit_wait(retro_eventcount_t *ec, int key, int64_t timeout_us)
{
   if (ec == tracked_retry_event)
      retry_parks++;
   return retro_eventcount_commit_wait_timeout(ec, key, timeout_us);
}
#define retro_eventcount_commit_wait_timeout test_commit_wait
#define cpu_features_get_time_usec   harness_time_usec
#include "../../../audio/audio_driver.c"
#undef retro_eventcount_commit_wait_timeout
#undef cpu_features_get_time_usec
static struct audio_pipeline_stretch *transport_test_new(unsigned rate,
      unsigned channels, bool floating, uint32_t search,
      retro_spsc_t *ring, audio_pipeline_layout_t *metadata,
      void *output, size_t frames)
{
   if (transport_fail_stage) return NULL;
   return (audio_pipeline_stretch_new)(rate, channels, floating, search,
         ring, metadata, output, frames);
}
#undef retro_resampler_realloc_hq
#undef retro_resampler_int16_new
#undef realloc
/* the real ones, which the renamed header no longer declares */
bool retro_resampler_realloc_hq(void **re, const retro_resampler_t **backend,
      const char *ident, enum resampler_quality quality, double bw_ratio,
      bool hq_oversampling);
bool retro_resampler_int16_new(retro_resampler_int16_t *out,
      const char *short_ident, enum resampler_quality quality,
      double bw_ratio, bool hq_oversampling);

/* ---- the resampler table cache ----
 * A parent per (backend, quality, bandwidth ratio, HQ) kept for the
 * run; what the driver gets is a sibling of it: its own fresh stream
 * over the parent's tables, freed like any other. A backend without
 * siblings is made the usual way. */
typedef struct
{
   char                     ident[32];
   enum resampler_quality   quality;
   double                   bw_ratio;
   bool                     hq;
   void                    *re;
   const retro_resampler_t *backend;
   retro_resampler_int16_t  re16;
   bool                     has16;
} table_parent_t;
static table_parent_t table_parents[64];
static unsigned       table_parents_n;

static table_parent_t *table_parent(const char *ident,
      enum resampler_quality quality, double bw_ratio, bool hq)
{
   unsigned i;
   table_parent_t *p;
   if (!ident)
      ident = "";
   for (i = 0; i < table_parents_n; i++)
   {
      p = &table_parents[i];
      if (     !strcmp(p->ident, ident) && p->quality == quality
            && p->bw_ratio == bw_ratio && p->hq == hq)
         return p;
   }
   if (table_parents_n == sizeof(table_parents) / sizeof(table_parents[0]))
      return NULL;
   p = &table_parents[table_parents_n++];
   memset(p, 0, sizeof(*p));
   strncpy(p->ident, ident, sizeof(p->ident) - 1);
   p->quality  = quality;
   p->bw_ratio = bw_ratio;
   p->hq       = hq;
   return p;
}

bool test_resampler_realloc_hq(void **re, const retro_resampler_t **backend,
      const char *ident, enum resampler_quality quality, double bw_ratio,
      bool hq_oversampling)
{
   table_parent_t *p = table_parent(ident, quality, bw_ratio, hq_oversampling);
   if (*re && *backend)
      (*backend)->free(*re);
   *re = NULL;
   if (p && !p->re
         && !retro_resampler_realloc_hq(&p->re, &p->backend, ident, quality,
               bw_ratio, hq_oversampling))
      p->re = NULL;
   if (p && p->re && p->backend->sibling)
   {
      *backend = p->backend;
      *re      = p->backend->sibling(p->re);
      if (*re)
         return true;
   }
   return retro_resampler_realloc_hq(re, backend, ident, quality, bw_ratio,
         hq_oversampling);
}

bool test_resampler_int16_new(retro_resampler_int16_t *out,
      const char *short_ident, enum resampler_quality quality,
      double bw_ratio, bool hq_oversampling)
{
   table_parent_t *p = table_parent(short_ident, quality, bw_ratio, hq_oversampling);
   if (p && !p->has16)
      p->has16 = retro_resampler_int16_new(&p->re16, short_ident, quality,
            bw_ratio, hq_oversampling);
   if (p && p->has16 && p->re16.sibling)
   {
      *out      = p->re16;
      out->data = p->re16.sibling(p->re16.data);
      if (out->data)
         return true;
   }
   return retro_resampler_int16_new(out, short_ident, quality, bw_ratio,
         hq_oversampling);
}

static void table_parents_free(void)
{
   unsigned i;
   for (i = 0; i < table_parents_n; i++)
   {
      table_parent_t *p = &table_parents[i];
      if (p->re)
         p->backend->free(p->re);
      if (p->has16)
         p->re16.free(p->re16.data);
   }
   table_parents_n = 0;
}
#define realloc canonical_test_realloc

/* Pause and resume as the runloop would: the flags drive the publish,
 * so the snapshot keeps carrying the setting bits the fixture set. */
static void snap_pause(bool paused)
{
   runloop_state_get_ptr()->flags = paused ? RUNLOOP_FLAG_PAUSED : 0;
   audio_driver_publish_runloop();
}
#undef realloc
#undef memalign_alloc
#undef memalign_free
#undef audio_pipeline_stretch_new

extern audio_driver_t audio_wasapi;

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* --- the device: N channels, captures what it is given ---------------- */
static unsigned dev_channels = 6;
static uint32_t dev_layout   = AUDIO_LAYOUT_5POINT1;
static bool     dev_float    = true;
static float   *cap          = NULL;
static size_t   cap_frames   = 0, cap_cap = 0;
/* The consumer thread appends to the capture and the test resets it
 * between phases; both go under this. */
static pthread_mutex_t cap_lock = PTHREAD_MUTEX_INITIALIZER;

static void  *dev_init(const char *d, unsigned r, unsigned l, unsigned *n)
{ static int h; (void)d; (void)r; (void)l; if (n) *n = 48000; return &h; }
static ssize_t dev_write(void *d, const void *buf, size_t size)
{
   size_t frames = size / (dev_channels * (dev_float ? sizeof(float) : sizeof(int16_t))), f, c;
   (void)d;
   pthread_mutex_lock(&cap_lock);
   if (cap_frames + frames > cap_cap)
   {
      cap_cap = (cap_frames + frames) * 2 + 4096;
      cap     = (float*)realloc(cap, cap_cap * dev_channels * sizeof(float));
   }
   for (f = 0; f < frames; f++)
      for (c = 0; c < dev_channels; c++)
         cap[(cap_frames + f) * dev_channels + c] = dev_float
               ? ((const float*)buf)[f * dev_channels + c]
               : ((const int16_t*)buf)[f * dev_channels + c] / 32768.0f;
   cap_frames += frames;
   pthread_mutex_unlock(&cap_lock);
   return (ssize_t)size;
}
static bool     dev_stop(void *d) { (void)d; return true; }
static bool     dev_stop_fail(void *d) { (void)d; return false; }
static bool     dev_start(void *d, bool s) { (void)d; (void)s; return true; }
static bool     dev_alive(void *d) { (void)d; return true; }
static void     dev_nonblock(void *d, bool s) { (void)d; (void)s; }
static void     dev_free(void *d) { (void)d; }
static bool     dev_use_float(void *d) { (void)d; return dev_float; }
static size_t   dev_write_avail(void *d) { (void)d; return 1 << 20; }
static size_t   dev_buffer_size(void *d) { (void)d; return 1 << 20; }
static uint32_t dev_layout_hook(void *d) { (void)d; return dev_layout; }
static audio_driver_t scripted = {
   dev_init, dev_write, dev_stop, dev_start, dev_alive, dev_nonblock,
   dev_free, dev_use_float, "scripted", NULL, NULL, dev_write_avail,
   dev_buffer_size, NULL, NULL, NULL, NULL, dev_layout_hook
};

/* Buffers the harness owns.
 *
 * In the frontend these are slices of arena_int16, arena_float and
 * pipe_arena: audio_driver_deinit_internal() frees the arenas as units
 * and then only NULLs the named pointers, because none of them is a
 * separate allocation there. A stand-up below hands the state plain
 * malloc()s instead, so teardown clears the pointers with nothing
 * released - and since each stand-up deinits and memsets before it
 * installs its own, the previous case's blocks are unreachable by
 * then. That leaked a set per case: 466 MB over a full run, enough
 * that the test cannot be run under LeakSanitizer.
 *
 * The fold staging and the recorder remap staging are arena regions
 * too, carved at init to their fixed sizes - the batch callback no
 * longer grows them - so the stand-up carves them as init does.  The
 * buffer the frontend really does free - upmix_buf, whose block
 * upmix_i16 points into - is not here, and must not be: deinit frees
 * it and this would double it. */
static void *owned[7];

/* The staging sizes init uses, from audio_driver.c */
#define HARNESS_FOLD_FRAMES   (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1)
#define HARNESS_REMAP_INT16S  AUDIO_RECORD_REMAP_INT16S

/* The two staging regions every stand-up gets, as init carves them:
 * the fold's fronts, and the recorder's remap at the widest layout
 * with a conversion half beside it. */
static void owned_staging(audio_driver_state_t *st)
{
   st->multi_fold          = malloc(HARNESS_FOLD_FRAMES * 2 * sizeof(float));
   st->multi_fold_frames   = HARNESS_FOLD_FRAMES;
   st->record_remap        = (int16_t*)malloc(HARNESS_REMAP_INT16S * sizeof(int16_t));
   st->record_remap_frames = HARNESS_REMAP_INT16S;
   owned[5]                = st->multi_fold;
   owned[6]                = st->record_remap;
}


static void owned_free(void)
{
   size_t i;
   for (i = 0; i < sizeof(owned) / sizeof(owned[0]); i++)
   {
      free(owned[i]);
      owned[i] = NULL;
   }
}

/* the frontend's stand-up, as audio_driver_init does it, for the
 * non-threaded pipeline with a wide device */
static bool up(bool core_float, uint32_t layout, bool float_dev)
{
   audio_driver_state_t *st = &audio_driver_st;
   owned_free();
   audio_driver_deinit_internal(true);
   memset(st, 0, sizeof(*st));
   dev_layout   = layout;
   dev_channels = audio_layout_channels(layout);
   dev_float    = float_dev;
   cap_frames   = 0;
   st->current_audio          = &scripted;
   st->context_audio_data     = scripted.init(NULL, 48000, 64, NULL);
   st->input                  = 44100.0;                  /* off unity: the extras resample */
   st->src_ratio_orig         = 48000.0 / 44100.0;
   st->src_ratio_curr         = st->src_ratio_orig;
   st->cached_rate_adjust     = 1.0;
   st->volume_gain            = 1.0f;
   st->buffer_size            = scripted.buffer_size(st->context_audio_data);
   st->output_samples_buf_length   = 1 << 18;
   st->output_samples_int16_length = 1 << 17;
   st->output_samples_buf     = (float*)malloc(st->output_samples_buf_length);
   st->output_samples_int16   = (int16_t*)malloc(st->output_samples_int16_length);
   st->input_data             = (float*)malloc(1 << 18);
   st->input_data_int16       = (int16_t*)malloc(1 << 17);
   owned[0]                   = st->output_samples_buf;
   owned[1]                   = st->output_samples_int16;
   owned[2]                   = st->input_data;
   owned[3]                   = st->input_data_int16;
   owned_staging(st);
   st->core_float             = core_float;
   st->sink_bias              = 1.0;
   strcpy(st->resampler_ident, "sinc");
   st->resampler_quality      = RESAMPLER_QUALITY_NORMAL;
   if (!test_resampler_realloc_hq(&st->resampler_data, &st->resampler,
            st->resampler_ident, st->resampler_quality, st->src_ratio_orig,
            false))
      return false;
   config_get_ptr()->uints.audio_output_sample_rate = 48000;
   st->out_rate               = 48000;
   config_get_ptr()->bools.audio_fastpath_s16 = false;
   snap_pause(false);
   if (float_dev)
      AUDIO_FLAGS_SET(st, AUDIO_FLAG_USE_FLOAT);
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_ACTIVE | AUDIO_FLAG_STARTED | AUDIO_FLAG_NONBLOCK);
   /* the layout as audio_driver_init picks it up */
   st->out_layout   = AUDIO_LAYOUT_STEREO;
   st->out_channels = 2;
   st->core_layout  = AUDIO_LAYOUT_STEREO;
   if (dev_channels > 2)
   {
      size_t frames = st->output_samples_buf_length / (2 * sizeof(float));
      if (!audio_driver_alloc_upmix(st, frames, dev_channels))
         return false;
      CHECK((st->upmix_i16 == NULL) == float_dev, "unexpected PCM scratch allocation");
      audio_upmix_init(&st->upmix, layout, 48000);
      st->out_layout   = layout;
      st->out_channels = dev_channels;
      st->upmix_frames = frames;
   }
   return true;
}

/* energy of a tone in a channel: the sample energy at frequency hz */
static double tone_energy(const float *x, size_t n, unsigned stride, unsigned ch, double hz)
{
   double re = 0, im = 0; size_t i;
   for (i = 0; i < n; i++)
   {
      /* Hann-windowed, so a strong tone does not leak into the bins
       * of the others over a span that is not whole cycles of it */
      double w = 0.5 - 0.5 * cos(2 * M_PI * i / (double)n);
      double v = x[i * stride + ch] * w * 2.0;
      re += v * cos(2 * M_PI * hz * i / 48000.0);
      im += v * sin(2 * M_PI * hz * i / 48000.0);
   }
   return (re * re + im * im) / ((double)n * n / 4.0);
}

static const double tone_hz[6] = { 220, 330, 440, 60, 550, 660 };   /* FL FR FC LFE BL BR */

/* --- the threaded pipeline: a consumer thread over the ring --------- */
/* The contract returns the bytes the device can take, not a flag. */
static size_t dev_wait_writable(void *d, size_t len) { (void)d; return len; }
static audio_driver_t scripted_threaded;
static retro_atomic_int_t consumer_run = RETRO_ATOMIC_INT_INITIALIZER(1);
static void consumer(void *arg)
{
   (void)arg;
   while (retro_atomic_load_acquire_int(&consumer_run))
      audio_driver_pipeline_consume(&audio_driver_st);
}
static bool pipe_up_layout(bool core_float, bool float_dev, uint32_t layout)
{
   audio_driver_state_t *st = &audio_driver_st;
   if (!up(core_float, layout, float_dev))
      return false;
   scripted_threaded = scripted;
   scripted_threaded.wait_writable = dev_wait_writable;
   st->current_audio     = &scripted_threaded;
   st->pipe_scratch      = (uint8_t*)malloc(65536);
   owned[4]              = st->pipe_scratch;
   st->pipe_pass_frames  = 800;
   st->pipe_float        = float_dev;
   /* a multi-channel core and a 5.1 device: the canonical wide
    * frame, as audio_driver_init sets the ring up for them */
   st->core_multi        = true;
   st->pipe_channels     = AUDIO_PIPE_CANON_CHANNELS;
   st->pipe_frame_bytes  = AUDIO_PIPE_CANON_CHANNELS * (float_dev ? sizeof(float) : sizeof(int16_t));
   st->pipe_layout = AUDIO_LAYOUT_STEREO;
   audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
   retro_atomic_store_release_int(&st->pipe_ctrl_avail, -1);
   if (!retro_spsc_init(&st->pipe_ring, 1 << 22))
      return false;
   retro_eventcount_init(&st->pipe_space);
   retro_eventcount_init(&st->pipe_data);
   st->state_lock     = slock_new();
   st->pipe_park_ready = true;
   st->pipe_threaded  = true;
   st->pipe_priming   = false;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_PIPELINE_THREADED);
   return st->state_lock != NULL;
}

static bool pipe_up(bool core_float, bool float_dev)
{
   return pipe_up_layout(core_float, float_dev, AUDIO_LAYOUT_5POINT1);
}

static void discrete_case(bool core_float, bool float_dev)
{
   size_t frames = 4410 * 2, f; unsigned c, d;
   float   *inf = (float*)malloc(frames * 6 * sizeof(float));
   int16_t *ini = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
   size_t   took;
   printf("   5.1 core (%s) to a 5.1 device (%s): each channel its own\n",
         core_float ? "float" : "int16", float_dev ? "float" : "int16");
   CHECK(up(core_float, AUDIO_LAYOUT_5POINT1, float_dev), "stand-up");
   for (f = 0; f < frames; f++)
      for (c = 0; c < 6; c++)
      {
         inf[f * 6 + c] = 0.3f * (float)sin(2 * M_PI * tone_hz[c] * f / 44100.0);
         ini[f * 6 + c] = (int16_t)(inf[f * 6 + c] * 32767.0f);
      }
   /* in batches, as a core would */
   for (f = 0; f < frames; f += 735)
   {
      size_t n = frames - f < 735 ? frames - f : 735;
      took = core_float
            ? audio_driver_sample_batch_multi_float(inf + f * 6, n, 6, AUDIO_LAYOUT_5POINT1)
            : audio_driver_sample_batch_multi_int16(ini + f * 6, n, 6, AUDIO_LAYOUT_5POINT1);
      CHECK(took == n, "batch of %u took %u", (unsigned)n, (unsigned)took);
   }
   CHECK(cap_frames > frames * 48000 / 44100 * 9 / 10, "the device got %u frames of %u expected", (unsigned)cap_frames, (unsigned)(frames * 48000 / 44100));
   /* every device channel: its own tone present, the others' absent */
   for (d = 0; d < 6 && cap_frames; d++)
   {
      double own = tone_energy(cap, cap_frames, 6, d, tone_hz[d]), worst_other = 0; unsigned o;
      for (o = 0; o < 6; o++)
      {
         double e;
         if (o == d) continue;
         e = tone_energy(cap, cap_frames, 6, d, tone_hz[o]);
         if (e > worst_other) worst_other = e;
      }
      printf("      device ch%u: own tone %.3f, loudest other %.5f\n", d, own, worst_other);
      CHECK(own > 0.05, "device channel %u lost its tone (%.4f)", d, own);
      CHECK(worst_other < own / 100.0, "device channel %u carries another channel's tone (%.4f of %.4f)", d, worst_other, own);
   }
   free(inf); free(ini);
}

static void threaded_case(bool core_float, bool float_dev)
{
   size_t frames = 4410 * 4, f; unsigned c, d;
   float   *inf = (float*)malloc(frames * 6 * sizeof(float));
   int16_t *ini = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
   sthread_t *th;
   size_t skip;
   printf("   5.1 core (%s) to a 5.1 device (%s) over the threaded ring\n",
         core_float ? "float" : "int16", float_dev ? "float" : "int16");
   CHECK(pipe_up(core_float, float_dev), "stand-up");
   for (f = 0; f < frames; f++)
      for (c = 0; c < 6; c++)
      {
         inf[f * 6 + c] = 0.3f * (float)sin(2 * M_PI * tone_hz[c] * f / 44100.0);
         ini[f * 6 + c] = (int16_t)(inf[f * 6 + c] * 32767.0f);
      }
   retro_atomic_store_release_int(&consumer_run, 1);
   th = sthread_create(consumer, NULL);
   /* batches as a core delivers them, the consumer draining beside.
    * The ring's layout is published per batch and read once a pass,
    * so the pass that straddles the first 5.1 batch takes its extra
    * slots from the stereo side and the upmix fills them - one pass,
    * documented, and not what this case is about. The capture is
    * dropped once the first batches are through, so what is judged
    * is the steady state whatever the consumer's phase. */
   for (f = 0; f < frames; f += 735)
   {
      size_t n = frames - f < 735 ? frames - f : 735;
      if (core_float)
         audio_driver_sample_batch_multi_float(inf + f * 6, n, 6, AUDIO_LAYOUT_5POINT1);
      else
         audio_driver_sample_batch_multi_int16(ini + f * 6, n, 6, AUDIO_LAYOUT_5POINT1);
      usleep(1000);
      if (f == 735 * 4)
      {
         usleep(20000);
         pthread_mutex_lock(&cap_lock);
         cap_frames = 0;
         pthread_mutex_unlock(&cap_lock);
      }
   }
   usleep(200000);
   retro_atomic_store_release_int(&consumer_run, 0);
   audio_driver_pipeline_signal(&audio_driver_st);
   sthread_join(th);
   skip = 0;
   for (d = 0; d < 6 && cap_frames > skip; d++)
   {
      double own = tone_energy(cap + skip * 6, cap_frames - skip, 6, d, tone_hz[d]), worst_other = 0; unsigned o;
      for (o = 0; o < 6; o++)
      {
         double e;
         if (o == d) continue;
         e = tone_energy(cap + skip * 6, cap_frames - skip, 6, d, tone_hz[o]);
         if (e > worst_other) worst_other = e;
      }
      printf("      device ch%u: own tone %.3f, loudest other %.5f\n", d, own, worst_other);
      CHECK(own > 0.05, "device channel %u lost its tone (%.4f)", d, own);
      CHECK(worst_other < own / 100.0, "device channel %u carries another channel's tone (%.4f of %.4f)", d, worst_other, own);
   }
   free(inf); free(ini);
}

/* A stereo batch through the classic entry on the wide ring: widened
 * into the canonical frame with the rest zero, the consumer takes the
 * fronts alone and the upmix fills the rest - the rears carry the
 * fronts at -3 dB, as for a stereo core. */
static void stereo_on_wide_ring_case(void)
{
   size_t frames = 4410 * 4, f;
   float *inf = (float*)malloc(frames * 2 * sizeof(float));
   sthread_t *th;
   size_t skip;
   double fl, bl;
   printf("   stereo through the classic entry on the wide ring: the upmix fills the rears\n");
   CHECK(pipe_up(true, true), "stand-up");
   for (f = 0; f < frames; f++)
   {
      inf[2 * f]     = 0.3f * (float)sin(2 * M_PI * tone_hz[0] * f / 44100.0);
      inf[2 * f + 1] = 0.3f * (float)sin(2 * M_PI * tone_hz[1] * f / 44100.0);
   }
   retro_atomic_store_release_int(&consumer_run, 1);
   th = sthread_create(consumer, NULL);
   for (f = 0; f < frames; f += 735)
   {
      size_t n = frames - f < 735 ? frames - f : 735;
      audio_driver_sample_batch_float(inf + f * 2, n);
      usleep(1000);
   }
   usleep(200000);
   retro_atomic_store_release_int(&consumer_run, 0);
   audio_driver_pipeline_signal(&audio_driver_st);
   sthread_join(th);
   skip = cap_frames / 2;
   fl = tone_energy(cap + skip * 6, cap_frames - skip, 6, 0, tone_hz[0]);
   bl = tone_energy(cap + skip * 6, cap_frames - skip, 6, 4, tone_hz[0]);
   printf("      FL %.3f in the front left, %.3f in the back left (-3 dB is %.3f)\n", fl, bl, fl / 2);
   CHECK(fl > 0.05, "the front lost its tone");
   CHECK(fabs(bl / fl - 0.5) < 0.1, "the back left is not the upmix's -3 dB of the front");
   free(inf);
}

/* --- the recorder: takes what the frontend pushes ---------------------- */
static int16_t *rec_cap = NULL; static size_t rec_frames = 0, rec_cap_frames = 0; static unsigned rec_channels = 2;
static bool rec_push_audio(void *d, const struct record_audio_data *a)
{
   (void)d;
   if (rec_frames + a->frames > rec_cap_frames)
   {
      rec_cap_frames = (rec_frames + a->frames) * 2 + 4096;
      rec_cap = (int16_t*)realloc(rec_cap, rec_cap_frames * rec_channels * sizeof(int16_t));
   }
   memcpy(rec_cap + rec_frames * rec_channels, a->data, a->frames * rec_channels * sizeof(int16_t));
   rec_frames += a->frames;
   return true;
}
static record_driver_t rec_driver = { NULL, NULL, NULL, rec_push_audio, NULL, "capture", NULL, NULL };

/* A 5.1 core recorded: the recorder opened in the core's layout gets
 * its six channels as they are; a stereo batch meanwhile lands in the
 * fronts with the rest silent; a recorder opened in stereo gets the
 * fold. The push is the frontend's, through the wide entry on the
 * threaded ring and the classic entries. */
static void record_case(void)
{
   size_t frames = 4410, f; unsigned c;
   float *inf = (float*)malloc(frames * 6 * sizeof(float));
   float *st  = (float*)malloc(frames * 2 * sizeof(float));
   recording_state_t *rs = recording_state_get_ptr();
   sthread_t *th;
   printf("   recording: the core's layout when the recorder has it, the fold when it does not\n");
   CHECK(pipe_up(true, true), "stand-up");
   for (f = 0; f < frames; f++)
   {
      for (c = 0; c < 6; c++) inf[f * 6 + c] = 0.3f * (float)sin(2 * M_PI * tone_hz[c] * f / 44100.0);
      st[2 * f] = inf[f * 6]; st[2 * f + 1] = inf[f * 6 + 1];
   }
   /* the recorder opened in 5.1, as recording_init does for a 5.1 core */
   rs->driver = &rec_driver; rs->data = rs; rs->layout = AUDIO_LAYOUT_5POINT1; rs->channels = 6;
   rec_channels = 6; rec_frames = 0;
   retro_atomic_store_release_int(&consumer_run, 1);
   th = sthread_create(consumer, NULL);
   audio_driver_sample_batch_multi_float(inf, frames, 6, AUDIO_LAYOUT_5POINT1);
   audio_driver_sample_batch_float(st, frames);
   retro_atomic_store_release_int(&consumer_run, 0);
   audio_driver_pipeline_signal(&audio_driver_st);
   sthread_join(th);
   CHECK(rec_frames == frames * 2, "the recorder got %u frames of %u", (unsigned)rec_frames, (unsigned)(frames * 2));
   if (rec_frames == frames * 2)
   {
      float *first = (float*)malloc(frames * 6 * sizeof(float)), *second = (float*)malloc(frames * 6 * sizeof(float));
      double e;
      for (f = 0; f < frames * 6; f++) { first[f] = rec_cap[f] / 32768.0f; second[f] = rec_cap[frames * 6 + f] / 32768.0f; }
      /* the recording is at the source's 44.1 kHz; the measure assumes 48 */
#define REC_HZ(h) ((h) * 48000.0 / 44100.0)
      e = tone_energy(first, frames, 6, 4, REC_HZ(tone_hz[4]));
      CHECK(e > 0.05, "the 5.1 batch's BL is not in the recording's BL (%.4f)", e);
      e = tone_energy(first, frames, 6, 4, REC_HZ(tone_hz[0]));
      CHECK(e < 0.001, "the 5.1 batch's FL leaked into the recording's BL (%.4f)", e);
      e = tone_energy(second, frames, 6, 0, REC_HZ(tone_hz[0]));
      CHECK(e > 0.05, "the stereo batch's FL is not in the recording's FL (%.4f)", e);
      for (f = 0; f < frames; f++)
         if (rec_cap[frames * 6 + f * 6 + 4] || rec_cap[frames * 6 + f * 6 + 2]) { CHECK(0, "the stereo batch did not leave the recording's other channels silent"); break; }
      free(first); free(second);
   }
   /* the recorder opened in stereo: the fold */
   rs->layout = AUDIO_LAYOUT_STEREO; rs->channels = 2; rec_channels = 2; rec_frames = 0;
   retro_atomic_store_release_int(&consumer_run, 1);
   th = sthread_create(consumer, NULL);
   audio_driver_sample_batch_multi_float(inf, frames, 6, AUDIO_LAYOUT_5POINT1);
   retro_atomic_store_release_int(&consumer_run, 0);
   audio_driver_pipeline_signal(&audio_driver_st);
   sthread_join(th);
   CHECK(rec_frames == frames, "the stereo recorder got %u frames", (unsigned)rec_frames);
   if (rec_frames == frames)
   {
      float *r = (float*)malloc(frames * 2 * sizeof(float));
      double fl, bl;
      for (f = 0; f < frames * 2; f++) r[f] = rec_cap[f] / 32768.0f;
      fl = tone_energy(r, frames, 2, 0, REC_HZ(tone_hz[0]));
      bl = tone_energy(r, frames, 2, 0, REC_HZ(tone_hz[4]));
      CHECK(fabs(bl / fl - 0.5) < 0.1, "the fold to the stereo recording is not -3 dB on BL (%.3f of %.3f)", bl, fl);
      {
         int16_t *packed = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
         int16_t *expected = (int16_t*)malloc(frames * 2 * sizeof(int16_t));
         CHECK(packed && expected, "recording reference buffers");
         if (packed && expected)
         {
            convert_float_to_s16(packed, inf, frames * 6);
            audio_layout_remap_s16(expected, AUDIO_LAYOUT_STEREO, packed,
                  AUDIO_LAYOUT_5POINT1, frames);
            CHECK(!memcmp(rec_cap, expected, frames * 2 * sizeof(int16_t)),
                  "recording remap differs from narrowing before the fold");
         }
         free(expected);
         free(packed);
      }
      free(r);
   }
   rs->driver = NULL; rs->data = NULL;
   free(inf); free(st);
}

/* A 5.1 core through the batch entry to a device that takes no PCM
 * wider than stereo but decodes Dolby Digital: the frontend's merge
 * builds the 5.1 device frame and the driver encodes that frame to
 * AC-3 over IEC 61937. The bursts the device is given are decoded
 * back here, and each channel has to carry its own tone - which is
 * what says the encoder was handed the core's channels and not the
 * upmix's copies of the fronts. */
static void ac3_bitstream_case(void)
{
   settings_t *settings = config_get_ptr();
   audio_driver_state_t *st = &audio_driver_st;
   size_t frames = 4410 * 4, f;
   unsigned c, d;
   float *inf = (float*)malloc(frames * 6 * sizeof(float));
   unsigned new_rate = 0;
   void *ctx;
   const uint8_t *bur = NULL;
   size_t bur_len, at = 0, decoded = 0;
   float *pcm;
   rac3_decoder_t *dec;

   printf("   5.1 core to a device that decodes Dolby Digital: the bursts carry the core's channels\n");
   owned_free();
   audio_driver_deinit_internal(true);
   memset(st, 0, sizeof(*st));
   fake_device_configure_engine(0, 0);
   fake_device_configure_channels(2, true);
   settings->bools.audio_wasapi_exclusive_mode   = true;
   settings->uints.audio_wasapi_sh_buffer_length = 0;
   settings->uints.audio_output_sample_rate      = 48000;
   settings->uints.audio_output_layout           = 3;   /* 5.1, surrounds at the sides */

   ctx = audio_wasapi.init(NULL, 48000, 64, &new_rate);
   CHECK(ctx != NULL, "the AC-3 driver did not open");
   if (!ctx) { free(inf); return; }

   st->current_audio      = &audio_wasapi;
   st->context_audio_data = ctx;
   st->input              = 48000.0;
   st->src_ratio_orig     = 1.0;
   st->src_ratio_curr     = 1.0;
   st->cached_rate_adjust = 1.0;
   st->volume_gain        = 1.0f;
   st->buffer_size        = audio_wasapi.buffer_size(ctx);
   st->output_samples_buf_length   = 1 << 18;
   st->output_samples_int16_length = 1 << 17;
   st->output_samples_buf   = (float*)malloc(st->output_samples_buf_length);
   st->output_samples_int16 = (int16_t*)malloc(st->output_samples_int16_length);
   st->input_data           = (float*)malloc(1 << 18);
   st->input_data_int16     = (int16_t*)malloc(1 << 17);
   owned[0]                 = st->output_samples_buf;
   owned[1]                 = st->output_samples_int16;
   owned[2]                 = st->input_data;
   owned[3]                 = st->input_data_int16;
   owned_staging(st);
   st->core_float           = true;
   st->sink_bias            = 1.0;
   st->core_layout          = AUDIO_LAYOUT_STEREO;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_USE_FLOAT | AUDIO_FLAG_ACTIVE | AUDIO_FLAG_STARTED);
   /* the layout the driver opened, as audio_driver_init picks it up */
   st->out_layout   = audio_wasapi.layout(ctx);
   st->out_channels = audio_layout_channels(st->out_layout);
   CHECK(st->out_channels == 6, "the driver reports %u channels", st->out_channels);
   {
      size_t up = st->output_samples_buf_length / (2 * sizeof(float));
      CHECK(audio_driver_alloc_upmix(st, up, st->out_channels), "WASAPI upmix storage");
      st->upmix_frames = up;
      audio_upmix_init(&st->upmix, st->out_layout, 48000);
   }

   for (f = 0; f < frames; f++)
      for (c = 0; c < 6; c++)
         inf[f * 6 + c] = 0.4f * (float)sin(2 * M_PI * tone_hz[c] * f / 48000.0);

   audio_wasapi.set_nonblock_state(ctx, false);
   fake_device_capture(true);
   audio_wasapi.start(ctx, false);
   for (f = 0; f < frames; f += 735)
   {
      size_t n = frames - f < 735 ? frames - f : 735;
      size_t took = audio_driver_sample_batch_multi_float(inf + f * 6, n, 6, AUDIO_LAYOUT_5POINT1);
      CHECK(took == n, "the entry took %u of %u frames", (unsigned)took, (unsigned)n);
   }
   /* Drained until the bursts the feed produced have reached the
    * device, or until it stops taking, or until a deadline: a
    * sanitized run is an order of magnitude slower than a plain one,
    * so a fixed wait ends it after a burst or two, and the device's
    * pump never goes quiet for good, so waiting for quiet alone does
    * not end at all. */
   {
      size_t   want  = (frames / 1536) * IEC61937_AC3_BURST_BYTES;
      size_t   last  = 0, got = 0;
      unsigned lap   = 0, quiet = 0;
      /* Drains until the device stops taking bursts, not until it
       * pauses. quiet counts consecutive 20 ms laps that moved
       * nothing, and at fifteen of them - 300 ms - a writer thread
       * that merely lost its slice on a loaded machine looked like a
       * finished stream: the run ended two bursts short and the check
       * below failed. That is the whole of this test's flakiness.
       *
       * A second of silence is the give-up now, with ten seconds
       * overall, and neither costs anything when the device is
       * keeping up - the loop still leaves the moment it has what it
       * asked for. */
      while (lap++ < 500 && quiet < 50)
      {
         usleep(20000);
         got   = fake_device_captured(&bur);
         quiet = (got == last) ? quiet + 1 : 0;
         last  = got;
         if (got >= want)
            break;
      }
   }
   audio_wasapi.stop(ctx);
   fake_device_capture(false);
   bur_len = fake_device_captured(&bur);

   /* the bursts, decoded */
   dec = rac3_decoder_new();
   pcm = (float*)calloc(frames * 6 + 1536 * 6, sizeof(float));
   {
      unsigned type, bursts = 0;
      size_t payload;
      while (at + 8 <= bur_len
            && !(iec61937_probe(bur + at, bur_len - at, &type, &payload) && type == IEC61937_AC3))
         at += 2;
      while (at + IEC61937_AC3_BURST_BYTES <= bur_len)
      {
         uint8_t frame[RAC3_MAX_FRAME_BYTES];
         rac3_frame_info_t info;
         size_t k;
         /* Silence between bursts: the device's pump plays whatever
          * the driver had ready, and a slow run leaves gaps. Stepped
          * over a frame at a time rather than taken for the end of
          * the stream. */
         if (!iec61937_probe(bur + at, bur_len - at, &type, &payload)
               || type != IEC61937_AC3 || payload > sizeof(frame))
         {
            at += 4;
            continue;
         }
         for (k = 0; k + 1 < payload; k += 2)
         {
            frame[k]     = bur[at + 8 + k + 1];
            frame[k + 1] = bur[at + 8 + k];
         }
         if (payload & 1)
            frame[payload - 1] = bur[at + 8 + payload - 1];
         k = rac3_decode_frame(dec, frame, payload, pcm + decoded * 6, &info);
         if (!k)
            break;
         decoded += k;
         bursts++;
         at += IEC61937_AC3_BURST_BYTES;
      }
      printf("      %u byte(s) to the device, %u burst(s), %u frames decoded\n",
            (unsigned)bur_len, bursts, (unsigned)decoded);
      /* Against what the device received, not against what was fed.
       * Those differ: the feed's last partial block is still in the
       * encoder, so it was never a burst at all, and the check used to
       * demand it. */
      {
         /* Capture length alone does not say how many bursts arrived.
          * The device's pump plays on after the content ends, so the
          * tail of the capture is silence, and how much of it there is
          * depends only on how long the drain ran - a TSan build
          * captures half again what a plain one does from the same
          * feed. Bounded by what the encoder could have produced, so
          * the number means bursts either way. */
         unsigned arrived = (unsigned)(bur_len / IEC61937_AC3_BURST_BYTES);
         unsigned encoded = (unsigned)(frames / 1536);
         if (arrived > encoded)
            arrived = encoded;
         /* Two bursts of slack, one for each end of the capture.
          *
          * The capture does not begin or end on a burst boundary: the
          * loop above seeks the first sync word, so whatever preceded
          * it is a partial burst the decode cannot use, and the decode
          * needs a whole burst remaining, so a partial tail is left
          * too. How much is lost at each end depends on where the
          * writer happened to be when capture opened - a plain build
          * decodes ten of eleven here and an ASan build nine, from
          * byte-identical captures.
          *
          * The count is a sanity check, not this case's subject: what
          * it is checking is that a 5.1 core's channels survive the
          * encode, and that is the per-channel tone comparison below,
          * which runs over whatever did decode. */
         CHECK(bursts + 2 >= arrived,
               "only %u of the %u bursts that reached the device decoded",
               bursts, arrived);
      }
   }
   for (d = 0; d < 6 && decoded > 4096; d++)
   {
      double own = tone_energy(pcm + 1536 * 6, decoded - 1536, 6, d, tone_hz[d]);
      double worst = 0;
      unsigned o;
      for (o = 0; o < 6; o++)
      {
         double e;
         if (o == d) continue;
         e = tone_energy(pcm + 1536 * 6, decoded - 1536, 6, d, tone_hz[o]);
         if (e > worst) worst = e;
      }
      printf("      decoded ch%u: own tone %.3f, loudest other %.4f\n", d, own, worst);
      CHECK(own > 0.02, "channel %u lost its tone through the bitstream (%.4f)", d, own);
      CHECK(worst < own / 10.0,
            "channel %u carries another channel's tone (%.4f of %.4f): the encoder was handed the upmix, not the core",
            d, worst, own);
   }
   rac3_decoder_free(dec);
   free(pcm);
   free(inf);
   audio_wasapi.free(ctx);
   st->current_audio = NULL;
   st->context_audio_data = NULL;
}

static union
{
   float f[17 * 2];
   int16_t i[34 * 2];
} short_lend;

static size_t short_lend_begin(void *d, size_t bytes, void **region)
{
   (void)d;
   *region = dev_float ? (void*)short_lend.f : (void*)short_lend.i;
   return MIN(bytes, sizeof(short_lend));
}

static ssize_t short_lend_end(void *d, size_t bytes)
{
   return dev_write(d, dev_float ? (void*)short_lend.f : (void*)short_lend.i, bytes);
}

static void virtual_pcm_identity_case(bool float_device)
{
   enum { frames = 129 };
   static audio_driver_t driver;
   audio_driver_state_t *st = &audio_driver_st;
   int16_t input[frames * 6], fronts[frames * 2], rear[frames * 4];
   float expected[frames * 2];
   audio_binaural_t reference;
   size_t f, pass;
   for (f = 0; f < frames; f++)
   {
      unsigned c;
      for (c = 0; c < 6; c++)
         input[f * 6 + c] = (int16_t)((int)((6 * f + c) * 317 % 32000) - 16000);
      memcpy(fronts + f * 2, input + f * 6, 2 * sizeof(int16_t));
      memcpy(rear + f * 4, input + f * 6 + 2, 4 * sizeof(int16_t));
   }
   for (pass = 0; pass < 4; pass++)
   {
      bool ready = pass == 2 ? pipe_up_layout(false, float_device, AUDIO_LAYOUT_STEREO)
                            : up(false, AUDIO_LAYOUT_STEREO, float_device);
      CHECK(ready, "PCM headphone stand-up");
      if (!ready) return;
      CHECK(audio_upmix_init(&st->upmix, AUDIO_LAYOUT_5POINT1, 48000), "PCM upmix");
      CHECK(audio_binaural_init(&st->binaural, AUDIO_LAYOUT_5POINT1, 48000), "PCM ears");
      st->virtualize = true;
      st->upmix_frames = frames;
      st->src_ratio_orig = st->src_ratio_curr = 1.0;
      st->input = 48000;
      if (!pass)
      {
         st->extra.channels = 4;
         st->extra.positions = AUDIO_LAYOUT_5POINT1 & ~AUDIO_LAYOUT_STEREO;
         st->extra.read_i = rear;
         st->extra.read_int16 = true;
         st->extra.out_frames = frames;
         audio_driver_write_frames(st, &scripted, fronts, frames, false, false);
         CHECK(cap_frames == frames, "PCM headphone reference length");
         memcpy(expected, cap, sizeof(expected));
         reference = st->binaural;
      }
      else
      {
         uint8_t *scratch = pass == 2 ? st->pipe_scratch : (uint8_t*)st->multi_fold;
         if (pass == 3)
         {
            config_get_ptr()->bools.audio_fastpath_s16 = true;
            st->resampler_data_int16 = audio_driver_int16_resampler_new(st);
            st->resampler_int16_process = sinc_resampler_int16_process;
            st->resampler_int16_free = sinc_resampler_int16_free;
            st->resampler_int16_reset = sinc_resampler_int16_reset;
            snap_pause(false);
            CHECK(audio_driver_mixer_use_s16(false), "PCM headphone integer path unavailable");
         }
         if (float_device)
         {
            driver = *st->current_audio;
            driver.write_begin = short_lend_begin;
            driver.write_end = short_lend_end;
            driver.lend_complete = true;
            st->current_audio = &driver;
            st->pipe_float = false;
            st->pipe_frame_bytes = AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
            memset(st->output_samples_buf, 0xa5, sizeof(expected));
         }
         memset(scratch, 0xa5, sizeof(fronts));
         if (pass == 2)
         {
            int16_t canonical[frames * AUDIO_PIPE_CANON_CHANNELS] = {0};
            for (f = 0; f < frames; f++)
               memcpy(canonical + f * AUDIO_PIPE_CANON_CHANNELS, input + f * 6, 6 * sizeof(int16_t));
            audio_driver_pipeline_render(st, canonical, frames, AUDIO_LAYOUT_5POINT1, 0);
         }
         else
            audio_driver_sample_batch_multi_int16(input, frames, 6, AUDIO_LAYOUT_5POINT1);
         CHECK(cap_frames == frames && !memcmp(cap, expected, sizeof(expected)),
               "PCM headphone output changed");
         CHECK(!memcmp(&reference, &st->binaural, sizeof(reference)), "PCM headphone state");
         CHECK(st->pause_hist_fill == frames, "PCM headphone history length");
         for (f = 0; f < frames * 2; f++)
            CHECK(st->pause_hist[f] == fronts[f] / 32768.0f, "PCM headphone history");
         if (float_device)
            for (f = 0; f < sizeof(expected); f++)
               if (((uint8_t*)st->output_samples_buf)[f] != 0xa5)
               {
                  CHECK(0, "PCM headphone fronts widened into scratch");
                  break;
               }
         for (f = 0; f < sizeof(fronts); f++)
            if (scratch[f] != 0xa5)
            {
               CHECK(0, "PCM headphone fronts staged");
               break;
            }
      }
   }
}

/* Headphones: a stereo device with the virtual surround on. The
 * binaural stage renders a 5.1 to two ears, and that 5.1 was always
 * the upmix's guess - the stereo widened, its rears a copy of its
 * fronts. A 5.1 core's own rears were folded into the stereo and then
 * invented again from it, so a sound that was only ever behind the
 * listener arrived in front and was placed behind. What says it is
 * fixed is the rear channel's own tone reaching the ears at all:
 * under the guess there is nothing at that frequency anywhere in the
 * output, because the rear was a copy of the front. */
static void virtual_surround_case(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   size_t frames = 4410 * 2, f;
   unsigned c;
   float *inf = (float*)malloc(frames * 6 * sizeof(float));
   double rear_energy, front_energy;

   printf("   5.1 core to headphones: the core's rears reach the ears\n");
   CHECK(up(true, AUDIO_LAYOUT_STEREO, true), "stand-up");
   /* The virtual 5.1, as audio_driver_init stands it up. */
   {
      size_t up_frames = st->output_samples_buf_length / (2 * sizeof(float));
      CHECK(!st->upmix_buf && !st->upmix_i16, "headphones allocated upmix scratch");
      CHECK(audio_upmix_init(&st->upmix, AUDIO_LAYOUT_5POINT1, 48000), "upmix");
      CHECK(audio_binaural_init(&st->binaural, AUDIO_LAYOUT_5POINT1, 48000), "binaural");
      st->virtualize   = true;
      st->upmix_frames = up_frames;
      st->out_layout   = AUDIO_LAYOUT_STEREO;
      st->out_channels = 2;
   }

   /* A sound only ever behind the listener: the rear pair carries a
    * tone and every other channel is silent. Its presence at the ears
    * proves nothing either way - the fold puts it into the stereo, so
    * it arrives under both behaviours. What differs is where it sits
    * in the 5.1 the binaural stage renders, and that is what is
    * measured: the virtual fronts. Carried, they stay silent, because
    * the core's fronts were. Invented, they hold the folded rear and
    * the rears hold a copy of it - the sound is placed in front of
    * the listener and then a copy is placed behind. */
   for (f = 0; f < frames; f++)
      for (c = 0; c < 6; c++)
         inf[f * 6 + c] = (c == 4 || c == 5)
               ? 0.4f * (float)sin(2 * M_PI * tone_hz[4] * f / 44100.0)
               : 0.0f;

   audio_driver_sample_batch_multi_float(inf, 735, 6, AUDIO_LAYOUT_5POINT1);

   /* Read the virtual speakers in time order from the renderer's ring. */
   {
      float pair[2 * AUDIO_BINAURAL_MAX_DELAY];
      for (f = 0; f < AUDIO_BINAURAL_MAX_DELAY; f++)
      {
         unsigned at = (st->binaural.at + f) % AUDIO_BINAURAL_MAX_DELAY;
         pair[2 * f] = st->binaural.delay[0][at];
         pair[2 * f + 1] = st->binaural.delay[4][at];
      }
      front_energy = tone_energy(pair, AUDIO_BINAURAL_MAX_DELAY, 2, 0, tone_hz[4]);
      rear_energy  = tone_energy(pair, AUDIO_BINAURAL_MAX_DELAY, 2, 1, tone_hz[4]);
   }
   printf("      the virtual 5.1: front left %.4f, back left %.4f, at the rear's frequency\n",
         front_energy, rear_energy);
   CHECK(rear_energy > 0.01,
         "the rear tone is not in the virtual rear (%.5f)", rear_energy);
   CHECK(front_energy < rear_energy / 20.0,
         "the virtual front holds %.4f of a rear-only sound against %.4f behind: the rears were invented from a fold, not carried",
         front_energy, rear_energy);
   free(inf);
}

static void float_fold_rounding_case(void)
{
   const float input[] = {
      -0.5f / 32768, 0.5f / 32768, -1.5f / 32768, 1.5f / 32768,
      -32767.5f / 32768, 32767.5f / 32768, -2.0f, 2.0f
   };
   const int16_t expected[] = { -1, 1, -2, 2, -32768, 32767, -32768, 32767 };
   int16_t out[16];
   unsigned j;
   audio_downmix_f32_to_s16(out, input, 8, AUDIO_SPEAKER_FRONT_CENTER, 1);
   for (j = 0; j < 8; j++)
      CHECK(out[2 * j] == expected[j] && out[2 * j + 1] == expected[j],
            "mono fold rounding at frame %u", j);
}

/* A one-frame call always takes the scalar tail. Compare it with
 * paired frames for every speaker mask, including odd channel counts. */
static void pcm_fold_case(void)
{
   int16_t input[5 * AUDIO_PIPE_CANON_CHANNELS], packed[10], scalar[10];
   unsigned layout, j;
   for (layout = 1; layout < (1u << AUDIO_PIPE_CANON_CHANNELS); layout++)
   {
      unsigned channels = audio_layout_channels(layout);
      for (j = 0; j < channels * 5; j++)
         input[j] = j < channels ? INT16_MIN : j < channels * 2 ? INT16_MAX
               : (int16_t)(j * 9193u + layout);
      audio_downmix_s16(packed, input, 5, layout, channels);
      for (j = 0; j < 5; j++)
         audio_downmix_s16(scalar + 2 * j, input + channels * j, 1, layout, channels);
      CHECK(!memcmp(packed, scalar, sizeof(packed)), "PCM fold mask=%x", layout);
   }
}

static void mono_pcm_fold_case(void)
{
   int16_t input[256], pcm[512], reverse[512];
   float scaled[512], backwards[512];
   unsigned base, i;
   for (base = 0; base < 65536; base += 256)
   {
      for (i = 0; i < 256; i++)
         input[i] = (int16_t)((int)(base + i) - 32768);
      audio_downmix_s16(pcm, input, 256, AUDIO_SPEAKER_FRONT_CENTER, 1);
      audio_downmix_s16_to_float(scaled, input, 256, AUDIO_SPEAKER_FRONT_CENTER, 1, 1.25f);
      audio_downmix_rewind(reverse, false, input, false, 256, AUDIO_SPEAKER_FRONT_CENTER, 1);
      audio_downmix_rewind(backwards, true, input, false, 256, AUDIO_SPEAKER_FRONT_CENTER, 1);
      for (i = 0; i < 512; i++)
      {
         int16_t v = input[i / 2], r = input[255 - i / 2];
         CHECK(pcm[i] == v && scaled[i] == v * (1.25f / 32768.0f) &&
               reverse[i] == r && backwards[i] == r / 32768.0f,
               "mono PCM fold at %u", base + i / 2);
      }
   }
}

static void stereo_lfe_pcm_fold_case(void)
{
   const unsigned layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY;
   int16_t input[768], pcm[512], reverse[512];
   float scaled[512], backwards[512];
   unsigned base, i;
   for (base = 0; base < 65536; base += 256)
   {
      for (i = 0; i < 256; i++)
      {
         int v = (int)(base + i) - 32768;
         input[3 * i]     = (int16_t)v;
         input[3 * i + 1] = (int16_t)(-1 - v);
         input[3 * i + 2] = (i & 1) ? 32767 : -32768;
      }
      audio_downmix_s16(pcm, input, 256, layout, 3);
      audio_downmix_s16_to_float(scaled, input, 256, layout, 3, 1.25f);
      audio_downmix_rewind(reverse, false, input, false, 256, layout, 3);
      audio_downmix_rewind(backwards, true, input, false, 256, layout, 3);
      for (i = 0; i < 512; i++)
      {
         int16_t v = input[3 * (i / 2) + i % 2];
         unsigned r = 2 * (255 - i / 2) + i % 2;
         CHECK(pcm[i] == v && scaled[i] == v * (1.25f / 32768.0f) &&
               reverse[r] == v && backwards[r] == v / 32768.0f,
               "2.1 PCM fold at %u", base + i / 2);
      }
   }
}

static void wide_fold_case(void)
{
   const unsigned layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_7POINT1, AUDIO_SPEAKER_FRONT_CENTER,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY };
   enum { stride = AUDIO_PIPE_CANON_CHANNELS };
   float input[17 * 8];
   int16_t pcm[17 * 8];
   union { float f[17 * stride + 2]; int16_t i[17 * stride + 2]; } out, packed, ref;
   unsigned l, mode, n, j;
   for (j = 0; j < 17 * 8; j++)
   {
      pcm[j] = (int16_t)(j * 9193);
      input[j] = pcm[j] / 16384.0f;
   }
   for (l = 0; l < ARRAY_SIZE(layouts); l++)
      for (mode = 0; mode < 4; mode++)
         for (n = 0; n <= 17; n++)
         {
            unsigned layout = layouts[l], channels = audio_layout_channels(layout);
            size_t bytes = mode & 1 ? sizeof(float) : sizeof(int16_t);
            memset(&out, 0xa5, sizeof(out));
            memset(&ref, 0xa5, sizeof(ref));
            memset((char*)&ref + bytes, 0, n * stride * bytes);
            if (mode == 0)
               audio_downmix_s16(packed.i, pcm, n, layout, channels);
            else if (mode == 1)
               audio_downmix_s16_to_float(packed.f, pcm, n, layout, channels, 1.0f);
            else if (mode == 2)
               audio_downmix_f32_to_s16(packed.i, input, n, layout, channels);
            else
               audio_downmix_f32(packed.f, input, n, layout, channels);
            for (j = 0; j < n; j++)
               memcpy((char*)&ref + (1 + j * stride) * bytes,
                     (char*)&packed + j * 2 * bytes, 2 * bytes);
            audio_downmix_wide((char*)&out + bytes, mode & 1,
                  mode & 2 ? (void*)input : (void*)pcm, !!(mode & 2),
                  n, layout, channels, stride);
            CHECK(!memcmp(&out, &ref, sizeof(out)),
                  "wide fold channels=%u mode=%u frames=%u", channels, mode, n);
         }
}

static void fold_case(void)
{
   size_t frames = 4410, f; unsigned c;
   float *inf = (float*)malloc(frames * 6 * sizeof(float));
   double own, l, r;
   printf("   5.1 core to a stereo device: the fold\n");
   CHECK(up(true, AUDIO_LAYOUT_STEREO, true), "stand-up");
   for (f = 0; f < frames; f++)
      for (c = 0; c < 6; c++)
         inf[f * 6 + c] = 0.3f * (float)sin(2 * M_PI * tone_hz[c] * f / 44100.0);
   audio_driver_sample_batch_multi_float(inf, frames, 6, AUDIO_LAYOUT_5POINT1);
   CHECK(cap_frames > frames, "the device got %u frames", (unsigned)cap_frames);
   own = tone_energy(cap, cap_frames, 2, 0, tone_hz[0]);
   l   = tone_energy(cap, cap_frames, 2, 0, tone_hz[4]);   /* BL into left at -3 dB */
   r   = tone_energy(cap, cap_frames, 2, 1, tone_hz[4]);   /* and not right */
   printf("      left: FL %.3f, BL %.3f (-3 dB is %.3f); right has BL %.5f\n", own, l, own / 2, r);
   CHECK(fabs(l / own - 0.5) < 0.1, "BL is not -3 dB into left in the fold");
   CHECK(r < own / 100, "BL leaked into the right in the fold");
   CHECK(tone_energy(cap, cap_frames, 2, 0, tone_hz[3]) < own / 1000, "the LFE was not dropped in the fold");
   free(inf);
}

/* Batches that vary, as a core's frames do: the first sizes the extra
 * channels' buffers, and none after it moves or allocates one. */
static void extras_allocation_case(bool floating, bool float_dev)
{
   static const size_t sizes[] = { 32, 735, 736, 800, 801, 1023, 1024, 2048, 17 };
   audio_driver_state_t *st = &audio_driver_st;
   float *in_f   = (float*)calloc(2048 * 6, sizeof(float));
   int16_t *in_i = (int16_t*)calloc(2048 * 6, sizeof(int16_t));
   void *want[8];
   unsigned i;
   printf("   5.1 extras, %s core to %s device: one allocation\n",
         floating ? "float" : "int16", float_dev ? "float" : "int16");
   CHECK(up(floating, AUDIO_LAYOUT_5POINT1, float_dev), "stand-up");
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      void *now[8];
      size_t took = floating
         ? audio_driver_sample_batch_multi_float(in_f, sizes[i], 6, AUDIO_LAYOUT_5POINT1)
         : audio_driver_sample_batch_multi_int16(in_i, sizes[i], 6, AUDIO_LAYOUT_5POINT1);
      CHECK(took == sizes[i], "a batch of %u took %u", (unsigned)sizes[i], (unsigned)took);
      now[0] = st->extra.in_f;     now[1] = st->extra.in_i;
      now[2] = st->extra.pair_in;  now[3] = st->extra.pair_in_i;
      now[4] = st->extra.pair_out; now[5] = st->extra.pair_out_i;
      now[6] = st->extra.out_f;    now[7] = st->extra.out_i;
      if (!i)
      {
         memcpy(want, now, sizeof(want));
         CHECK(st->extra.cap_in == 1024, "sized for %u frames", (unsigned)st->extra.cap_in);
      }
      CHECK(st->extra.cap_in == 1024 && !memcmp(want, now, sizeof(want)),
            "a batch of %u reallocated the extras", (unsigned)sizes[i]);
   }
   free(in_f);
   free(in_i);
}

/* An int16 5.1 core to a stereo device without the threaded pipeline,
 * through each branch of the flush: what the device gets is what the
 * fold handed to the stereo entry gives, to the bit, and where the
 * flush converts to float the fold is made in that pass - the staging
 * is left untouched. */
enum unthreaded_fold_branch
{
   UFOLD_RESAMPLE = 0,  /* float path, resampled, float device */
   UFOLD_RESAMPLE_S16,  /* float path, resampled, int16 device */
   UFOLD_GAIN,          /* float path, the gain on the way in */
   UFOLD_BYPASS,        /* float path at unity, float device */
   UFOLD_IDENTITY,      /* float path at unity, int16 device: as it is */
   UFOLD_INT16,         /* the integer path */
   UFOLD_RAW,           /* the driver's own resampler */
   UFOLD_COUNT
};

static const char *const ufold_name[UFOLD_COUNT] = {
   "resampled to a float device", "resampled to an int16 device",
   "at half volume", "at unity to a float device",
   "at unity to an int16 device", "on the integer path",
   "through the driver's resampler" };

static int16_t *ufold_raw;
static size_t   ufold_raw_frames, ufold_raw_cap;
static ssize_t ufold_write_raw(void *d, const int16_t *samples, size_t frames,
      unsigned in_rate, double rate_adjust, float gain)
{
   (void)d; (void)in_rate; (void)rate_adjust; (void)gain;
   if (ufold_raw_frames + frames > ufold_raw_cap)
   {
      ufold_raw_cap = (ufold_raw_frames + frames) * 2;
      ufold_raw     = (int16_t*)realloc(ufold_raw, ufold_raw_cap * 2 * sizeof(int16_t));
   }
   memcpy(ufold_raw + ufold_raw_frames * 2, samples, frames * 2 * sizeof(int16_t));
   ufold_raw_frames += frames;
   return (ssize_t)frames;
}

static audio_driver_t ufold_raw_driver;

static bool ufold_up(enum unthreaded_fold_branch b)
{
   audio_driver_state_t *st = &audio_driver_st;
   bool float_dev = b == UFOLD_RESAMPLE || b == UFOLD_GAIN || b == UFOLD_BYPASS;
   if (!up(false, AUDIO_LAYOUT_STEREO, float_dev))
      return false;
   if (b == UFOLD_GAIN)
      st->volume_gain = 0.5f;
   if (b == UFOLD_BYPASS || b == UFOLD_IDENTITY)
   {
      st->input          = 48000.0;
      st->src_ratio_orig = st->src_ratio_curr = 1.0;
   }
   if (b == UFOLD_INT16)
   {
      config_get_ptr()->bools.audio_fastpath_s16 = true;
      st->resampler_data_int16    = audio_driver_int16_resampler_new(st);
      st->resampler_int16_process = sinc_resampler_int16_process;
      st->resampler_int16_free    = sinc_resampler_int16_free;
      st->resampler_int16_reset   = sinc_resampler_int16_reset;
      snap_pause(false);
      if (!st->resampler_data_int16)
         return false;
   }
   if (b == UFOLD_RAW)
   {
      ufold_raw_driver           = scripted;
      ufold_raw_driver.write_raw = ufold_write_raw;
      st->current_audio          = &ufold_raw_driver;
   }
   ufold_raw_frames = 0;
   return true;
}

static void unthreaded_fold_case(enum unthreaded_fold_branch b)
{
   const size_t frames = 4410;
   audio_driver_state_t *st = &audio_driver_st;
   int16_t *in    = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
   int16_t *fold  = (int16_t*)malloc(frames * 2 * sizeof(int16_t));
   float   *first = NULL;
   size_t   first_frames = 0, f, i;
   bool     touched = false;
   unsigned run;
   uint8_t *poison;
   printf("   5.1 int16 core folded without the threaded pipeline, %s\n",
         ufold_name[b]);
   for (f = 0; f < frames * 6; f++)
      in[f] = (int16_t)((int)(f * 7919 % 50000) - 25000);
   audio_driver_sample_batch_multi_int16(NULL, 0, 6, AUDIO_LAYOUT_5POINT1);
   audio_downmix_s16(fold, in, frames, AUDIO_LAYOUT_5POINT1, 6);
   /* run 0 through the wide entry, run 1 the fold through the stereo one */
   for (run = 0; run < 2; run++)
   {
      CHECK(ufold_up(b), "unthreaded fold stand-up");
      poison = (uint8_t*)st->multi_fold;
      memset(poison, 0xa5, st->multi_fold_frames * 2 * sizeof(float));
      for (f = 0; f < frames; f += 735)
      {
         size_t n = frames - f < 735 ? frames - f : 735;
         size_t took = run == 0
            ? audio_driver_sample_batch_multi_int16(in + f * 6, n, 6, AUDIO_LAYOUT_5POINT1)
            : audio_driver_sample_batch(fold + f * 2, n);
         CHECK(took == n, "a batch of %u took %u", (unsigned)n, (unsigned)took);
      }
      CHECK(!st->fold_src, "a fold was left pending");
      if (run == 0)
      {
         for (i = 0; i < st->multi_fold_frames * 2 * sizeof(float); i++)
            if (poison[i] != 0xa5)
               touched = true;
         if (b == UFOLD_RAW)
         {
            first_frames = ufold_raw_frames;
            first = (float*)malloc(first_frames * 2 * sizeof(int16_t) + 1);
            memcpy(first, ufold_raw, first_frames * 2 * sizeof(int16_t));
         }
         else
         {
            first_frames = cap_frames;
            first = (float*)malloc(first_frames * 2 * sizeof(float) + 1);
            memcpy(first, cap, first_frames * 2 * sizeof(float));
         }
      }
      else if (b == UFOLD_RAW)
         CHECK(first_frames == ufold_raw_frames && first_frames == frames
               && !memcmp(first, ufold_raw, first_frames * 2 * sizeof(int16_t)),
               "the driver got other frames than the fold's (%u, %u)",
               (unsigned)first_frames, (unsigned)ufold_raw_frames);
      else
         CHECK(first_frames == cap_frames && first_frames > frames / 2
               && !memcmp(first, cap, first_frames * 2 * sizeof(float)),
               "the device got other frames than the fold's (%u, %u)",
               (unsigned)first_frames, (unsigned)cap_frames);
   }
   /* converted to float by the flush: folded in that pass */
   if (b == UFOLD_RESAMPLE || b == UFOLD_RESAMPLE_S16 || b == UFOLD_GAIN)
      CHECK(!touched, "the fold went through the staging");
   else
      CHECK(touched, "the int16 reader got no fold");
   free(first); free(fold); free(in);
}

static void large_inline_batch_case(bool floating, bool fold)
{
   const size_t chunk = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
   const size_t frames = 3 * chunk + 17;
   float *input_f = (float*)malloc(frames * 6 * sizeof(float));
   int16_t *input_i = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
   float *expected;
   size_t f, made, n; unsigned c;
   for (f = 0; f < frames; f++)
      for (c = 0; c < 6; c++)
      {
         input_f[f * 6 + c] = 0.3f * (float)sin(2 * M_PI * tone_hz[c] * f / 44100.0);
         input_i[f * 6 + c] = (int16_t)(input_f[f * 6 + c] * 32767);
      }
   CHECK(up(floating, fold ? AUDIO_LAYOUT_STEREO : AUDIO_LAYOUT_5POINT1, floating), "large batch stand-up");
   n = floating ? audio_driver_sample_batch_multi_float(input_f, frames, 6, AUDIO_LAYOUT_5POINT1)
      : audio_driver_sample_batch_multi_int16(input_i, frames, 6, AUDIO_LAYOUT_5POINT1);
   CHECK(n == frames, "large batch consumption");
   CHECK(audio_driver_st.multi_fold_frames <= chunk, "front staging exceeded one chunk");
   made = cap_frames;
   expected = (float*)malloc(made * dev_channels * sizeof(float));
   memcpy(expected, cap, made * dev_channels * sizeof(float));
   CHECK(up(floating, fold ? AUDIO_LAYOUT_STEREO : AUDIO_LAYOUT_5POINT1, floating), "fragmented stand-up");
   for (f = 0; f < frames; f += n)
   {
      n = frames - f > chunk ? chunk : frames - f;
      if (floating) audio_driver_sample_batch_multi_float(input_f + f * 6, n, 6, AUDIO_LAYOUT_5POINT1);
      else audio_driver_sample_batch_multi_int16(input_i + f * 6, n, 6, AUDIO_LAYOUT_5POINT1);
   }
   CHECK(made == cap_frames, "large/fragmented frame counts differ");
   CHECK(made == cap_frames && !memcmp(expected, cap, made * dev_channels * sizeof(float)),
         "large batch lost or shifted discrete channels after the first chunk");
   free(expected); free(input_f); free(input_i);
}

static void bounded_canonical_case(bool floating)
{
   const size_t chunk = AUDIO_CHUNK_SIZE_NONBLOCKING >> 1;
   const size_t frames = 3 * chunk + 17;
   float *input_f = (float*)malloc(frames * 6 * sizeof(float));
   int16_t *input_i = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
   size_t sample = floating ? sizeof(float) : sizeof(int16_t);
   uint8_t *actual = (uint8_t*)malloc(frames * AUDIO_PIPE_CANON_CHANNELS * sample);
   const uint8_t *input = floating ? (const uint8_t*)input_f : (const uint8_t*)input_i;
   audio_driver_state_t *st = &audio_driver_st;
   size_t f; unsigned c, slot;
   uint8_t zero[sizeof(float)] = {0};
   CHECK(pipe_up(floating, floating), "canonical stand-up");
   for (f = 0; f < frames * 6; f++)
   {
      input_i[f] = (int16_t)(f % 30000);
      input_f[f] = input_i[f] / 32768.0f;
   }
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_SUSPENDED);
   CHECK(audio_driver_multi_pipe(st, input, frames, 6, AUDIO_LAYOUT_5POINT1, floating),
         "suspended publish accepted");
   canonical_reallocations = 0; canonical_track = true;
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_SUSPENDED);
   CHECK(audio_driver_multi_pipe(st, input, frames, 6, AUDIO_LAYOUT_5POINT1, floating),
         "canonical publish accepted");
   canonical_track = false;
   CHECK(!canonical_reallocations, "canonical publish allocated staging");
   CHECK(retro_spsc_read(&st->pipe_ring, actual, frames * st->pipe_frame_bytes)
         == frames * st->pipe_frame_bytes, "canonical publish lost frames");
   for (f = 0; f < frames; f++)
      for (slot = c = 0; slot < AUDIO_PIPE_CANON_CHANNELS; slot++)
      {
         const uint8_t *expected = zero;
         if (AUDIO_LAYOUT_5POINT1 & (1u << slot)) expected = input + (f * 6 + c++) * sample;
         CHECK(!memcmp(actual + (f * AUDIO_PIPE_CANON_CHANNELS + slot) * sample,
                  expected, sample), "canonical slot differs at frame %u", (unsigned)f);
      }
   free(actual); free(input_f); free(input_i);
}

static void suspended_multichannel_case(bool floating, bool discrete)
{
   static float input_f[5000 * 6];
   static int16_t input_i[5000 * 6];
   audio_driver_state_t *st = &audio_driver_st;
   const size_t frames = 5000;
   size_t accepted;
   CHECK(up(floating, discrete ? AUDIO_LAYOUT_5POINT1 : AUDIO_LAYOUT_STEREO, floating),
         "suspended stand-up");
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_SUSPENDED);
   accepted = floating
      ? audio_driver_sample_batch_multi_float(input_f, frames, 6, AUDIO_LAYOUT_5POINT1)
      : audio_driver_sample_batch_multi_int16(input_i, frames, 6, AUDIO_LAYOUT_5POINT1);
   CHECK(accepted == frames, "suspended frames not accepted");
   CHECK(st->multi_fold_frames == HARNESS_FOLD_FRAMES, "suspended batch touched the fold staging");
   CHECK(!st->extra.pending && !st->extra.channels, "suspended batch prepared extras");
   CHECK(!cap_frames, "suspended batch reached device");
   CHECK(st->core_layout == AUDIO_LAYOUT_5POINT1, "layout metadata was not retained");
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_SUSPENDED);
}

static void stereo_ring_format_case(bool source_float, bool ring_float)
{
   const size_t frames = 5000;
   audio_driver_state_t *st = &audio_driver_st;
   size_t sample = ring_float ? sizeof(float) : sizeof(int16_t);
   float *inf = (float*)malloc(frames * 2 * sizeof(float));
   int16_t *ini = (int16_t*)malloc(frames * 2 * sizeof(int16_t));
   uint8_t *expected = (uint8_t*)malloc(frames * 2 * sizeof(float));
   uint8_t *actual = (uint8_t*)malloc(frames * AUDIO_PIPE_CANON_CHANNELS * sizeof(float));
   size_t f, c;
   CHECK(inf && ini && expected && actual, "stereo format buffers");
   if (!inf || !ini || !expected || !actual) goto end;
   CHECK(pipe_up(source_float, ring_float), "stereo format stand-up");
   for (f = 0; f < frames * 2; f++)
   {
      ini[f] = (int16_t)((int)(f * 7919 % 65536) - 32768);
      inf[f] = ini[f] / 16384.0f;
   }
   if (source_float == ring_float)
      memcpy(expected, source_float ? (const void*)inf : (const void*)ini, frames * 2 * sample);
   else if (ring_float) convert_s16_to_float((float*)expected, ini, frames * 2, 1.0f);
   else convert_float_to_s16((int16_t*)expected, inf, frames * 2);
   audio_driver_submit(st, 1.0f, source_float ? (const void*)inf : (const void*)ini,
         frames * 2, source_float, false, false, true);
   CHECK(retro_spsc_read(&st->pipe_ring, actual, frames * st->pipe_frame_bytes)
         == frames * st->pipe_frame_bytes, "stereo ring lost frames");
   for (f = 0; f < frames; f++)
   {
      CHECK(!memcmp(actual + f * st->pipe_frame_bytes, expected + f * 2 * sample, 2 * sample),
            "stereo ring front mismatch at %u", (unsigned)f);
      for (c = 2 * sample; c < st->pipe_frame_bytes; c++)
         CHECK(actual[f * st->pipe_frame_bytes + c] == 0, "stereo ring extra slot is not silent");
   }
   CHECK(st->pipe_layout == AUDIO_LAYOUT_STEREO,
         "stereo ring layout changed");
end:
   free(actual); free(expected); free(ini); free(inf);
}

/* A wider core over the threaded pipeline into a stereo ring: the
 * fold lands in the ring as the classic entry would have published it,
 * in one pass - the fold staging is not touched - for every source and
 * ring format, across batches that split the slices. */
/* wide: the ring carries the canonical wide frame and the device does
 * not take the core's layout as it is. The fold goes into its front
 * pair in place, the rest silent, behind a stereo layout boundary;
 * never through the staging. */
static void stereo_ring_fold_case(bool source_float, bool ring_float,
      bool wide)
{
   const size_t frames = 3 * (AUDIO_CHUNK_SIZE_NONBLOCKING >> 1) + 37;
   audio_driver_state_t *st = &audio_driver_st;
   size_t sample = ring_float ? sizeof(float) : sizeof(int16_t);
   unsigned pc   = wide ? AUDIO_PIPE_CANON_CHANNELS : 2;
   float   *inf  = (float*)malloc(frames * 6 * sizeof(float));
   int16_t *ini  = (int16_t*)malloc(frames * 6 * sizeof(int16_t));
   float   *ff   = (float*)malloc(frames * 2 * sizeof(float));
   int16_t *fi   = (int16_t*)malloc(frames * 2 * sizeof(int16_t));
   uint8_t *expected = (uint8_t*)malloc(frames * AUDIO_PIPE_CANON_CHANNELS * sizeof(float));
   uint8_t *actual   = (uint8_t*)malloc(frames * AUDIO_PIPE_CANON_CHANNELS * sizeof(float));
   uint8_t *poison;
   size_t f, done, took;
   printf("   5.1 core (%s) folded into a %s threaded ring (%s)\n",
         source_float ? "float" : "int16", wide ? "wide" : "stereo",
         ring_float ? "float" : "int16");
   CHECK(inf && ini && ff && fi && expected && actual, "fold buffers");
   if (!inf || !ini || !ff || !fi || !expected || !actual) goto end;
   CHECK(pipe_up(source_float, ring_float), "fold stand-up");
   /* the device is stereo */
   dev_layout           = AUDIO_LAYOUT_STEREO;
   dev_channels         = 2;
   st->out_layout       = AUDIO_LAYOUT_STEREO;
   st->out_channels     = 2;
   if (wide)
   {
      /* the ring last carried the core's own layout */
      st->pipe_layout = AUDIO_LAYOUT_5POINT1;
      audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_5POINT1);
   }
   else
   {
      st->pipe_channels    = 2;
      st->pipe_frame_bytes = 2 * sample;
   }
   for (f = 0; f < frames * 6; f++)
   {
      ini[f] = (int16_t)((int)(f * 7919 % 65536) - 32768);
      inf[f] = ini[f] / 20000.0f;
   }
   /* Conversion after the fold must keep the bulk converter's rounding,
    * saturation and NaN result for both vector pairs and the odd tail. */
   if (source_float && !ring_float)
   {
      static const uint32_t bits[] = {
         0x37800000u, 0xb7800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u
      };
      for (f = 0; f < sizeof(bits) / sizeof(bits[0]); f++)
      {
         memset(inf + f * 6, 0, 6 * sizeof(float));
         memcpy(inf + f * 6, &bits[f], sizeof(float));
      }
      memmove(inf + (frames - 1) * 6, inf, 6 * sizeof(float));
   }
   audio_downmix_s16(fi, ini, frames, AUDIO_LAYOUT_5POINT1, 6);
   audio_downmix_f32(ff, inf, frames, AUDIO_LAYOUT_5POINT1, 6);
   if (source_float == ring_float)
      memcpy(expected, source_float ? (const void*)ff : (const void*)fi,
            frames * 2 * sample);
   else if (ring_float)
      convert_s16_to_float((float*)expected, fi, frames * 2, 1.0f);
   else
      convert_float_to_s16((int16_t*)expected, ff, frames * 2);
   if (wide)
      for (f = frames; f--; )
      {
         uint8_t pair[2 * sizeof(float)];
         memcpy(pair, expected + f * 2 * sample, 2 * sample);
         memset(expected + f * pc * sample, 0, pc * sample);
         memcpy(expected + f * pc * sample, pair, 2 * sample);
      }
   if (wide)
   {
      /* A wide frame does not divide the ring: start a few frames short
       * of its end, so one is split by the wrap. */
      static const uint8_t zero[65536];
      size_t fb   = pc * sample;
      size_t skip = (st->pipe_ring.capacity - 3 * fb) / fb * fb, put;
      for (put = 0; put < skip; )
      {
         size_t n = skip - put > sizeof(zero) ? sizeof(zero) : skip - put;
         n        = retro_spsc_write(&st->pipe_ring, zero, n);
         retro_spsc_skip(&st->pipe_ring, n);
         put     += n;
      }
   }
   poison = (uint8_t*)st->multi_fold;
   memset(poison, 0xa5, st->multi_fold_frames * 2 * sizeof(float));
   for (done = 0; done < frames; done += took)
   {
      size_t n = frames - done < 1000 ? frames - done : 1000;
      took = source_float
         ? audio_driver_sample_batch_multi_float(inf + done * 6, n, 6, AUDIO_LAYOUT_5POINT1)
         : audio_driver_sample_batch_multi_int16(ini + done * 6, n, 6, AUDIO_LAYOUT_5POINT1);
      CHECK(took == n, "fold batch of %u took %u", (unsigned)n, (unsigned)took);
      if (took != n) goto end;
   }
   CHECK(retro_spsc_read(&st->pipe_ring, actual, frames * pc * sample)
         == frames * pc * sample, "the ring lost folded frames");
   CHECK(!retro_spsc_read_avail(&st->pipe_ring), "the ring holds more than the fold");
   if (wide)
      CHECK(st->pipe_layouts.published_layout == AUDIO_LAYOUT_STEREO,
            "the fold was published under layout %#x, not stereo",
            st->pipe_layouts.published_layout);
   for (f = 0; f < frames; f++)
      if (memcmp(actual + f * pc * sample, expected + f * pc * sample, pc * sample))
      {
         CHECK(0, "folded frame %u differs from the fold", (unsigned)f);
         break;
      }
   for (f = 0; f < st->multi_fold_frames * 2 * sizeof(float); f++)
      if (poison[f] != 0xa5)
      {
         CHECK(0, "the fold went through the staging (byte %u)", (unsigned)f);
         break;
      }
end:
   free(actual); free(expected); free(fi); free(ff); free(ini); free(inf);
}

static void full_wide_ring_case(bool floating)
{
   union { float f[8 * AUDIO_PIPE_CANON_CHANNELS]; int16_t i[8 * AUDIO_PIPE_CANON_CHANNELS]; } input, output;
   audio_driver_state_t *st = &audio_driver_st;
   size_t i, n, bytes;
   unsigned round;
   CHECK(pipe_up(floating, floating), "full wide ring stand-up");
   retro_spsc_free(&st->pipe_ring);
   CHECK(retro_spsc_init(&st->pipe_ring, 128), "small wide ring");
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_NONBLOCK);
   bytes = st->pipe_frame_bytes;
   for (round = 0; round < 64; round++)
   {
      for (i = 0; i < 8 * AUDIO_PIPE_CANON_CHANNELS; i++)
      {
         if (floating) input.f[i] = (float)(round * 1000 + i);
         else input.i[i] = (int16_t)(round * 100 + i);
      }
      audio_driver_submit_width(st, 1.0f, &input, 8 * AUDIO_PIPE_CANON_CHANNELS,
            floating, false, false, true, AUDIO_PIPE_CANON_CHANNELS);
      n = retro_spsc_read_avail(&st->pipe_ring);
      CHECK(n == (128 / bytes) * bytes, "wide ring published a partial frame");
      CHECK(retro_spsc_read(&st->pipe_ring, &output, n) == n, "wide ring drain");
      CHECK(!memcmp(&input, &output, n), "wide ring frame alignment changed after drop");
   }
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_NONBLOCK);
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_STARTED);
   retro_atomic_store_release_int(&st->pipe_stalled, 0);
   audio_driver_submit_width(st, 1.0f, &input, 8 * AUDIO_PIPE_CANON_CHANNELS,
         floating, false, false, true, AUDIO_PIPE_CANON_CHANNELS);
   CHECK(retro_atomic_load_acquire_int(&st->pipe_stalled), "partial-frame room must enter the bounded wait");
   CHECK(retro_spsc_read_avail(&st->pipe_ring) == (128 / bytes) * bytes,
         "blocking publish split a frame");

}

static const void *expected_packed;
static ssize_t packed_write(void *d, const void *buf, size_t size)
{
   CHECK(buf == expected_packed, "packed PCM was reinterleaved");
   return dev_write(d, buf, size);
}

static int16_t packed_lend[3 * 8];
static size_t packed_retried;

static size_t packed_begin(void *d, size_t size, void **region)
{
   (void)d;
   *region = packed_lend;
   return MIN(size, 3 * dev_channels * sizeof(int16_t));
}

static ssize_t packed_end(void *d, size_t size)
{
   (void)d;
   CHECK(size >= 3 && !memcmp(packed_lend, expected_packed, size), "packed lend contents");
   memset(packed_lend, 0, sizeof(packed_lend));
   return 3;
}

static ssize_t packed_retry(void *d, const void *buf, size_t size)
{
   (void)d;
   CHECK(buf == (const uint8_t*)expected_packed + 3, "packed retry offset");
   packed_retried += size;
   return (ssize_t)size;
}

static void check_packed_pcm_identity(void)
{
   static const struct { unsigned source, device; } routes[] = {
      { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD },
      { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1 },
      { AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1_SURROUND },
      { AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1 },
      { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND },
      { AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1 }
   };
   static audio_driver_t driver;
   audio_driver_state_t *st = &audio_driver_st;
   int16_t input[257 * 8], fronts[257 * 2], scratch[257 * 8];
   size_t i, pass;
   for (i = 0; i < ARRAY_SIZE(input); i++)
      input[i] = (int16_t)((int)(i * 997 % 65536) - 32768);
   for (pass = 0; pass < 2 * ARRAY_SIZE(routes); pass++)
   {
      unsigned ch = audio_layout_channels(routes[pass / 2].source);
      audio_upmix_t reference;
      CHECK(up(false, routes[pass / 2].device, false), "packed PCM stand-up");
      driver = scripted;
      driver.write = packed_write;
      st->current_audio = &driver;
      st->input = 48000;
      st->src_ratio_orig = st->src_ratio_curr = 1.0;
      if (pass & 1)
      {
         config_get_ptr()->bools.audio_fastpath_s16 = true;
         st->resampler_data_int16 = audio_driver_int16_resampler_new(st);
         st->resampler_int16_process = sinc_resampler_int16_process;
         st->resampler_int16_free = sinc_resampler_int16_free;
         st->resampler_int16_reset = sinc_resampler_int16_reset;
         snap_pause(false);
         CHECK(audio_driver_mixer_use_s16(false), "packed integer path unavailable");
      }
      reference = st->upmix;
      for (i = 0; i < 257; i++)
         memcpy(fronts + 2 * i, input + ch * i, 2 * sizeof(int16_t));
      if (ch > 4)
         audio_upmix_process_s16(&reference, scratch, fronts, 257);
      st->pause_hist_pos = AUDIO_PAUSE_HIST_FRAMES - 17;
      memset(st->multi_fold, 0xa5, sizeof(fronts));
      expected_packed = input;
      audio_driver_sample_batch_multi_int16(input, 257, ch, routes[pass / 2].source);
      CHECK(cap_frames == 257, "packed PCM frame count");
      CHECK(st->pause_hist_pos == 240 && st->pause_hist_fill == 257, "packed history cursor");
      for (i = 0; i < sizeof(fronts); i++)
         if (((uint8_t*)st->multi_fold)[i] != 0xa5)
         {
            CHECK(0, "packed PCM staged fronts");
            break;
         }
      for (i = 0; i < ARRAY_SIZE(fronts); i++)
      {
         size_t pos = (2 * (AUDIO_PAUSE_HIST_FRAMES - 17) + i) % (2 * AUDIO_PAUSE_HIST_FRAMES);
         CHECK(st->pause_hist[pos] == fronts[i] / 32768.0f, "packed PCM history");
      }
      CHECK(reference.lfe_state_q30 == st->upmix.lfe_state_q30, "packed PCM bass history");
      for (i = 0; i < cap_frames * ch; i++)
         if (cap[i] != input[i] / 32768.0f)
         {
            CHECK(0, "packed PCM mismatch at %u", (unsigned)i);
            break;
         }
      /* Reject the suffix in the middle of the second PCM sample. */
      driver.write_begin = packed_begin;
      driver.write_end = packed_end;
      driver.write = packed_retry;
      driver.lend_complete = false;
      packed_retried = 0;
      audio_driver_sample_batch_multi_int16(input, 257, ch, routes[pass / 2].source);
      CHECK(packed_retried == 257 * ch * sizeof(int16_t) - 3, "packed retry length");
      st->current_audio = &scripted;
   }
   expected_packed = NULL;
}

static void remapped_pcm_identity_case(void)
{
   enum { frames = 67 };
   static const struct { unsigned source, device; } routes[] = {
      { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1 },
      { AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 },
      { AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_QUAD },
      { AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_5POINT1 },
      { 0x407u, AUDIO_LAYOUT_5POINT1_SURROUND }
   };
   audio_driver_state_t *st = &audio_driver_st;
   int16_t input[frames * 8], fronts[frames * 2], extra[frames * 6];
   static audio_driver_t driver;
   float expected[frames * 8];
   size_t i, mode;
   for (i = 0; i < ARRAY_SIZE(input); i++)
      input[i] = (int16_t)((int)(i * 997 % 65536) - 32768);
   for (mode = 0; mode < ARRAY_SIZE(routes) * 4; mode++)
   {
      unsigned src = routes[mode / 4].source, dst = routes[mode / 4].device;
      unsigned ch = audio_layout_channels(src);
      bool floating = (mode & 1) != 0;
      bool canonical = (mode & 2) != 0;
      uint8_t *scratch;
      audio_upmix_t reference;
      for (i = 0; i < frames; i++)
      {
         memcpy(fronts + 2 * i, input + ch * i, 2 * sizeof(int16_t));
         memcpy(extra + (ch - 2) * i, input + ch * i + 2, (ch - 2) * sizeof(int16_t));
      }
      CHECK(up(false, dst, floating), "remap reference stand-up");
      st->extra.channels = ch - 2;
      st->extra.positions = src & ~AUDIO_LAYOUT_STEREO;
      st->extra.read_i = extra;
      st->extra.read_int16 = true;
      st->extra.out_frames = frames;
      audio_driver_write_frames(st, &scripted, fronts, frames, false, false);
      reference = st->upmix;
      CHECK(cap_frames == frames, "remap reference length");
      memcpy(expected, cap, frames * dev_channels * sizeof(float));
      CHECK(canonical ? pipe_up_layout(false, floating, dst) : up(false, dst, floating),
            "remap stand-up");
      driver = *st->current_audio;
      driver.write_begin = short_lend_begin;
      driver.write_end = short_lend_end;
      driver.lend_complete = true;
      st->current_audio = &driver;
      st->input = 48000;
      st->src_ratio_orig = st->src_ratio_curr = 1.0;
      scratch = canonical ? st->pipe_scratch : (uint8_t*)st->multi_fold;
      memset(scratch, 0xa5, sizeof(fronts));
      if (canonical)
      {
         int16_t wide[frames * AUDIO_PIPE_CANON_CHANNELS] = {0};
         unsigned bit, c = 0;
         st->pipe_float = false;
         st->pipe_frame_bytes = AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
         for (bit = 0; bit < AUDIO_PIPE_CANON_CHANNELS; bit++)
            if (src & (1u << bit))
            {
               for (i = 0; i < frames; i++)
                  wide[i * AUDIO_PIPE_CANON_CHANNELS + bit] = input[i * ch + c];
               c++;
            }
         audio_driver_pipeline_render(st, wide, frames, src, 0);
      }
      else
         audio_driver_sample_batch_multi_int16(input, frames, ch, src);
      CHECK(cap_frames == frames && !memcmp(cap, expected, frames * dev_channels * sizeof(float)),
            "remapped PCM output changed at mode %u", (unsigned)mode);
      CHECK(st->upmix.lfe_state == reference.lfe_state &&
            st->upmix.lfe_state_q30 == reference.lfe_state_q30, "remapped bass history");
      for (i = 0; i < sizeof(fronts); i++)
         if (scratch[i] != 0xa5)
         {
            CHECK(0, "remapped fronts staged at mode %u", (unsigned)mode);
            break;
         }
   }
}

static void check_muted_fronts(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   struct resampler_data src = {0};
   float wide[9 * 6], out[16];
   int16_t pcm[9 * 6];
   unsigned pass, i;
   CHECK(up(true, AUDIO_LAYOUT_STEREO, true), "muted fronts stand-up");
   for (i = 0; i < ARRAY_SIZE(wide); i++)
   {
      pcm[i] = (int16_t)(i * 1103 - 29000);
      wide[i] = pcm[i] / 32768.0f;
   }
   for (pass = 0; pass < 4; pass++)
   {
      bool sanitized;
      size_t frames;
      unsigned mute = pass < 2 ? 3 : 10;
      st->pause_mute_frames = mute;
      st->fade_in_frames = 2;
      for (i = 0; i < 16; i++)
         out[i] = 9.0f;
      frames = audio_driver_flush_produce(st, &src, pass & 1 ? NULL : wide,
            pass & 1 ? pcm : NULL, 6, 2.0f, 1, 8, out, true,
            AUDIO_FLAG_USE_FLOAT, &sanitized, NULL);
      CHECK(frames == 8, "muted fronts frame count");
      for (i = 0; i < 16 && i < mute * 2; i++)
         CHECK(out[i] == 9.0f, "muted front gathered");
      audio_driver_flush_finish(st, out, 8, sanitized, AUDIO_FLAG_USE_FLOAT);
      for (i = 0; i < 16; i++)
      {
         float v = wide[(1 + i / 2) * 6 + i % 2] * 2.0f;
         float expected = i < mute * 2 ? 0.0f : MAX(-1.0f, MIN(v, 1.0f));
         CHECK(out[i] == expected, "muted front output");
      }
      CHECK(!st->fade_in_frames && st->pause_mute_frames == (mute > 8 ? mute - 8 : 0),
            "muted front ramp timing");
   }
}

static void enable_integer_pcm(audio_driver_state_t *st)
{
   config_get_ptr()->bools.audio_fastpath_s16 = true;
   st->resampler_data_int16 = audio_driver_int16_resampler_new(st);
   st->resampler_int16_process = sinc_resampler_int16_process;
   st->resampler_int16_free = sinc_resampler_int16_free;
   st->resampler_int16_reset = sinc_resampler_int16_reset;
   snap_pause(false);
   CHECK(audio_driver_mixer_use_s16(false), "integer PCM unity unavailable");
}

static void check_wide_pcm_destination(void)
{
   static float synth[66];
   extern bool test_silent_synth;
   extern unsigned test_synth_renders;
   static const float gains[] = {1.0f, 0.75f, 2.0f, 0.0f};
   static audio_driver_t driver;
   audio_driver_state_t *st = &audio_driver_st;
   int16_t input[33 * 6], expected[66], scratch[66];
   unsigned i, pass;
   for (i = 0; i < ARRAY_SIZE(input); i++)
      input[i] = (int16_t)(i * 997 - 32768);
   for (pass = 0; pass < 4 * ARRAY_SIZE(gains); pass++)
   {
      struct audio_front_view view;
      float gain = gains[(pass / 2) % ARRAY_SIZE(gains)];
      CHECK(up(false, AUDIO_LAYOUT_STEREO, false), "PCM destination stand-up");
      enable_integer_pcm(st);
      driver = scripted;
      if (pass & 1)
      {
         driver.write_begin = short_lend_begin;
         driver.write_end = short_lend_end;
         driver.lend_complete = true;
      }
      st->current_audio = &driver;
      st->input = 48000;
      st->src_ratio_orig = st->src_ratio_curr = 1.0;
      st->volume_gain = gain;
      st->pause_mute_frames = 3;
      memset(scratch, 0xa5, sizeof(scratch));
      memset(st->output_samples_int16, 0x5a, sizeof(scratch));
      audio_driver_render_fronts(&view, scratch, input, 6);
      st->synth_buf = synth;
      test_silent_synth = pass >= 2 * ARRAY_SIZE(gains);
      test_synth_renders = 0;
      audio_driver_flush_view(st, 1.0f, scratch, 66, false, false, false, &view);
      CHECK(test_synth_renders == (unsigned)test_silent_synth, "silent synth render count");
      test_silent_synth = false;
      st->synth_buf = NULL;
      CHECK(cap_frames == 33, "PCM destination frame count");
      for (i = 0; i < 66; i++)
         expected[i] = i < 6 ? 0 : input[i / 2 * 6 + i % 2];
      audio_driver_gain_s16(expected, expected, 66, gain);
      for (i = 0; i < 66; i++)
      {
         CHECK(scratch[i] == (int16_t)0xa5a5, "PCM fronts staged");
         if (pass & 1)
            CHECK(st->output_samples_int16[i] == 0x5a5a, "PCM lend staged");
         if (cap_frames == 33)
            CHECK(cap[i] == expected[i] / 32768.0f, "PCM destination sample");
      }
   }
}

static void check_wide_pcm_unity(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   static const float gains[] = {1.0f, 0.75f, 2.0f};
   static audio_driver_t driver;
   int16_t input[257 * 6];
   size_t i, pass;
   for (i = 0; i < ARRAY_SIZE(input); i++)
      input[i] = (int16_t)((int)(i * 997 % 65536) - 32768);
   for (pass = 0; pass < 2 * ARRAY_SIZE(gains); pass++)
   {
      float gain = gains[pass / 2];
      CHECK(up(false, AUDIO_LAYOUT_5POINT1, true), "PCM unity stand-up");
      if (pass & 1)
         enable_integer_pcm(st);
      driver = scripted;
      driver.write_begin = short_lend_begin;
      driver.write_end = short_lend_end;
      driver.lend_complete = true;
      st->current_audio = &driver;
      st->input = 48000;
      st->src_ratio_orig = st->src_ratio_curr = 1.0;
      st->volume_gain = gain;
      memset(st->output_samples_buf, 0xa5, 257 * 2 * sizeof(float));
      memset(st->multi_fold, 0xa5, 257 * 2 * sizeof(int16_t));
      audio_driver_sample_batch_multi_int16(input, 257, 6, AUDIO_LAYOUT_5POINT1);
      CHECK(cap_frames == 257, "PCM unity frame count");
      if (gain == 1.0f)
      {
         audio_upmix_t reference;
         float front[257 * 2], surround[257 * 6];
         CHECK(audio_upmix_init(&reference, AUDIO_LAYOUT_5POINT1, 48000), "PCM bass reference");
         for (i = 0; i < ARRAY_SIZE(front); i++)
            front[i] = input[i / 2 * 6 + i % 2] / 32768.0f;
         audio_upmix_process(&reference, surround, front, 257);
         CHECK(st->upmix.lfe_state == reference.lfe_state && !st->upmix.lfe_state_q30,
               "PCM float lends changed bass history");
      }
      if (gain == 1.0f)
         for (i = 0; i < 257 * 2 * sizeof(float); i++)
            if (((uint8_t*)st->output_samples_buf)[i] != 0xa5)
            {
               CHECK(0, "packed PCM widened into stereo scratch");
               break;
            }
      for (i = 0; i < 257 * 2 * sizeof(int16_t); i++)
         if (((uint8_t*)st->multi_fold)[i] != 0xa5)
         {
            CHECK(0, "PCM unity staged fronts at gain %f", gain);
            break;
         }
      for (i = 0; i < cap_frames * 6; i++)
      {
         float v = input[i] / 32768.0f;
         if (i % 6 < 2) v *= gain;
         if (v > 1.0f) v = 1.0f;
         if (v < -1.0f) v = -1.0f;
         if (cap[i] != v)
         {
            CHECK(0, "PCM unity mismatch at %u, gain %f", (unsigned)i, gain);
            break;
         }
      }
   }
}

#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
static void check_wide_float_gain(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned (*saved)(float *, const float *, unsigned, float) = audio_driver_scale_clamp;
   float input[257 * 6], scaled[257 * 6], expected[512 * 6];
   static const unsigned counts[] = {257, 257, 63, 64, 65};
   unsigned (*saved_wide)(float *, const float *, unsigned) = audio_driver_wide_clamp;
   bool saved_gather = audio_driver_gather_avx2;
   bool saved_clamp = audio_clamp_simd_enabled;
   bool saved_upmix = audio_upmix_simd_enabled;
   size_t i, n, pass;
   for (i = 0; i < ARRAY_SIZE(input); i++)
   {
      input[i] = ((int)(i % 101) - 50) / 32.0f;
      scaled[i] = i % 6 < 2 ? input[i] * 0.75f : input[i];
   }
   for (pass = 0; pass < ARRAY_SIZE(counts); pass++)
   {
      unsigned frames = counts[pass];
      CHECK(up(true, AUDIO_LAYOUT_5POINT1, true), "float gain stand-up");
#if defined(__GNUC__) || defined(__clang__)
      if (pass >= 2 && __builtin_cpu_supports("avx2"))
      {
         audio_upmix_simd_enabled = true;
         audio_clamp_simd_enabled = true;
         audio_driver_gather_avx2 = true;
         audio_driver_wide_clamp = audio_driver_clamp_avx2;
      }
#endif
      if (pass)
      {
         st->input = 48000;
         st->src_ratio_orig = st->src_ratio_curr = 1.0;
      }
      st->volume_gain = 0.75f;
      audio_driver_scale_clamp = audio_driver_scale_clamp_sse2;
      memset(st->multi_fold, 0xa5, sizeof(float) * frames * 2);
      audio_driver_sample_batch_multi_float(input, frames, 6, AUDIO_LAYOUT_5POINT1);
      for (i = 0; i < sizeof(float) * frames * 2; i++)
         if (((uint8_t*)st->multi_fold)[i] != 0xa5)
         {
            CHECK(0, "wide float gain staged fronts (unity %u)", (unsigned)pass);
            break;
         }
      n = cap_frames;
      CHECK(n && n <= ARRAY_SIZE(expected) / 6, "float gain output size");
      if (!n || n > ARRAY_SIZE(expected) / 6) continue;
      memcpy(expected, cap, n * 6 * sizeof(float));
      /* Compare against a unity-gain batch with pre-scaled fronts. */
      CHECK(up(true, AUDIO_LAYOUT_5POINT1, true), "float gain reference");
      if (pass)
      {
         st->input = 48000;
         st->src_ratio_orig = st->src_ratio_curr = 1.0;
      }
      audio_driver_gather_avx2 = false;
      audio_driver_wide_clamp = NULL;
      audio_driver_scale_clamp = NULL;
      memset(st->multi_fold, 0xa5, sizeof(float) * frames * 2);
      memset(st->output_samples_buf, 0xa5, sizeof(float) * frames * 2);
      audio_driver_sample_batch_multi_float(scaled, frames, 6, AUDIO_LAYOUT_5POINT1);
      for (i = 0; i < sizeof(float) * frames * 2; i++)
         if (((uint8_t*)st->multi_fold)[i] != 0xa5 ||
               (pass && ((uint8_t*)st->output_samples_buf)[i] != 0xa5))
         {
            CHECK(0, "wide unity gain used redundant scratch (unity rate %u)", (unsigned)pass);
            break;
         }
      CHECK(n == cap_frames && !memcmp(cap, expected, n * 6 * sizeof(float)),
            "wide float gain changed samples at %u frames", frames);
   }
   audio_upmix_simd_enabled = saved_upmix;
   audio_clamp_simd_enabled = saved_clamp;
   audio_driver_gather_avx2 = saved_gather;
   audio_driver_wide_clamp = saved_wide;
   audio_driver_scale_clamp = saved;
}
#endif

static bool record_gate_drop(void) { return true; }
static void record_folded_playback_case(bool floating, uint32_t source_layout,
      uint32_t device_layout)
{
   const size_t frames = 4099;
   bool scaled = floating && source_layout == AUDIO_LAYOUT_5POINT1;
   unsigned channels = audio_layout_channels(source_layout);
   size_t i;
   audio_driver_state_t *st = &audio_driver_st;
   recording_state_t *rs = recording_state_get_ptr();
   int16_t *input = (int16_t*)malloc(frames * channels * sizeof(int16_t));
   float *input_f = (float*)malloc(frames * channels * sizeof(float));
   CHECK(input && input_f, "record fold allocation");
   if (!input || !input_f) goto end;
   CHECK(up(floating, device_layout, false), "record fold stand-up");
   if (scaled) st->volume_gain = 0.5f;
   free(rec_cap); rec_cap = NULL; rec_cap_frames = rec_frames = 0;
   rs->driver = &rec_driver; rs->data = rs; rs->layout = source_layout;
   rs->channels = rec_channels = channels;
   for (i = 0; i < frames * channels; i++)
   {
      input[i] = (int16_t)((int)(i * 37 % 20000) - 10000);
      input_f[i] = input[i] / 32768.0f;
   }
   memset(st->multi_fold, 0xa5, st->multi_fold_frames * 2 * sizeof(float));
   if (floating)
   {
      audio_driver_sample_batch_multi_float(input_f, frames, channels, source_layout);
      convert_float_to_s16(input, input_f, frames * channels);
   }
   else
      audio_driver_sample_batch_multi_int16(input, frames, channels, source_layout);
   if (channels == 6 && device_layout == AUDIO_LAYOUT_5POINT1)
      for (i = 0; i < st->multi_fold_frames * 2 * sizeof(float); i++)
         if (((uint8_t*)st->multi_fold)[i] != 0xa5)
         {
            CHECK(0, "classic fronts staged before float resampling");
            break;
         }
   CHECK(rec_frames == frames, "record fold lost or duplicated frames");
   if (rec_frames == frames)
      CHECK(!memcmp(rec_cap, input, frames * channels * sizeof(int16_t)),
            "record fold replaced original channels with playback's mix");
   CHECK(st->record_source == NULL, "record fold retained a stack borrow");
   if (floating)
   {
      st->float_gate = record_gate_drop;
      audio_driver_sample_batch_multi_float(input_f, frames, channels, source_layout);
      CHECK(rec_frames == frames && st->record_source == NULL,
            "record fold bypassed the float gate or retained its borrow");
      st->float_gate = NULL;
   }
   rs->driver = NULL; rs->data = NULL;
   /* Recording must leave the entire source available for playback. */
   if (device_layout == AUDIO_LAYOUT_5POINT1 && channels == 6)
   {
      size_t recorded_frames = cap_frames;
      size_t bytes = recorded_frames * dev_channels * sizeof(*cap);
      float *recorded = (float*)malloc(bytes);
      CHECK(recorded && recorded_frames, "no playback while recording");
      if (recorded && recorded_frames)
      {
         memcpy(recorded, cap, bytes);
         CHECK(up(floating, device_layout, false), "playback reference stand-up");
         if (scaled) st->volume_gain = 0.5f;
         if (floating)
            audio_driver_sample_batch_multi_float(input_f, frames, channels, source_layout);
         else
            audio_driver_sample_batch_multi_int16(input, frames, channels, source_layout);
         CHECK(cap_frames == recorded_frames && !memcmp(recorded, cap, bytes),
               "recording changed surround playback (float %d, layout %x)", floating, source_layout);
      }
      free(recorded);
   }
end:
   free(input_f); free(input);
}

static void record_stereo_entry_case(unsigned kind, uint32_t layout)
{
   size_t frames = kind ? 2053 : 1024, offset = kind ? 14 : 0, i;
   audio_driver_state_t *st = &audio_driver_st;
   recording_state_t *rs = recording_state_get_ptr();
   int16_t *input = (int16_t*)malloc((frames * 2 + offset) * sizeof(int16_t));
   float *input_f = (float*)malloc((frames * 2 + offset) * sizeof(float));
   int16_t *narrow = (int16_t*)malloc(frames * 2 * sizeof(int16_t));
   int16_t *expected = (int16_t*)malloc(frames * 8 * sizeof(int16_t));
   CHECK(input && input_f && narrow && expected, "record entry buffers");
   if (!input || !input_f || !narrow || !expected) goto end;
   CHECK(up(kind == 2, AUDIO_LAYOUT_STEREO, true), "record entry stand-up");
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_ACTIVE);
   free(rec_cap); rec_cap = NULL; rec_cap_frames = rec_frames = 0;
   rs->driver = &rec_driver; rs->data = rs; rs->layout = layout;
   rs->channels = rec_channels = audio_layout_channels(layout);
   for (i = 0; i < frames * 2 + offset; i++)
   {
      input[i] = (int16_t)((int)(i * 7919 % 65536) - 32768);
      input_f[i] = input[i] / 16384.0f;
   }
   if (kind == 2) convert_float_to_s16(narrow, input_f + offset, frames * 2);
   else memcpy(narrow, input + offset, frames * 2 * sizeof(int16_t));
   audio_layout_remap_s16(expected, layout, narrow, AUDIO_LAYOUT_STEREO, frames);
   if (!kind)
   {
      st->sample_accum = input; st->data_ptr = frames * 2;
      audio_driver_sample_accum_flush(st);
      CHECK(st->data_ptr == 0, "accumulator was not emptied");
      st->sample_accum = NULL;
   }
   else
   {
      st->rewind_buf = input; st->rewind_buf_f = kind == 2 ? input_f : NULL;
      st->rewind_ptr = offset; st->rewind_size = frames * 2 + offset;
      audio_driver_frame_is_reverse();
      st->rewind_buf = NULL; st->rewind_buf_f = NULL;
      st->rewind_ptr = st->rewind_size = 0;
   }
   CHECK(rec_frames == frames, "record entry lost frames");
   if (rec_frames == frames)
      CHECK(!memcmp(rec_cap, expected, frames * rec_channels * sizeof(int16_t)),
            "record entry did not map stereo to the recorder layout");
   CHECK(st->record_remap_frames == HARNESS_REMAP_INT16S, "record entry grew its staging");
   rs->driver = NULL; rs->data = NULL;
end:
   free(expected); free(narrow); free(input_f); free(input);
}

static void wide_wrap_case(bool floating)
{
   const size_t frames = 512;
   union { float f[512 * AUDIO_PIPE_CANON_CHANNELS]; int16_t i[512 * AUDIO_PIPE_CANON_CHANNELS]; } input;
   audio_driver_state_t *st = &audio_driver_st;
   float *reference = NULL;
   size_t reference_frames = 0, f, c, sample = floating ? sizeof(float) : sizeof(int16_t);
   unsigned wrap;
   for (f = 0; f < frames; f++)
      for (c = 0; c < AUDIO_PIPE_CANON_CHANNELS; c++)
      {
         int16_t v = c < 6 ? (int16_t)((int)((f * 97 + c * 7919) % 30000) - 15000) : 0;
         if (floating) input.f[f * AUDIO_PIPE_CANON_CHANNELS + c] = v / 32768.0f;
         else input.i[f * AUDIO_PIPE_CANON_CHANNELS + c] = v;
      }
   for (wrap = 0; wrap < 2; wrap++)
   {
      bool ready = pipe_up(floating, floating);
      CHECK(ready, "wide wrap stand-up");
      if (!ready) { free(reference); return; }
      if (wrap)
      {
         size_t start = st->pipe_ring.capacity - 2 * sample;
         retro_atomic_size_init(&st->pipe_ring.head, start);
         retro_atomic_size_init(&st->pipe_ring.tail, start);
         st->pipe_ring.cached_head = st->pipe_ring.cached_tail = start;
      }
      CHECK(audio_pipeline_layout_publish(&st->pipe_layouts,
               retro_atomic_load_relaxed_size(&st->pipe_ring.head), AUDIO_LAYOUT_5POINT1),
            "wide wrap layout publish");
      CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, frames, st->pipe_frame_bytes) == frames,
            "wide wrap input publish");
      audio_driver_pipeline_consume(st);
      CHECK(retro_spsc_read_avail(&st->pipe_ring) == 0, "wide wrap did not release the input");
      CHECK(cap_frames > 0, "wide wrap produced no device output");
      if (!wrap)
      {
         reference_frames = cap_frames;
         reference = (float*)malloc(cap_frames * 6 * sizeof(float));
         CHECK(reference != NULL, "wide wrap reference allocation");
         if (reference) memcpy(reference, cap, cap_frames * 6 * sizeof(float));
      }
      else
      {
         CHECK(cap_frames == reference_frames, "wrapped output frame count changed");
         if (reference && cap_frames == reference_frames)
            CHECK(!memcmp(reference, cap, cap_frames * 6 * sizeof(float)),
                  "contiguous and wrapped device output differs");
      }
   }
   free(reference);
}

static void layout_epoch_case(bool floating, bool wrapped)
{
   static const unsigned layouts[] = { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_STEREO,
      AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_5POINT1 };
   union { float f[128 * 8]; int16_t i[128 * 8]; } input;
   audio_driver_state_t *st = &audio_driver_st;
   float *reference = NULL;
   size_t reference_frames = 0, f;
   unsigned queued, block;
   for (queued = 0; queued < 2; queued++)
   {
      bool ready = pipe_up(floating, floating);
      CHECK(ready, "layout epoch stand-up");
      if (!ready) { free(reference); return; }
      if (wrapped)
      {
         size_t start = st->pipe_ring.capacity - st->pipe_frame_bytes * 64;
         retro_atomic_size_init(&st->pipe_ring.head, start);
         retro_atomic_size_init(&st->pipe_ring.tail, start);
         st->pipe_ring.cached_head = st->pipe_ring.cached_tail = start;
      }
      for (block = 0; block < 4; block++)
      {
         unsigned channels = audio_layout_channels(layouts[block]);
         for (f = 0; f < 128 * channels; f++)
         {
            int16_t v = (int16_t)((int)((f * 97 + block * 7919) % 30000) - 15000);
            if (floating) input.f[f] = v / 32768.0f;
            else input.i[f] = v;
         }
         if (channels == 2)
            audio_driver_submit(st, 1.0f, &input, 256, floating, false, false, true);
         else
            CHECK(audio_driver_multi_pipe(st, &input, 128, channels, layouts[block], floating),
                  "layout epoch input publish");
         if (!queued) audio_driver_pipeline_consume(st);
      }
      /* A bounded loop also catches a stranded boundary without hanging. */
      for (block = 0; block < 8 && retro_spsc_read_avail(&st->pipe_ring); block++)
         audio_driver_pipeline_consume(st);
      CHECK(!retro_spsc_read_avail(&st->pipe_ring), "layout epoch input stranded");
      CHECK(cap_frames > 0, "layout epoch has no device output");
      if (!queued)
      {
         reference_frames = cap_frames;
         reference = (float*)malloc(cap_frames * 6 * sizeof(float));
         CHECK(reference != NULL, "layout epoch reference allocation");
         if (reference) memcpy(reference, cap, cap_frames * 6 * sizeof(float));
      }
      else
      {
         CHECK(cap_frames == reference_frames, "layout epoch frame count differs");
         if (reference && cap_frames == reference_frames)
            CHECK(!memcmp(reference, cap, cap_frames * 6 * sizeof(float)),
                  "queued layout changes reinterpret old samples");
      }
   }
   free(reference);
}

static size_t epoch_underrun(void *data) { (void)data; return 1; }

static void layout_epoch_pressure_case(bool floating)
{
   audio_driver_state_t *st = &audio_driver_st;
   union { float f[11]; int16_t i[11]; } input;
   size_t held;
   unsigned i;
   bool sync = config_get_ptr()->bools.audio_sync;
   bool ready = pipe_up(floating, floating);
   CHECK(ready, "epoch pressure stand-up");
   if (!ready) return;
   memset(&input, 0, sizeof(input));
   for (i = 0; i < AUDIO_PIPELINE_LAYOUT_CAPACITY; i++)
   {
      st->pipe_layout = i & 1 ? AUDIO_LAYOUT_7POINT1 : AUDIO_LAYOUT_5POINT1;
      audio_driver_submit_width(st, 1.0f, &input, 11, floating, false, false, true, 11);
   }
   held = retro_spsc_read_avail(&st->pipe_ring);
   CHECK(held == AUDIO_PIPELINE_LAYOUT_CAPACITY * st->pipe_frame_bytes,
         "epoch pressure did not fill metadata");
   st->pipe_layout = AUDIO_LAYOUT_STEREO;
   {
      bool speedup = config_get_ptr()->bools.audio_fastforward_speedup;
      config_get_ptr()->bools.audio_fastforward_speedup = true;
      audio_driver_publish_runloop();
      audio_driver_submit_width(st, 1.0f, &input, 11, floating, false, true, true, 11);
      config_get_ptr()->bools.audio_fastforward_speedup = speedup;
      audio_driver_publish_runloop();
      CHECK(st->pipe_ff_frames == 1, "metadata pressure skipped source cadence accounting");
      audio_driver_frame_end();
      CHECK(st->last_flush_time > 0 && !st->pipe_ff_frames,
            "frame end did not measure source dropped by metadata pressure");
   }
   CHECK(retro_spsc_read_avail(&st->pipe_ring) == held,
         "unlabelled frame entered a full metadata queue");
   st->pipe_priming = true;
   audio_driver_pipeline_consume(st);
   CHECK(!st->pipe_priming && retro_spsc_read_avail(&st->pipe_ring) < held,
         "full metadata deadlocked startup priming");
   snap_pause(true);
   for (i = 0; i < AUDIO_PIPELINE_LAYOUT_CAPACITY && retro_spsc_read_avail(&st->pipe_ring); i++)
      audio_driver_pipeline_consume(st);
   CHECK(!retro_spsc_read_avail(&st->pipe_ring), "pause did not drain epoch audio");
   /* Underrun discard crosses all outstanding boundaries and releases space. */
   snap_pause(false);
   audio_driver_submit_width(st, 1.0f, &input, 11, floating, false, false, true, 11);
   st->pipe_layout = AUDIO_LAYOUT_5POINT1;
   audio_driver_submit_width(st, 1.0f, &input, 11, floating, false, false, true, 11);
   scripted_threaded.underruns = epoch_underrun;
   st->buffer_size = 0;
   config_get_ptr()->bools.audio_sync = false;
   snap_pause(false);
   cap_frames = 0;
   audio_driver_pipeline_consume(st);
   CHECK(!retro_spsc_read_avail(&st->pipe_ring) && !cap_frames,
         "underrun discard replayed stale scratch");
   CHECK(st->pipe_layouts.current_layout == AUDIO_LAYOUT_5POINT1,
         "discard did not retire layout boundaries");
   config_get_ptr()->bools.audio_sync = sync;
   snap_pause(false);
}

static unsigned short_calls;
static unsigned short_wait_calls;
static bool short_zero, short_no_room, short_fail;
static ssize_t short_device_write(void *data, const void *buffer, size_t bytes)
{
   size_t limit = 31 * dev_channels * (dev_float ? sizeof(float) : sizeof(int16_t));
   short_calls++;
   if (short_fail) return -1;
   if (short_zero) return 0;
   if (bytes > limit) bytes = limit;
   return dev_write(data, buffer, bytes);
}

static size_t short_device_wait(void *data, size_t bytes)
{
   size_t limit = 17 * dev_channels * (dev_float ? sizeof(float) : sizeof(int16_t));
   (void)data;
   short_wait_calls++;
   if (short_no_room) return 0;
   return bytes < limit ? bytes : limit;
}

static void pending_identity_case(bool wide)
{
   audio_driver_state_t *st = &audio_driver_st;
   int16_t input[64 * AUDIO_PIPE_CANON_CHANNELS], expected[64 * 2];
   unsigned f, channels = wide ? AUDIO_PIPE_CANON_CHANNELS : 2;
   CHECK(pipe_up(false, false), "identity retry stand-up");
   st->src_ratio_orig = st->src_ratio_curr = 1.0;
   dev_layout = st->out_layout = AUDIO_LAYOUT_STEREO;
   dev_channels = st->out_channels = 2;
   st->pipe_channels = channels;
   st->pipe_frame_bytes = channels * sizeof(int16_t);
   scripted_threaded.write = short_device_write;
   scripted_threaded.wait_writable = short_device_wait;
   short_zero = short_no_room = short_fail = false;
   memset(input, 0, sizeof(input));
   for (f = 0; f < 64; f++)
   {
      input[f * channels] = expected[2 * f] = (int16_t)(f * 97);
      input[f * channels + 1] = expected[2 * f + 1] = (int16_t)(-53 * (int)f);
   }
   audio_driver_pipeline_render(st, input, 64, AUDIO_LAYOUT_STEREO, 0);
   CHECK(st->pipe_pending == st->pipe_scratch + (wide ? 31 * 4 : 0)
         && st->pipe_pending_bytes == 33 * 4, "identity retry tail location");
   memset(input, 0x5a, sizeof(input));
   if (st->pipe_pending_bytes == 33 * 4)
      CHECK(!memcmp(st->pipe_pending, expected + 62, 33 * 4), "retained identity samples");
   audio_driver_pipeline_retry(st);
   audio_driver_pipeline_retry(st);
   CHECK(!st->pipe_pending_bytes && cap_frames == 64, "identity retry frame count");
   if (cap_frames == 64)
      for (f = 0; f < 128; f++)
         CHECK(cap[f] == expected[f] / 32768.0f, "identity retry sample order");
#ifdef HAVE_MENU
   if (!wide)
   {
      memset(st->pipe_scratch, 0x5a, 64 * 4);
      audio_driver_pipeline_render(st, audio_menu_silence_int16, 64,
            AUDIO_LAYOUT_STEREO, 0);
      CHECK(st->pipe_pending == (const uint8_t*)(audio_menu_silence_int16 + 62)
            && st->pipe_pending_bytes == 33 * 4, "menu retry borrows static silence");
      audio_driver_pipeline_retry(st);
      audio_driver_pipeline_retry(st);
      CHECK(!st->pipe_pending_bytes && cap_frames == 128, "menu retry frame count");
      for (f = 0; f < 64 * 4; f++)
         CHECK(st->pipe_scratch[f] == 0x5a, "menu retry staged silence");
      if (cap_frames == 128)
         for (f = 128; f < 256; f++)
            CHECK(cap[f] == 0.0f, "menu retry silence changed");
   }
#endif
}

static ssize_t canonical_byte_retry(void *d, const void *buf, size_t size)
{
   (void)d;
   CHECK(size == 5 * dev_channels * sizeof(int16_t) - 3 &&
         !memcmp(buf, (const uint8_t*)expected_packed + 3, size),
         "canonical retry lost a partial sample");
   return (ssize_t)size;
}

#ifdef __SSE2__
static void discrete_pack_case(void)
{
   static const uint32_t layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   static audio_driver_state_t st;
   uint64_t features = cpu_features_get();
   unsigned saved = dev_channels, l, pass, i, n;
   float front[40], extras[20 * 11], wide[20 * 8];
   int16_t pcm[20 * 11], expected[20 * 8], actual[20 * 8];
   audio_stage_upmix_src_t u = {0};
   audio_driver_t driver = {0};
   struct audio_record_source core = {0};
   if (!(features & RETRO_SIMD_SSE2))
      return;
   driver.write_begin = packed_begin;
   driver.write_end = packed_end;
   driver.write = canonical_byte_retry;
   u.floating = u.merge = true;
   u.in = front;
   u.front_stride = 2;
   st.upmix_buf = wide;
   st.upmix_i16 = actual;
   st.upmix_frames = 20;
   for (i = 0; i < ARRAY_SIZE(extras); i++)
   {
      pcm[i] = (int16_t)(i * 7919);
      extras[i] = pcm[i] / 26000.0f;
      if (i < ARRAY_SIZE(front))
         front[i] = extras[i];
   }
   front[2] = 0.5f / 32768;
   front[3] = -0.5f / 32768;
   extras[3] = NAN;
   extras[4] = INFINITY;
   for (l = 0; l < ARRAY_SIZE(layouts); l++)
   {
      dev_channels = st.out_channels = audio_layout_channels(layouts[l]);
      st.out_layout = core.layout = layouts[l];
      st.extra.positions = core.layout & ~AUDIO_LAYOUT_STEREO;
      st.extra.channels = dev_channels - 2;
      audio_upmix_init(&st.upmix, core.layout, 48000);
      for (pass = 0; pass < 12; pass++)
      {
         audio_upmix_init_simd(pass < 6 ? RETRO_SIMD_SSE2 : features);
         if (pass == 0 || pass == 6)
         {
            unsigned last = dev_channels == 4 || core.layout == AUDIO_LAYOUT_5POINT1 ? 4 : 9;
            core.data = pcm;
            audio_upmix_init_simd(pass ? features : 0);
            for (n = 0; n <= 17; n++)
            {
               actual[n * dev_channels] = 123;
               audio_stage_canonical_s16(&st, actual, 1, n, &core);
               CHECK(actual[n * dev_channels] == 123, "canonical output boundary");
               for (i = 0; i < n * dev_channels; i++)
               {
                  unsigned slot = i % dev_channels;
                  if (slot >= dev_channels - 2)
                     slot += last - (dev_channels - 2);
                  CHECK(actual[i] == pcm[(1 + i / dev_channels) * 11 + slot],
                        "canonical device order");
               }
            }
            audio_upmix_init_simd(pass ? features : RETRO_SIMD_SSE2);
         }
         st.extra.read_int16 = (pass & 1) != 0;
         st.extra.read_i = pcm;
         st.extra.read_f = extras;
         core.borrow_extras = pass % 6 >= 2;
         core.channels = pass % 6 >= 4 ? 11 : dev_channels;
         core.floating = !st.extra.read_int16;
         core.data = core.floating ? (const void*)extras : (const void*)pcm;
         st.extra.render_source = core.borrow_extras ? &core : NULL;
         for (n = 1; n <= 17; n++)
         {
            float bass;
            st.upmix.lfe_state = 0.25f;
            audio_stage_upmix_f32_s16(&st, expected, 1, n, &u);
            bass = st.upmix.lfe_state;
            st.upmix.lfe_state = 0.25f;
            actual[n * dev_channels] = 123;
            audio_stage_pack_discrete(&st, actual, 1, n, &u);
            CHECK(!memcmp(actual, expected, n * dev_channels * sizeof(*actual))
                  && actual[n * dev_channels] == 123 && st.upmix.lfe_state == bass,
                  "direct surround samples and bass");
         }
         {
            size_t bytes = 5 * dev_channels * sizeof(*actual);
            float bass;
            st.upmix.lfe_state = 0.25f;
            audio_stage_upmix_f32_s16(&st, expected, 0, 5, &u);
            bass = st.upmix.lfe_state;
            st.upmix.lfe_state = 0.25f;
            st.extra.out_frames = 5;
            wide[0] = 42.0f;
            expected_packed = expected;
            CHECK(audio_driver_write_frames(&st, &driver, front, 5, true, false)
                     == (ssize_t)bytes && wide[0] == 42.0f && st.upmix.lfe_state == bass,
                  "direct surround retry repeated bass or staged float");
            expected_packed = NULL;
         }
      }
   }
   dev_channels = saved;
   audio_upmix_init_simd(features);
}
#endif

static ssize_t canonical_short_end(void *d, size_t size)
{
   size_t fb = dev_channels * sizeof(int16_t);
   ssize_t accepted = dev_write(d, packed_lend, cap_frames ? MIN(size, fb) : size);
   memset(packed_lend, 0, sizeof(packed_lend));
   return accepted;
}

static void pending_surround_pair_case(bool floating, bool float_device, uint32_t layout, uint32_t device)
{
   audio_driver_state_t *st = &audio_driver_st;
   union { float f[65 * 11]; int16_t i[65 * 11]; } input;
   unsigned f, c, channels = audio_layout_channels(layout);
   if (!pipe_up_layout(floating, float_device, device))
   {
      CHECK(false, "surround pair retry stand-up");
      return;
   }
   st->src_ratio_orig = st->src_ratio_curr = 1.0;
   st->pipe_float = floating;
   st->pipe_frame_bytes = 11 * (floating ? sizeof(float) : sizeof(int16_t));
   memset(st->output_samples_buf, 0xa5, 65 * 2 * sizeof(float));
   scripted_threaded.write = short_device_write;
   scripted_threaded.wait_writable = short_device_wait;
   if (!float_device)
   {
      scripted_threaded.write_begin = packed_begin;
      scripted_threaded.write_end = canonical_short_end;
      memset(st->upmix_i16, 0xa5, 65 * channels * sizeof(int16_t));
      scripted_threaded.lend_complete = false;
      scripted_threaded.lend_tail_readable = false;
   }
   short_zero = short_no_room = short_fail = false;
   for (f = 0; f < 65 * 11; f++)
   {
      if (floating) input.f[f] = (f + 1) / 32768.0f;
      else input.i[f] = (int16_t)(f + 1);
   }
   if (!float_device)
   {
      struct audio_record_source core = {0};
      audio_driver_t driver = scripted_threaded;
      int16_t expected[5 * 8], scratch[5 * 8];
      size_t fb = channels * sizeof(int16_t);
      core.data = input.i;
      core.layout = layout;
      driver.write_end = packed_end;
      driver.write = canonical_byte_retry;
      audio_stage_canonical_s16(st, expected, 0, 5, &core);
      expected_packed = expected;
      memset(scratch, 0xa5, sizeof(scratch));
      CHECK(audio_driver_stage_write(st, &driver, audio_stage_canonical_s16,
            &core, 5, fb, (uint8_t*)scratch, false) == (ssize_t)(5 * fb),
            "canonical byte retry length");
      expected_packed = NULL;
   }
   memset(st->pipe_scratch, 0xa5, 65 * 2 * sizeof(int16_t));
   audio_driver_pipeline_render(st, &input, 65, layout, 0);
   if (!floating)
      for (f = 0; f < 65 * 2 * sizeof(int16_t); f++)
         if (st->pipe_scratch[f] != 0xa5)
         {
            CHECK(0, "canonical PCM staged stereo fronts");
            break;
         }
   CHECK(!st->extra.render_source && (channels == 4 || (!st->extra.in_i && !st->extra.in_f)),
         "surround pair retained or packed the source");
   if (!floating && float_device)
      for (f = 0; f < 65 * 2 * sizeof(float); f++)
         if (((uint8_t*)st->output_samples_buf)[f] != 0xa5)
         {
            CHECK(0, "canonical PCM widened into stereo scratch");
            break;
         }
   /* The first three-frame lend and one frame of the second succeeded.
    * Only the rejected suffix belongs in owned retry storage. */
   if (!float_device)
      for (f = 0; f < 4 * channels * sizeof(int16_t); f++)
         if (((uint8_t*)st->upmix_i16)[f] != 0xa5)
         {
            CHECK(0, "canonical PCM copied committed frames");
            break;
         }
   CHECK(st->pipe_pending_bytes != 0, "surround pair missed partial write");
   memset(&input, 0, sizeof(input));
   for (f = 0; f < 8 && st->pipe_pending_bytes; f++)
      audio_driver_pipeline_retry(st);
   CHECK(!st->pipe_pending_bytes && cap_frames == 65, "surround pair retry length");
   if (cap_frames == 65)
      for (f = 0; f < 65; f++)
         for (c = 0; c < channels; c++)
         {
            unsigned slot = c;
            if (c >= channels - 2)
               slot = (channels == 4 || layout == AUDIO_LAYOUT_5POINT1 ? 4 : 9) + c - (channels - 2);
            CHECK(cap[f * channels + c] == (f * 11 + slot + 1) / 32768.0f,
                  "surround pair canonical channel order");
         }
}

static void pending_output_case(bool floating, bool stereo)
{
   union { float f[512 * 6]; int16_t i[512 * 6]; } input;
   audio_driver_state_t *st = &audio_driver_st;
   float *reference = NULL;
   size_t reference_frames = 0, f;
   unsigned partial, block, pass;
   for (f = 0; f < 512 * 6; f++)
   {
      int16_t v = (int16_t)((int)((f * 7919) % 30000) - 15000);
      if (floating) input.f[f] = v / 32768.0f;
      else input.i[f] = v;
   }
   for (partial = 0; partial < 2; partial++)
   {
      bool ready = pipe_up(floating, floating);
      CHECK(ready, "pending output stand-up");
      if (!ready) { free(reference); return; }
      if (stereo)
      {
         dev_layout = st->out_layout = AUDIO_LAYOUT_STEREO;
         dev_channels = st->out_channels = 2;
      }
      if (partial)
      {
         scripted_threaded.write = short_device_write;
         scripted_threaded.wait_writable = short_device_wait;
      }
      short_calls = 0;
      short_zero = short_no_room = short_fail = false;
      for (block = 0; block < 2; block++)
      {
         CHECK(audio_driver_multi_pipe(st, &input, 512, 6, AUDIO_LAYOUT_5POINT1, floating),
               "pending source publish");
         /* Finish old output before touching newly published source. */
         for (pass = 0; pass < 128 && st->pipe_pending_bytes; pass++)
         {
            size_t held = retro_spsc_read_avail(&st->pipe_ring);
            audio_driver_pipeline_consume(st);
            CHECK(retro_spsc_read_avail(&st->pipe_ring) == held,
                  "pending output let SRC overwrite owned scratch");
         }
         CHECK(!st->pipe_pending_bytes, "pending output did not progress");
         if (partial && block == 0)
         {
            size_t held = retro_spsc_read_avail(&st->pipe_ring);
            short_no_room = true;
            AUDIO_FLAGS_SET(st, AUDIO_FLAG_NONBLOCK);
            retry_parks = 0;
            tracked_retry_event = &st->pipe_data;
            audio_driver_pipeline_consume(st);
            tracked_retry_event = NULL;
            CHECK(retry_parks == 1 && retro_spsc_read_avail(&st->pipe_ring) == held,
                  "first nonblocking pass spun or consumed unwritable source");
            AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_NONBLOCK);
            short_no_room = false;
         }
         audio_driver_pipeline_consume(st);
         CHECK(!st->extra.render_source, "consumer retained a released ring span");
         if (!stereo)
            CHECK(!st->extra.in_i && !st->extra.in_f, "canonical 5.1 packed its input");
         if (partial)
         {
            const uint8_t *pointer = st->pipe_pending;
            size_t bytes = st->pipe_pending_bytes;
            uint8_t *saved = (uint8_t*)malloc(bytes);
            CHECK(bytes > 0 && saved != NULL, "short write was not retained");
            if (saved && bytes) memcpy(saved, pointer, bytes);
            short_no_room = true;
            AUDIO_FLAGS_SET(st, AUDIO_FLAG_NONBLOCK);
            tracked_retry_event = &st->pipe_data;
            retry_parks = 0;
            retro_atomic_store_release_int(&st->pipe_wake, 1);
            audio_driver_pipeline_consume(st);
            CHECK(!retry_parks && !retro_atomic_load_acquire_int(&st->pipe_wake),
                  "pending retry did not yield to a control wake");
            audio_driver_pipeline_consume(st);
            CHECK(retry_parks == 1, "pending retry spun on zero nonblocking readiness");
            tracked_retry_event = NULL;
            AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_NONBLOCK);
            short_no_room = false;
            CHECK(st->pipe_pending == pointer && st->pipe_pending_bytes == bytes,
                  "unwritable device changed pending ownership");
            short_zero = true;
            audio_driver_pipeline_consume(st);
            short_zero = false;
            CHECK(st->pipe_pending == pointer && st->pipe_pending_bytes == bytes,
                  "zero write changed output ownership");
            if (saved && bytes) CHECK(!memcmp(saved, pointer, bytes), "zero write changed pending samples");
            free(saved);
         }
      }
      for (pass = 0; pass < 128 && st->pipe_pending_bytes; pass++)
         audio_driver_pipeline_consume(st);
      CHECK(!st->pipe_pending_bytes && !retro_spsc_read_avail(&st->pipe_ring),
            "pending output stranded at end of input");
      CHECK(st->sink_accepted == cap_frames, "retry accounting lost or duplicated frames");
      if (!partial)
      {
         reference_frames = cap_frames;
         reference = (float*)malloc(cap_frames * dev_channels * sizeof(float));
         CHECK(reference != NULL, "pending output reference allocation");
         if (reference) memcpy(reference, cap, cap_frames * dev_channels * sizeof(float));
      }
      else
      {
         CHECK(short_calls > 2, "short write retries were not exercised");
         CHECK(cap_frames == reference_frames, "short write output frame count differs");
         if (reference && cap_frames == reference_frames)
            CHECK(!memcmp(reference, cap, cap_frames * dev_channels * sizeof(float)),
                  "short writes changed native device samples");
      }
   }
   free(reference);
}

static void pending_lifecycle_case(bool floating)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned scenario;
   bool sync = config_get_ptr()->bools.audio_sync;
   for (scenario = 0; scenario < 4; scenario++)
   {
      bool ready = pipe_up(floating, floating);
      CHECK(ready, "pending lifecycle stand-up");
      if (!ready) return;
      scripted_threaded.write = short_device_write;
      short_zero = true;
      short_no_room = short_fail = false;
      memset(st->output_samples_buf, 0, 64 * 6 * sizeof(float));
      {
         ssize_t written = audio_driver_write_frames(st, st->current_audio,
               st->output_samples_buf, 64, floating, false);
         CHECK(written == 0, "pending lifecycle setup write");
         audio_driver_retain_output(st, st->output_samples_buf, 64, written);
      }
      CHECK(st->pipe_pending_bytes > 0, "pending lifecycle setup ownership");
      short_zero = false;
      if (scenario == 0)
         snap_pause(true);
      else if (scenario == 1)
         short_fail = true;
      else if (scenario == 2)
      {
         config_get_ptr()->bools.audio_sync = false;
         snap_pause(false);
         scripted_threaded.underruns = epoch_underrun;
      }
      else
      {
         CHECK(audio_driver_stop(), "pending stop failed");
         CHECK(!st->pipe_pending && !st->pipe_pending_bytes, "stop retained stale output");
         continue;
      }
      audio_driver_pipeline_consume(st);
      CHECK(!st->pipe_pending && !st->pipe_pending_bytes, "pending output survived discontinuity");
      CHECK(!cap_frames, "stale pending output reached device");
   }
   short_fail = false;
   config_get_ptr()->bools.audio_sync = sync;
}

static void stereo_widen_blocks_case(void)
{
   static const unsigned counts[] = {255, 256, 257, 512, 515, 800};
   static int16_t input[2 * 800 + 1];
   static float output[800 * AUDIO_PIPE_CANON_CHANNELS + 2];
   unsigned i, n, f, c;
   for (i = 0; i < 1600; i++)
      input[i + 1] = (int16_t)(i * 9193u);
   for (n = 0; n < ARRAY_SIZE(counts); n++)
   {
      unsigned frames = counts[n];
      for (i = 0; i < ARRAY_SIZE(output); i++)
         output[i] = 2.0f;
      audio_driver_pipe_widen_stereo(output + 1, input + 1, frames,
            AUDIO_PIPE_CANON_CHANNELS, false, true);
      for (f = 0; f < frames; f++)
         for (c = 0; c < AUDIO_PIPE_CANON_CHANNELS; c++)
         {
            float expected = c < 2 ? input[1 + 2 * f + c] / 32768.0f : 0.0f;
            CHECK(output[1 + f * AUDIO_PIPE_CANON_CHANNELS + c] == expected,
                  "stereo widening changed frame %u channel %u", f, c);
         }
      CHECK(output[0] == 2.0f && output[1 + frames * AUDIO_PIPE_CANON_CHANNELS] == 2.0f,
            "stereo widening overran %u frames", frames);
   }
}

static void canonical_widen_case(void)
{
   static const unsigned layouts[] = { AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY };
   static const int16_t values[] = { INT16_MIN, INT16_MAX, -1, 0, 1, -32767, 12345 };
   static audio_driver_state_t st;
   int16_t input[6 * 8 + 1];
   float output[5 * AUDIO_PIPE_CANON_CHANNELS];
   unsigned l, round, i;
   st.pipe_channels = AUDIO_PIPE_CANON_CHANNELS;
   st.pipe_float = true;
   st.pipe_frame_bytes = AUDIO_PIPE_CANON_CHANNELS * sizeof(float);
   if (!retro_spsc_init(&st.pipe_ring, 256))
   {
      CHECK(false, "canonical float ring allocation");
      return;
   }
   for (l = 0; l < sizeof(layouts) / sizeof(layouts[0]); l++)
   {
      unsigned slots[8], channels = 0;
#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
      bool direct = audio_upmix_simd_enabled && layouts[l] != AUDIO_LAYOUT_STEREO;
#ifndef __SSE2__
      direct = direct && audio_layout_supported(layouts[l]);
#endif
#endif
      for (i = 0; i < AUDIO_PIPE_CANON_CHANNELS; i++)
         if (layouts[l] & (1u << i))
            slots[channels++] = i;
#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
      /* Stereo has its own writer. A rejected layout must not touch
       * the reservation before the caller takes the fallback. */
      for (i = 0; i < channels; i++)
         input[1 + i] = (int16_t)(i + 1);
      output[0] = output[AUDIO_PIPE_CANON_CHANNELS] = 2.0f;
      CHECK(audio_upmix_widen_canonical(output, input + 1, 1, channels,
               layouts[l]) == direct, "direct widening layout %x", layouts[l]);
      CHECK(output[AUDIO_PIPE_CANON_CHANNELS] == 2.0f &&
            (direct || output[0] == 2.0f), "direct widening crossed reservation");
#endif
      for (round = 0; round < 32; round++)
      {
         unsigned f;
         for (i = 0; i < 6 * channels; i++)
            input[1 + i] = values[(i + round) % (sizeof(values) / sizeof(values[0]))];
         CHECK(audio_driver_pipe_write_mapped(&st, input + 1, 6, channels,
                  layouts[l], slots, false) == sizeof(output), "canonical float write length");
         CHECK(retro_spsc_read_avail(&st.pipe_ring) == sizeof(output),
               "canonical float partial frame");
         CHECK(retro_spsc_read(&st.pipe_ring, output, sizeof(output)) == sizeof(output),
               "canonical float ring drain");
         for (f = 0; f < 5; f++)
         {
            unsigned c = 0;
            for (i = 0; i < AUDIO_PIPE_CANON_CHANNELS; i++)
            {
               float expected = layouts[l] & (1u << i)
                     ? input[1 + f * channels + c++] / 32768.0f : 0.0f;
               CHECK(output[f * AUDIO_PIPE_CANON_CHANNELS + i] == expected,
                     "canonical float sample or padding changed");
            }
         }
      }
   }
   retro_spsc_free(&st.pipe_ring);
}

static void packed_prefix_wrap_case(void)
{
   static audio_driver_state_t st;
   retro_spsc_t *q = &st.pipe_ring;
   const unsigned slots[] = {0, 1, 2, 3, 4, 5};
   uint8_t input[2 * 6 * sizeof(float)];
   uint8_t output[AUDIO_PIPE_CANON_CHANNELS * sizeof(float)];
   unsigned floating, channels;
   size_t i;
   if (!retro_spsc_init(q, 256))
   {
      CHECK(false, "prefix wrap ring allocation");
      return;
   }
   for (i = 0; i < sizeof(input); i++)
      input[i] = (uint8_t)(i * 73 + 1);
   st.pipe_channels = AUDIO_PIPE_CANON_CHANNELS;
   for (floating = 0; floating < 2; floating++)
   {
      size_t sample = floating ? sizeof(float) : sizeof(int16_t);
      size_t fb = sample * AUDIO_PIPE_CANON_CHANNELS;
      st.pipe_float = floating != 0;
      st.pipe_frame_bytes = fb;
      for (channels = 2; channels <= 6; channels++)
      {
         size_t split;
         for (split = 1; split < fb; split++)
         {
            size_t head = 2 * q->capacity - split;
            size_t held = q->capacity - fb + 1;
            unsigned layout = (1u << channels) - 1u;
            retro_atomic_size_init(&q->head, head);
            retro_atomic_size_init(&q->tail, head - held);
            q->cached_head = head;
            q->cached_tail = head - held;
            CHECK(!audio_driver_pipe_write_mapped(&st, input, 2, channels,
                     layout, slots, st.pipe_float) && retro_spsc_read_avail(q) == held,
                  "prefix wrap published a partial frame");
            retro_spsc_skip(q, 1);
            CHECK(audio_driver_pipe_write_mapped(&st, input, 2, channels,
                     layout, slots, st.pipe_float) == fb,
                  "prefix wrap did not accept exactly one frame");
            retro_spsc_skip(q, held - 1);
            CHECK(retro_spsc_read(q, output, fb) == fb && !retro_spsc_read_avail(q),
                  "prefix wrap drain");
            for (i = 0; i < fb; i++)
               CHECK(output[i] == (i < channels * sample ? input[i] : 0),
                     "prefix split at %u changed byte %u", (unsigned)split, (unsigned)i);
         }
      }
   }
   retro_spsc_free(q);
}

static void stereo_narrow_wrap_case(void)
{
   static audio_driver_state_t st;
   const unsigned slots[] = {0, 1};
   float input[12];
   int16_t expected[12], output[5 * AUDIO_PIPE_CANON_CHANNELS];
   unsigned round, i;
   st.pipe_channels = AUDIO_PIPE_CANON_CHANNELS;
   st.pipe_frame_bytes = AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t);
   if (!retro_spsc_init(&st.pipe_ring, 128))
   {
      CHECK(false, "stereo PCM ring allocation");
      return;
   }
   for (round = 0; round < 64; round++)
   {
      for (i = 0; i < 12; i++)
         input[i] = ((int)((i * 7919 + round * 233) % 90000) - 45000 + 0.5f) / 32768.0f;
      convert_float_to_s16(expected, input, 12);
      CHECK(audio_driver_pipe_write_mapped(&st, input, 6, 2, AUDIO_LAYOUT_STEREO,
               slots, true) == sizeof(output), "stereo PCM reservation length");
      CHECK(retro_spsc_read_avail(&st.pipe_ring) == sizeof(output),
            "stereo PCM published a partial frame");
      CHECK(retro_spsc_read(&st.pipe_ring, output, sizeof(output)) == sizeof(output),
            "stereo PCM ring drain");
      for (i = 0; i < 5 * AUDIO_PIPE_CANON_CHANNELS; i++)
      {
         unsigned slot = i % AUDIO_PIPE_CANON_CHANNELS;
         int16_t sample = slot < 2 ? expected[2 * (i / AUDIO_PIPE_CANON_CHANNELS) + slot] : 0;
         CHECK(output[i] == sample, "stereo PCM sample or padding changed across wrap");
      }
   }
   retro_spsc_free(&st.pipe_ring);
}

static void canonical_narrow_case(void)
{
   static const unsigned layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_STEREO,
      AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_SPEAKER_FRONT_CENTER,
      AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER };
   static const uint32_t bits[] = { 0x7fc01234u, 0x7f800000u, 0xff800000u,
      0x37800000u, 0xb7800000u, 0x3f800000u, 0xbf800000u, 0x3e800000u,
      0xbe800000u, 0x7fa12345u, 0x80000000u, 0xffc01234u, 0xffa12345u };
   float input[257 * 8 + 1];
   int16_t output[257 * AUDIO_PIPE_CANON_CHANNELS + 2], packed[257 * 8];
   unsigned l, n, i;
   for (i = 1; i < sizeof(input) / sizeof(input[0]); i++)
      memcpy(input + i, bits + i % (sizeof(bits) / sizeof(bits[0])), sizeof(float));
   for (l = 0; l < sizeof(layouts) / sizeof(layouts[0]); l++)
   {
      unsigned slots[8], channels = 0;
#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
      bool supported = audio_layout_supported(layouts[l]);
#endif
      for (i = 0; i < AUDIO_PIPE_CANON_CHANNELS; i++)
         if (layouts[l] & (1u << i))
            slots[channels++] = i;
#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
#ifdef __SSE2__
      supported = supported || layouts[l] == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER)
            || layouts[l] == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY)
            || layouts[l] == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY)
            || layouts[l] == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY)
            || layouts[l] == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY);
#endif
      /* Exercise the direct path explicitly so fallback cannot hide a
       * missed layout. A rejected mapping must leave the span intact. */
      memset(output, 0x5a, sizeof(output));
      CHECK(audio_upmix_narrow_canonical(output + 1, input + 1, 1, channels,
               layouts[l]) == (audio_upmix_simd_enabled && supported),
            "unexpected direct narrowing support for mask %x", layouts[l]);
      if (!audio_upmix_simd_enabled || !supported)
         for (i = 0; i < AUDIO_PIPE_CANON_CHANNELS; i++)
            CHECK(output[i + 1] == 0x5a5a, "rejected layout changed reservation");
#endif
      for (n = 0; n <= 257; n += n < 17 ? 1 : 16)
      {
         unsigned f;
         memset(output, 0x5a, sizeof(output));
         convert_float_to_s16(packed, input + 1, n * channels);
         audio_driver_pipe_narrow_mapped(output + 1, input + 1, n, channels,
               AUDIO_PIPE_CANON_CHANNELS, layouts[l], slots);
         CHECK(output[0] == 0x5a5a && output[1 + n * AUDIO_PIPE_CANON_CHANNELS] == 0x5a5a,
               "canonical narrowing crossed reservation");
         for (f = 0; f < n; f++)
         {
            unsigned c = 0;
            for (i = 0; i < AUDIO_PIPE_CANON_CHANNELS; i++)
            {
               int16_t expected = layouts[l] & (1u << i) ? packed[f * channels + c++] : 0;
               CHECK(output[1 + f * AUDIO_PIPE_CANON_CHANNELS + i] == expected,
                     "canonical narrowing changed PCM or padding");
            }
         }
      }
   }
}

static void canonical_prefix_case(void)
{
   static uint8_t input[1024 * 8 * sizeof(float) + 2];
   static uint8_t saved[sizeof(input)];
   static uint8_t output[1024 * AUDIO_PIPE_CANON_CHANNELS * sizeof(float) + 2];
   static const size_t counts[] = { 0, 1, 2, 3, 17, 32, 512, 1024 };
   static const uint32_t bits[] = { 0, 0x80000000u, 0x7fc01234u, 0x7fa12345u,
      0x7f800000u, 0xff800000u, 1, 0xffffffffu };
   static const unsigned layouts[] = { AUDIO_LAYOUT_STEREO,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   unsigned floating, l, count;
   size_t i, f, sample, frames, bytes;
   for (floating = 0; floating < 2; floating++)
      for (l = 0; l < sizeof(layouts) / sizeof(layouts[0]); l++)
         for (count = 0; count < sizeof(counts) / sizeof(counts[0]); count++)
         {
            unsigned channels = audio_layout_channels(layouts[l]);
            sample = floating ? sizeof(float) : sizeof(int16_t);
            frames = counts[count];
            bytes = frames * AUDIO_PIPE_CANON_CHANNELS * sample;
            for (i = 0; i < sizeof(input); i++) input[i] = (uint8_t)(i * 97 + count * 17);
            if (floating)
               for (i = 0; i < frames * channels; i++)
                  memcpy(input + 1 + i * sample, &bits[i % 8], sample);
            memcpy(saved, input, sizeof(input));
            memset(output, 0xa5, sizeof(output));
            CHECK(audio_driver_pipe_widen_prefix(output + 1, input + 1, frames, channels,
                     layouts[l], floating),
                  "canonical prefix refused native layout");
            for (f = 0; f < frames; f++)
            {
               size_t offset = 1 + f * AUDIO_PIPE_CANON_CHANNELS * sample;
               unsigned slot, c = 0;
               for (slot = 0; slot < AUDIO_PIPE_CANON_CHANNELS; slot++)
               {
                  if (layouts[l] & (1u << slot))
                  {
                     CHECK(!memcmp(output + offset + slot * sample,
                              input + 1 + (f * channels + c) * sample, sample),
                           "canonical slot changed source bits");
                     c++;
                  }
                  else
                     for (i = 0; i < sample; i++)
                        CHECK(output[offset + slot * sample + i] == 0,
                              "canonical absent position is not silent");
               }
            }
            CHECK(output[0] == 0xa5, "canonical prefix underflow");
            for (i = bytes + 1; i < sizeof(output); i++)
               CHECK(output[i] == 0xa5, "canonical prefix overflow");
            CHECK(!memcmp(saved, input, sizeof(input)), "canonical prefix modified source");
         }
   memset(output, 0xa5, sizeof(output));
   CHECK(!audio_driver_pipe_widen_prefix(output, input, 32, 4, AUDIO_LAYOUT_5POINT1_SURROUND, true),
         "mismatched channel count accepted");
   for (i = 0; i < sizeof(output); i++) CHECK(output[i] == 0xa5, "rejected prefix changed output");
}

/* A new core rate with the extra lanes up is taken: the lanes, siblings
 * of the front pair the change replaces, go with it and are remade at
 * the new ratio by the next pass. */
static void rate_change_extras_case(bool floating)
{
   union { float f[128 * 6]; int16_t i[128 * 6]; } input;
   audio_driver_state_t *st = &audio_driver_st;
   void *front;
   size_t f;
   bool ready = pipe_up(floating, floating);
   CHECK(ready, "rate stand-up");
   if (!ready) return;
   for (f = 0; f < 128 * 6; f++)
      if (floating) input.f[f] = (float)(f % 6 + 1) / 16.0f;
      else input.i[f] = (int16_t)((f % 6 + 1) * 2048);
   CHECK(audio_driver_multi_pipe(st, &input, 128, 6, AUDIO_LAYOUT_5POINT1, floating),
         "rate warm publish");
   audio_driver_pipeline_consume(st);
   CHECK(st->extra.nres == 2, "rate: no extra lanes to begin with");
   front = st->resampler_data;
   CHECK(audio_driver_set_input_rate(32000.0), "a rate change with extra lanes refused");
   CHECK(     st->extra.nres == 0
           && st->resampler_data != front
           && fabs(st->src_ratio_orig - 48000.0 / 32000.0) < 1e-9,
         "the rate change left the old lanes or ratio: %u lanes, ratio %.4f",
         st->extra.nres, st->src_ratio_orig);
   CHECK(audio_driver_multi_pipe(st, &input, 128, 6, AUDIO_LAYOUT_5POINT1, floating),
         "rate publish");
   audio_driver_pipeline_consume(st);
   CHECK(st->extra.nres == 2, "the extra lanes were not remade at the new rate");
}

static void resampler_discontinuity_case(unsigned backend, bool floating,
      unsigned scenario, bool hq)
{
   static const char *names[] = { "sinc", "nearest", "cc" };
   union { float f[128 * 6]; int16_t i[128 * 6]; } input;
   float reference[2048 * 6];
   size_t reference_frames = 0, f;
   unsigned dirty;
   bool sync = config_get_ptr()->bools.audio_sync;
   audio_driver_state_t *st = &audio_driver_st;
   for (dirty = 0; dirty < 2; dirty++)
   {
      void *front, *native, *extras[4];
      unsigned i;
      bool ready = pipe_up(floating, floating);
      CHECK(ready, "reset stand-up");
      if (!ready) return;
      st->src_ratio_orig = st->src_ratio_curr = hq ? 2.0 : 48000.0 / 44100.0;
      st->resampler_hq = hq && backend == 0;
      strcpy(st->resampler_ident, names[backend]);
      CHECK(retro_resampler_realloc_hq(&st->resampler_data, &st->resampler,
            names[backend], st->resampler_quality, st->src_ratio_orig,
            st->resampler_hq), "reset float backend");
      if (!floating)
      {
         config_get_ptr()->bools.audio_fastpath_s16 = true;
         st->resampler_data_int16 = audio_driver_int16_resampler_new(st);
         st->resampler_int16_process = backend == 0 ? sinc_resampler_int16_process
            : backend == 1 ? nearest_resampler_int16_process : cc_resampler_int16_process;
         st->resampler_int16_free = backend == 0 ? sinc_resampler_int16_free
            : backend == 1 ? nearest_resampler_int16_free : cc_resampler_int16_free;
         st->resampler_int16_reset = backend == 0 ? sinc_resampler_int16_reset
            : backend == 1 ? nearest_resampler_int16_reset : cc_resampler_int16_reset;
         CHECK(st->resampler_data_int16 != NULL, "reset native backend");
      }
      config_get_ptr()->bools.audio_sync = true;
      snap_pause(false);
      if (dirty)
      {
         for (f = 0; f < 128 * 6; f++)
            if (floating) input.f[f] = (float)(f % 6 + 1) / 16.0f;
            else input.i[f] = (int16_t)((f % 6 + 1) * 2048);
         CHECK(audio_driver_multi_pipe(st, &input, 128, 6, AUDIO_LAYOUT_5POINT1, floating), "reset warm publish");
         audio_driver_pipeline_consume(st);
         CHECK(st->extra.nres == 2 && st->extra.res_int16 == !floating,
               "reset did not warm native extra lanes");
         front = st->resampler_data; native = st->resampler_data_int16;
         for (i = 0; i < 4; i++) extras[i] = st->extra.res[i];
         if (scenario == 0 || scenario == 1)
         {
            CHECK(audio_driver_multi_pipe(st, &input, 128, 6, AUDIO_LAYOUT_5POINT1, floating), "reset discard publish");
            if (scenario == 0)
            {
               config_get_ptr()->bools.audio_sync = false;
               snap_pause(false);
               st->buffer_size = 0;
               scripted_threaded.underruns = epoch_underrun;
            }
            else snap_pause(true);
            audio_driver_pipeline_consume(st);
            CHECK(!retro_spsc_read_avail(&st->pipe_ring), "reset did not discard source");
         }
         else if (scenario == 2)
         {
            st->pipe_pending = (const uint8_t*)st->output_samples_buf;
            st->pipe_pending_bytes = 6 * sizeof(float);
            snap_pause(true);
            audio_driver_pipeline_consume(st);
            CHECK(!st->pipe_pending_bytes, "reset retained pending output");
         }
         else CHECK(audio_driver_stop(), "reset stop failed");
         CHECK(front == st->resampler_data && native == st->resampler_data_int16,
               "reset replaced primary resamplers");
         for (i = 0; i < 4; i++) CHECK(extras[i] == st->extra.res[i], "reset replaced extra lane");
         scripted_threaded.underruns = NULL;
         config_get_ptr()->bools.audio_sync = true;
         snap_pause(false);
         AUDIO_FLAGS_SET(st, AUDIO_FLAG_STARTED);
      }
      cap_frames = 0;
      memset(&input, 0, sizeof(input));
      CHECK(audio_driver_multi_pipe(st, &input, 128, 6, AUDIO_LAYOUT_5POINT1, floating), "reset fresh publish");
      audio_driver_pipeline_consume(st);
      CHECK(cap_frames > 0 && cap_frames <= 2048, "reset output count");
      if (!dirty)
      {
         reference_frames = cap_frames;
         if (cap_frames <= 2048) memcpy(reference, cap, cap_frames * 6 * sizeof(float));
      }
      else
      {
         CHECK(cap_frames == reference_frames, "reset %s/%u/%u/%u phase differs", names[backend], floating, scenario, hq);
         if (cap_frames == reference_frames && cap_frames <= 2048)
            CHECK(!memcmp(reference, cap, cap_frames * 6 * sizeof(float)),
                  "reset %s/%u/%u/%u leaked pre-gap samples", names[backend], floating, scenario, hq);
      }
   }
   config_get_ptr()->bools.audio_fastpath_s16 = false;
   config_get_ptr()->bools.audio_sync = sync;
}

static void resampler_discontinuity_cases(void)
{
   unsigned backend, floating, scenario, hq;
   unsigned before = failures;
   for (backend = 0; backend < 3; backend++)
      for (floating = 0; floating < 2; floating++)
         for (scenario = 0; scenario < 4; scenario++)
            for (hq = 0; hq < 2; hq++)
               resampler_discontinuity_case(backend, floating, scenario, hq);
   printf("   native SRC discontinuities: 48 cases, %u failures\n", failures - before);
}


/* Real queue/WSOLA output handed directly to the shipping frontend renderer. */
static size_t native_render_case(bool floating, bool wide, bool hq, bool filter)
{
   static union { float f[2048 * 11]; int16_t i[2048 * 11]; } input;
   union { float f[257 * 11]; int16_t i[257 * 11]; } output, saved;
   static const uint32_t layouts[] = { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_5POINT1 };
   static const uint32_t tempos[] = { 65536, 90112, 32768, 262144 };
   audio_driver_state_t *st = &audio_driver_st;
   float *reference = NULL;
   size_t reference_frames = 0;
   unsigned fragmented;
   bool old_speedup = config_get_ptr()->bools.audio_fastforward_speedup;
   float old_slowmotion = config_get_ptr()->floats.slowmotion_ratio;
   for (fragmented = 0; fragmented < 3; fragmented++)
   {
      audio_pipeline_stretch_t *stage;
      struct audio_pipeline_stretch_block block;
      unsigned channels = wide ? 11 : 2, segment, c, iterations = 0;
      size_t frame = channels * (floating ? sizeof(float) : sizeof(int16_t));
      size_t used = 0, f;
      uint32_t serial = 0;
      bool complete = false;
      CHECK(pipe_up(floating, floating), "native renderer stand-up");
      free(cap); cap = NULL; cap_cap = cap_frames = 0;
      if (!wide)
      {
         st->pipe_channels = dev_channels = st->out_channels = 2;
         st->pipe_frame_bytes = frame;
         dev_layout = st->out_layout = AUDIO_LAYOUT_STEREO;
      }
      st->src_ratio_orig = st->src_ratio_curr = hq ? 2.0 : 48000.0 / 44100.0;
      st->resampler_hq = hq;
      CHECK(retro_resampler_realloc_hq(&st->resampler_data, &st->resampler,
            "sinc", st->resampler_quality, st->src_ratio_orig, hq), "native renderer SRC");
      if (!floating)
      {
         config_get_ptr()->bools.audio_fastpath_s16 = true;
         st->resampler_data_int16 = audio_driver_int16_resampler_new(st);
         st->resampler_int16_process = sinc_resampler_int16_process;
         st->resampler_int16_free = sinc_resampler_int16_free;
         st->resampler_int16_reset = sinc_resampler_int16_reset;
         snap_pause(false);
         CHECK(st->resampler_data_int16 != NULL, "native renderer integer SRC");
      }
      if (fragmented)
      {
         CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "owned transport prepare");
         stage = st->pipe_transport;
      }
      else
         stage = audio_pipeline_stretch_new(48000, channels, floating, 1,
               &st->pipe_ring, &st->pipe_layouts, &output, 257);
      CHECK(stage != NULL, "native renderer stage");
      if (!stage) { free(reference); return 0; }
      for (segment = 0; segment < 4; segment++)
      {
         uint32_t layout = wide ? layouts[segment] : AUDIO_LAYOUT_STEREO;
         if (fragmented)
         {
            CHECK(audio_pipeline_layout_publish(&st->pipe_layouts,
                     retro_atomic_load_relaxed_size(&st->pipe_ring.head), layout),
                  "owned renderer layout");
            CHECK(audio_driver_pipeline_transport_request(tempos[segment], segment != 0,
                     segment == 2, filter && segment != 3 ? 800 + segment * 900 : 0),
                  "owned renderer processing request");
         }
         else
            CHECK(audio_pipeline_layout_publish_processing(&st->pipe_layouts,
                  segment * 512 * frame, layout, tempos[segment], segment != 0,
                  segment == 2, filter && segment != 3 ? 800 + segment * 900 : 0), "native renderer control publication");
         for (f = segment * 512; f < (segment + 1) * 512; f++)
            for (c = 0; c < channels; c++)
            {
               int16_t value = layout & (1u << c)
                  ? (int16_t)((int)((f * 7919 + c * 977) % 30000) - 15000) : 0;
               if (floating) input.f[f * channels + c] = value / 32768.0f;
               else input.i[f * channels + c] = value;
            }
         CHECK(retro_spsc_write_frames(&st->pipe_ring,
                  (const uint8_t*)&input + segment * 512 * frame, 512, frame) == 512,
               "native renderer source publication");
      }
      if (fragmented)
      {
         scripted_threaded.write = short_device_write;
         scripted_threaded.wait_writable = short_device_wait;
      }
      short_calls = 0;
      short_zero = fragmented;
      short_fail = short_no_room = false;
      cap_frames = 0;
      if (fragmented == 2) st->pipe_pass_frames = 37;
      while (!complete || st->pipe_pending_bytes)
      {
         size_t accepted, tail;
         if (++iterations > 100000) abort();
         if (fragmented)
         {
            bool pending = st->pipe_pending_bytes != 0;
            tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
            if (iterations == 1)
            {
               size_t events = retro_atomic_load_relaxed_size(&st->pipe_layouts.tail);
               short_no_room = true;
               CHECK(audio_driver_pipeline_transport_step(stage, &st->pipe_transport_serial, 71, 37,
                        false, &complete), "transport wait rejection");
               CHECK(tail == retro_atomic_load_relaxed_size(&st->pipe_ring.tail)
                     && events == retro_atomic_load_relaxed_size(&st->pipe_layouts.tail)
                     && !st->pipe_transport_serial && !cap_frames, "failed device wait advanced transport");
               short_no_room = false;
               snap_pause(true);
               CHECK(!audio_driver_pipeline_transport_step(stage, &st->pipe_transport_serial, 71, 37,
                        false, &complete), "paused transport must defer to lifecycle owner");
               CHECK(tail == retro_atomic_load_relaxed_size(&st->pipe_ring.tail)
                     && events == retro_atomic_load_relaxed_size(&st->pipe_layouts.tail),
                     "paused transport advanced source/control");
               snap_pause(false);
               CHECK(audio_driver_pipeline_transport_step(stage, &st->pipe_transport_serial, 71, 0,
                        false, &complete), "transport zero budget");
               CHECK(tail == retro_atomic_load_relaxed_size(&st->pipe_ring.tail),
                     "zero output budget consumed input");
            }
            if (pending) short_zero = false;
            config_get_ptr()->bools.audio_fastforward_speedup = true;
            config_get_ptr()->floats.slowmotion_ratio = 3.0f;
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION
                  | RUNLOOP_FLAG_FASTMOTION;
            audio_driver_publish_runloop();
            retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 3 * 65536);
            if (fragmented == 2 && used != 2048)
               CHECK(audio_driver_callback(), "scheduled native transport callback");
            else
               CHECK(audio_driver_pipeline_transport_step(stage, &st->pipe_transport_serial, 71, 37,
                        used == 2048, &complete), "paced native transport step");
            if (pending)
               CHECK(tail == retro_atomic_load_relaxed_size(&st->pipe_ring.tail),
                     "transport retry consumed source");
            used += (retro_atomic_load_relaxed_size(&st->pipe_ring.tail) - tail) / frame;
            if (cap_frames)
               CHECK(st->stat_core_is_float == floating && st->stat_frontend_is_float == floating,
                     "paced transport left native lane");
            continue;
         }
         if (st->pipe_pending_bytes)
         {
            tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
            short_zero = false;
            audio_driver_pipeline_retry(st);
            CHECK(retro_atomic_load_relaxed_size(&st->pipe_ring.tail) == tail,
                  "device retry consumed new native source");
            continue;
         }
         if (used == 2048)
            CHECK(audio_pipeline_stretch_finish(stage, fragmented ? 97 : 257, &block, &complete), "native renderer finish");
         else
            CHECK(audio_pipeline_stretch_next(stage, fragmented ? 71 : 512,
                     fragmented ? 97 : 257, &block), "native renderer next");
         used += block.input_used;
         if (serial != block.reset_serial)
         {
            audio_driver_state_lock();
            audio_driver_reset_resamplers(st);
            audio_driver_state_unlock();
            serial = block.reset_serial;
         }
         accepted = fragmented && block.frames > 37 ? 37 : block.frames;
         if (accepted)
         {
            memcpy(&saved, block.data, accepted * frame);
            audio_driver_pipeline_render(st, block.data, accepted, block.layout, 0);
            CHECK(!memcmp(&saved, block.data, accepted * frame), "renderer modified owned native input");
            CHECK(st->stat_core_is_float == floating, "renderer changed source format");
            CHECK(st->stat_frontend_is_float == floating, "renderer left the native frontend lane");
         }
         if (block.passthrough) used += accepted;
         CHECK(audio_pipeline_stretch_consume(stage, accepted), "native renderer acknowledge");
      }
      CHECK(used == 2048 && !retro_spsc_read_avail(&st->pipe_ring), "native renderer source count");
      CHECK(cap_frames > 0, "native renderer produced no audio");
      if (!fragmented)
      {
         reference_frames = cap_frames;
         reference = (float*)malloc(cap_frames * dev_channels * sizeof(float));
         CHECK(reference != NULL, "native renderer reference");
         if (reference) memcpy(reference, cap, cap_frames * dev_channels * sizeof(float));
      }
      else
      {
         CHECK(short_calls > 2, "native renderer did not exercise retries");
         CHECK(cap_frames == reference_frames, "native renderer duration differs");
         if (reference && cap_frames == reference_frames)
            CHECK(!memcmp(reference, cap, cap_frames * dev_channels * sizeof(float)),
                  "fragmented native render differs: float=%u wide=%u HQ=%u filter=%u", floating, wide, hq, filter);
      }
      if (fragmented)
      {
         audio_driver_pipeline_transport_release();
         CHECK(!st->pipe_transport && !st->pipe_transport_output, "owned transport release");
      }
      else audio_pipeline_stretch_free(stage);
   }
   config_get_ptr()->bools.audio_fastpath_s16 = false;
   short_zero = false;
   config_get_ptr()->bools.audio_fastforward_speedup = old_speedup;
   config_get_ptr()->floats.slowmotion_ratio = old_slowmotion;
   snap_pause(false);
   free(reference);
   return reference_frames;
}

static void transport_settings_cases(void)
{
   extern unsigned transport_control_calls;
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings = config_get_ptr();
   unsigned floating, wide, before = failures;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
      {
         audio_driver_t wrapper;
         const audio_driver_t *saved;
         unsigned calls;
         uint32_t nan_rate = UINT32_C(0x7fc00000);
         CHECK(pipe_up(floating, floating), "settings stand-up");
         if (!wide)
         {
            st->pipe_channels = 2;
            st->pipe_frame_bytes = 2 * (floating ? sizeof(float) : sizeof(int16_t));
         }
         saved = st->current_audio; wrapper = *saved; wrapper.ident = "audio-thread";
         st->current_audio = &wrapper;
         runloop_state_get_ptr()->flags = 0;
         settings->bools.audio_time_stretch = false;
         settings->bools.audio_time_stretch_lowpass = false;
         audio_driver_publish_runloop();
         calls = transport_control_calls;
         CHECK(audio_driver_transport_configure(settings) && !st->pipe_transport
               && transport_control_calls == calls, "disabled setting touched transport");
         settings->bools.audio_time_stretch_lowpass = true;
         CHECK(audio_driver_transport_configure(settings) && st->pipe_transport
               && st->transport_lpf_only, "independent lowpass startup");
         audio_driver_pipeline_transport_release();
         calls = transport_control_calls;
         settings->bools.audio_time_stretch = true;
         st->pipe_threaded = false;
         st->core_layout = AUDIO_LAYOUT_5POINT1;
         CHECK(audio_driver_transport_configure(settings) && st->inline_transport
               && st->inline_transport->channels == AUDIO_PIPE_CANON_CHANNELS, "wide inline startup failed");
         audio_driver_inline_free(st);
         st->core_layout = AUDIO_LAYOUT_STEREO;
         st->pipe_threaded = true;
         st->input = 7999;
         CHECK(!audio_driver_transport_configure(settings), "low rate accepted");
         st->input = 192001;
         CHECK(!audio_driver_transport_configure(settings), "high rate accepted");
         memcpy(&st->input, &nan_rate, sizeof(nan_rate));
         CHECK(!audio_driver_transport_configure(settings)
               && transport_control_calls == calls, "invalid rate parked worker");
         st->input = 48000;
         transport_fail_stage = true;
         CHECK(!audio_driver_transport_configure(settings) && !st->pipe_transport,
               "failed startup retained transport");
         transport_fail_stage = false;
         CHECK(audio_driver_transport_configure(settings) && st->pipe_transport
               && st->pipe_transport_rate == 48000 && st->pipe_transport_search == 3
               && (st->pipe_transport_follow & AUDIO_TRANSPORT_LOWPASS),
               "configured startup missing native automatic policy");
         audio_driver_pipeline_transport_release();
         settings->bools.audio_time_stretch_lowpass = false;
         CHECK(audio_driver_transport_configure(settings) && st->pipe_transport
               && !(st->pipe_transport_follow & AUDIO_TRANSPORT_LOWPASS),
               "disabled lowpass enabled effect");
         audio_driver_pipeline_transport_release();
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION;
         settings->floats.slowmotion_ratio = 8;
         audio_driver_publish_runloop();
         CHECK(audio_driver_transport_configure(settings) && !st->pipe_transport
               && st->pipe_transport_suspended, "unsupported configured startup not recoverable");
         runloop_state_get_ptr()->flags = 0;
         settings->floats.slowmotion_ratio = 1;
         audio_driver_publish_runloop();
         CHECK(audio_driver_transport_update_runloop(st) && st->pipe_transport
               && !st->pipe_transport_suspended, "configured startup recovery");
         audio_driver_pipeline_transport_release();
         settings->bools.audio_time_stretch = false;
         settings->bools.audio_time_stretch_lowpass = true;
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION;
         settings->floats.slowmotion_ratio = 8;
         audio_driver_publish_runloop();
         CHECK(audio_driver_transport_configure(settings) && st->pipe_transport_suspended,
               "LPF-only unsupported startup");
         settings->floats.slowmotion_ratio = 0.5f;
         audio_driver_publish_runloop();
         CHECK(audio_driver_transport_update_runloop(st) && st->pipe_transport
               && !st->pipe_transport_suspended
               && !(st->pipe_layouts.published_control & AUDIO_PIPELINE_STRETCH)
               && st->pipe_layouts.published_cutoff, "LPF-only recovery enabled stretch");
         settings->floats.slowmotion_ratio = 1;
         runloop_state_get_ptr()->flags = 0;
         audio_driver_publish_runloop();
         st->current_audio = saved;
         audio_driver_deinit_internal(true);
         CHECK(!st->pipe_transport && !st->pipe_transport_follow,
               "configured teardown retained transport");
      }
   settings->bools.audio_time_stretch = false;
   settings->bools.audio_time_stretch_lowpass = false;
   printf("native transport settings: 4 cases, %u failures\n", failures - before);
}

static void transport_owner_cases(void)
{
   extern unsigned transport_control_calls;
   audio_driver_state_t *st = &audio_driver_st;
   unsigned floating, wide, before = failures;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
      {
         audio_driver_t wrapper;
         const audio_driver_t *saved;
         audio_pipeline_stretch_t *stage;
         struct audio_pipeline_stretch_block block;
         union { float f[17*11]; int16_t i[17*11]; } input;
         void *output;
         size_t bytes;
         unsigned calls, j;
         CHECK(pipe_up(floating, floating), "transport owner stand-up");
         if (!wide)
         {
            st->pipe_channels = 2;
            st->pipe_frame_bytes = 2 * (floating ? sizeof(float) : sizeof(int16_t));
         }
         CHECK(!st->pipe_transport && !st->pipe_transport_output, "default allocated transport");
         saved = st->current_audio; wrapper = *saved; wrapper.ident = "audio-thread";
         st->current_audio = &wrapper;
         calls = transport_control_calls;
         transport_fail_output = true;
         CHECK(!audio_driver_pipeline_transport_prepare(48000, 1), "output allocation failure accepted");
         transport_fail_output = false;
         CHECK(transport_control_calls == calls + 1, "prepare bypassed wrapper parking");
         CHECK(!st->pipe_transport && !st->pipe_transport_output, "failed prepare left state");
         CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "owner prepare");
         stage = st->pipe_transport; output = st->pipe_transport_output;
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION;
         config_get_ptr()->floats.slowmotion_ratio = 8;
         audio_driver_publish_runloop();
         calls = transport_control_calls;
         CHECK(!audio_driver_pipeline_transport_prepare_runloop(48000, 1, true)
               && transport_control_calls == calls, "unsupported startup parked worker");
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
         config_get_ptr()->bools.audio_fastforward_speedup = true;
         retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 16384);
         audio_driver_publish_runloop();
         transport_fail_stage = true;
         CHECK(!audio_driver_pipeline_transport_prepare_runloop(48000, 1, true),
               "failed runloop startup accepted");
         transport_fail_stage = false;
         CHECK(st->pipe_transport == stage && st->pipe_transport_output == output
               && st->pipe_layouts.published_control == 65536
               && st->pipe_layouts.published_cutoff == 0,
               "failed runloop startup changed session");
         calls = transport_control_calls;
         CHECK(audio_driver_pipeline_transport_prepare_runloop(48000, 1, true)
               && transport_control_calls == calls + 1, "runloop startup parking");
         CHECK(st->pipe_layouts.current_control == (262144 | AUDIO_PIPELINE_STRETCH)
               && st->pipe_layouts.published_control == st->pipe_layouts.current_control
               && st->pipe_layouts.current_cutoff == 5400
               && st->pipe_layouts.published_cutoff == 5400
               && !retro_atomic_load_relaxed_size(&st->pipe_layouts.head),
               "startup did not seed coherent speed controls");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
               && !block.frames && audio_pipeline_stretch_needs_input(st->pipe_transport),
               "startup controls not ready before source");
         runloop_state_get_ptr()->flags = 0;
         config_get_ptr()->bools.audio_fastforward_speedup = false;
         config_get_ptr()->floats.slowmotion_ratio = 1;
         audio_driver_publish_runloop();
         CHECK(audio_driver_pipeline_transport_prepare_runloop(48000, 1, false)
               && st->pipe_layouts.current_control == 65536
               && st->pipe_layouts.current_cutoff == 0, "normal startup was not dry");
         stage = st->pipe_transport; output = st->pipe_transport_output;
         CHECK(stage && output && !((uintptr_t)output % 64), "owner storage/alignment");
         wrapper.wait_writable = NULL;
         CHECK(!audio_driver_pipeline_transport_prepare(48000, 1)
               && st->pipe_transport == stage, "prepared scheduler without device pacing");
         wrapper.wait_writable = saved->wait_writable;
         CHECK(!audio_driver_pipeline_transport_prepare(7999, 1), "invalid rate accepted");
         transport_allocations = transport_frees = 0; transport_track = true;
         transport_fail_stage = true;
         CHECK(!audio_driver_pipeline_transport_prepare(48000, 1), "stage allocation failure accepted");
         transport_fail_stage = false; transport_track = false;
         CHECK(transport_allocations == 1 && transport_frees == 1, "partial prepare leaked output");
         CHECK(st->pipe_transport == stage && st->pipe_transport_output == output,
               "failed replacement destroyed session");
         memset(&input, 0, sizeof(input));
         bytes = st->pipe_frame_bytes;
         CHECK(retro_spsc_write(&st->pipe_ring, &input, bytes) == bytes, "queued owner source");
         CHECK(!audio_driver_pipeline_transport_prepare(48000, 1), "replaced queued owner");
         CHECK(!audio_driver_pipeline_transport_prepare_runloop(48000, 1, true)
               && st->pipe_transport == stage, "runloop startup replaced queued owner");
         audio_driver_set_core_float(!floating);
         CHECK(st->pipe_float == (floating != 0) && st->pipe_transport == stage,
               "queued format changed session");
         CHECK(retro_spsc_skip(&st->pipe_ring, bytes) == bytes, "owner test source release");
         CHECK(audio_pipeline_layout_publish_cutoff(&st->pipe_layouts,
                  retro_atomic_load_relaxed_size(&st->pipe_ring.head), 2000), "owner pending control");
         st->pipe_pending = (const uint8_t*)output; st->pipe_pending_bytes = bytes;
         CHECK(!audio_driver_pipeline_transport_prepare(48000, 1), "replaced pending device output");
         CHECK(!audio_driver_pipeline_transport_prepare_runloop(48000, 1, true)
               && st->pipe_transport == stage, "runloop startup replaced pending output");
         calls = transport_control_calls;
         audio_driver_set_core_float(!floating);
         CHECK(transport_control_calls == calls + 1, "native rebind bypassed parking");
         CHECK(st->pipe_transport && st->pipe_transport != stage && st->pipe_float == !floating,
               "empty native session did not rebind");
         CHECK(!st->pipe_pending_bytes && !st->pipe_pending, "rebind kept stale device output");
         CHECK(st->pipe_frame_bytes == st->pipe_channels * (!floating ? sizeof(float) : sizeof(int16_t)),
               "rebind native stride");
         CHECK(!retro_atomic_load_relaxed_size(&st->pipe_ring.head)
               && !retro_atomic_load_relaxed_size(&st->pipe_ring.tail)
               && st->pipe_layouts.current_cutoff == 2000
               && st->pipe_layouts.published_cutoff == 2000, "rebind lost alignment/control");
         for (j = 0; j < 17 * st->pipe_channels; j++)
            if (!floating) input.f[j] = 0.25f; else input.i[j] = 8192;
         CHECK(audio_pipeline_layout_publish_cutoff(&st->pipe_layouts,
                  retro_atomic_load_relaxed_size(&st->pipe_ring.head), 1000), "owner cutoff");
         CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 17, st->pipe_frame_bytes) == 17,
               "owner native publish");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 17, 17, &block), "rebound native processing");
         CHECK(block.input_used == 17 && block.frames == 17 && block.data == st->pipe_transport_output,
               "rebound filter did not use owned storage");
         CHECK(!memcmp(block.data, &input, 17 * st->pipe_frame_bytes), "rebound native samples differ");
         st->pipe_pending = (const uint8_t*)block.data;
         st->pipe_pending_bytes = 17 * st->pipe_frame_bytes;
         wrapper.stop = dev_stop_fail;
         CHECK(!audio_driver_stop(), "failed stop accepted");
         CHECK(st->pipe_pending == block.data && st->pipe_pending_bytes == 17 * st->pipe_frame_bytes,
               "failed stop cancelled device output");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 17, &block)
               && block.frames == 17, "failed stop cancelled transport output");
         for (j = 0; j < 17 * st->pipe_channels; j++)
            if (!floating) input.f[j] = -0.25f; else input.i[j] = -8192;
         CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 17, st->pipe_frame_bytes) == 17,
               "stop queued restart source");
         wrapper.stop = dev_stop;
         transport_allocations = transport_frees = 0; transport_track = true;
         CHECK(audio_driver_stop(), "owned transport stop");
         transport_track = false;
         CHECK(!transport_allocations && !transport_frees, "stop replaced transport storage");
         CHECK(!st->pipe_pending && !st->pipe_pending_bytes, "stop retained device output");
         CHECK(retro_spsc_read_avail(&st->pipe_ring) == 17 * st->pipe_frame_bytes,
               "stop discarded queued source");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 17, &block)
               && !block.frames, "stop retained filtered output");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 17, 17, &block)
               && block.frames == 17 && block.input_used == 17,
               "stopped transport cannot resume queued source");
         CHECK(!memcmp(block.data, &input, 17 * st->pipe_frame_bytes),
               "stop retained filter history");
         st->pipe_pending = (const uint8_t*)block.data;
         st->pipe_pending_bytes = 17 * st->pipe_frame_bytes;
         transport_fail_stage = true;
         audio_driver_set_core_float(floating);
         transport_fail_stage = false;
         CHECK(!st->pipe_transport && !st->pipe_transport_output && !st->pipe_pending_bytes,
               "failed native rebuild retained stale session");
         CHECK(st->pipe_float == (floating != 0), "failed rebuild forced old sample format");
         CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "owner recovery");
         calls = transport_control_calls;
         audio_driver_pipeline_transport_release();
         CHECK(transport_control_calls == calls + 1 && !st->pipe_transport
               && !st->pipe_transport_output && !st->pipe_transport_rate, "owner release");
         CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "owner teardown preparation");
         st->current_audio = saved;
         audio_driver_deinit_internal(true);
         CHECK(!st->pipe_transport && !st->pipe_transport_output && !st->pipe_transport_rate,
               "driver teardown leaked transport");
      }
   printf("native transport ownership: 4 cases, %u failures\n", failures - before);
}

static void transport_scheduler_cases(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned floating, wide, before = failures;
   bool sync = config_get_ptr()->bools.audio_sync;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
      {
         union { float f[34*11]; int16_t i[34*11]; } input;
         unsigned i;
         size_t tail;
         CHECK(pipe_up(floating, floating), "scheduler stand-up");
         if (!wide)
         {
            st->pipe_channels = 2;
            st->pipe_frame_bytes = 2 * (floating ? sizeof(float) : sizeof(int16_t));
         }
         CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "scheduler prepare");
         scripted_threaded.wait_writable = short_device_wait;
         short_wait_calls = 0;
         retro_atomic_store_release_int(&st->pipe_wake, 1);
         CHECK(audio_driver_callback() && !retro_atomic_load_acquire_int(&st->pipe_wake) && !short_wait_calls,
               "idle scheduler paced an empty pass before wrapper wake");
         st->pipe_pass_frames = 17;
         st->buffer_size = 0;
         st->pipe_priming = true;
         retro_atomic_store_release_int(&st->pipe_wake, 1);
         CHECK(audio_driver_callback() && st->pipe_priming && !retro_atomic_load_acquire_int(&st->pipe_wake),
               "scheduler ignored startup wake");
         for (i = 0; i < AUDIO_PIPELINE_LAYOUT_CAPACITY; i++)
            CHECK(audio_driver_pipeline_transport_request(65536, false, true, 1000),
                  "scheduler startup metadata");
         CHECK(audio_driver_callback() && !st->pipe_priming
               && st->pipe_layouts.reset_serial == AUDIO_PIPELINE_LAYOUT_CAPACITY,
               "scheduler metadata-only priming deadlock");
         memset(&input, 0, sizeof(input));
         CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 34, st->pipe_frame_bytes) == 34,
               "scheduler source");
         tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
         scripted_threaded.wait_writable = short_device_wait;
         short_no_room = true;
         AUDIO_FLAGS_SET(st, AUDIO_FLAG_NONBLOCK);
         tracked_retry_event = &st->pipe_data;
         retry_parks = 0;
         CHECK(audio_driver_callback() && retro_atomic_load_relaxed_size(&st->pipe_ring.tail) == tail,
               "scheduler consumed source without device room");
         CHECK(retry_parks == 1, "transport spun with queued source and no device room");
         tracked_retry_event = NULL;
         AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_NONBLOCK);
         short_no_room = false;
         scripted_threaded.write = short_device_write;
         short_zero = true; short_fail = false;
         CHECK(audio_driver_callback() && st->pipe_pending_bytes,
               "scheduler did not retain short device output");
         retro_atomic_store_release_int(&st->pipe_stalled, 1);
         snap_pause(true);
         cap_frames = 0;
         CHECK(audio_driver_callback() && !st->pipe_pending_bytes
               && !retro_spsc_read_avail(&st->pipe_ring) && !cap_frames,
               "scheduler pause replayed output or retained source");
         CHECK(retro_atomic_load_acquire_int(&st->pipe_stalled),
               "paused discard incorrectly reported device progress");
         snap_pause(false);
         CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 34, st->pipe_frame_bytes) == 34,
               "scheduler late source");
         scripted_threaded.underruns = epoch_underrun;
         st->pipe_underruns_seen = 0;
         config_get_ptr()->bools.audio_sync = false;
         snap_pause(false);
         short_zero = false;
         CHECK(audio_driver_callback() && st->pipe_underruns_seen == 1
               && !retro_spsc_read_avail(&st->pipe_ring) && !cap_frames,
               "scheduler underrun replayed late source");
         CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 17, st->pipe_frame_bytes) == 17,
               "scheduler resumed source");
         CHECK(audio_driver_callback() && !retro_spsc_read_avail(&st->pipe_ring) && cap_frames,
               "scheduler did not resume after underrun");
         audio_driver_deinit_internal(true);
      }
   config_get_ptr()->bools.audio_sync = sync;
   snap_pause(false);
   printf("native transport scheduler: 4 cases, %u failures\n", failures - before);
}

static void transport_request_cases(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned floating, wide, before = failures;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
      {
         union { float f[11]; int16_t i[11]; } input;
         audio_pipeline_layout_t *q;
         struct audio_pipeline_stretch_block block;
         size_t position, head;
         audio_pipeline_stretch_t *retained;
         unsigned gen, i;
         CHECK(pipe_up(floating, floating), "request stand-up");
         if (!wide)
         {
            st->pipe_channels = 2;
            st->pipe_frame_bytes = 2 * (floating ? sizeof(float) : sizeof(int16_t));
         }
         q = &st->pipe_layouts;
         CHECK(!audio_driver_pipeline_transport_request(65536, true, false, 1000),
               "request without owned stage");
         CHECK(!audio_driver_pipeline_transport_request_speed(131072, true, false, true),
               "speed request without owned stage");
         CHECK(!audio_driver_pipeline_transport_request_runloop(false, true),
               "runloop request without owned stage");
         CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "request prepare");
         memset(&input, 0, sizeof(input));
         CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 1, st->pipe_frame_bytes) == 1,
               "request preceding source");
         position = retro_atomic_load_relaxed_size(&st->pipe_ring.head);
         gen = retro_atomic_load_acquire_int(&st->pipe_data_gen);
         CHECK(audio_driver_pipeline_transport_request(98304, true, true, 1000), "request publish");
         CHECK(retro_atomic_load_acquire_int(&st->pipe_data_gen) == gen + 1 && retro_atomic_load_relaxed_size(&q->head) == 1,
               "request did not wake consumer");
         CHECK(q->events[0].position == position && q->events[0].layout == q->published_layout
               && q->events[0].control == (98304 | AUDIO_PIPELINE_STRETCH | AUDIO_PIPELINE_RESET)
               && q->events[0].cutoff == 1000, "request split controls or used wrong boundary");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 1, 1, &block)
               && block.frames == 1 && block.passthrough, "request affected preceding audio");
         CHECK(audio_pipeline_stretch_consume(st->pipe_transport, 1), "request preceding release");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
               && q->current_control == (98304 | AUDIO_PIPELINE_STRETCH)
               && q->current_cutoff == 1000 && q->reset_serial == 1,
               "request boundary not retired coherently");
         head = retro_atomic_load_relaxed_size(&q->head);
         gen = retro_atomic_load_acquire_int(&st->pipe_data_gen);
         CHECK(audio_driver_pipeline_transport_request(98304, true, false, 1000), "unchanged request");
         CHECK(!audio_driver_pipeline_transport_request(16383, true, true, 2000)
               && !audio_driver_pipeline_transport_request(2097153, true, true, 2000),
               "invalid request tempo accepted");
         CHECK(retro_atomic_load_relaxed_size(&q->head) == head && retro_atomic_load_acquire_int(&st->pipe_data_gen) == gen
               && q->published_cutoff == 1000 && q->published_control == (98304 | AUDIO_PIPELINE_STRETCH),
               "invalid/unchanged request mutated controls or woke consumer");
         for (i = 0; i < AUDIO_PIPELINE_LAYOUT_CAPACITY; i++)
            CHECK(audio_driver_pipeline_transport_request(98304, true, true, 1000), "request pressure fill");
         gen = retro_atomic_load_acquire_int(&st->pipe_data_gen);
         head = retro_atomic_load_relaxed_size(&q->head);
         CHECK(!audio_driver_pipeline_transport_request(131072, true, true, 2000), "full request accepted");
         CHECK(!audio_driver_pipeline_transport_request_speed(131072, true, true, true),
               "full speed request accepted");
         CHECK(!audio_driver_pipeline_transport_request_runloop(true, true),
               "full runloop request accepted");
         CHECK(retro_atomic_load_relaxed_size(&q->head) == head && retro_atomic_load_acquire_int(&st->pipe_data_gen) == gen
               && q->published_cutoff == 1000 && q->published_control == (98304 | AUDIO_PIPELINE_STRETCH),
               "full request partially published");
         CHECK(audio_driver_pipeline_transport_request(98304, true, false, 1000), "full unchanged request");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
               && q->reset_serial == 1 + AUDIO_PIPELINE_LAYOUT_CAPACITY, "request pressure retirement");
         CHECK(audio_driver_pipeline_transport_request(0, false, false, 2000), "inactive request retry");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
               && q->current_control == 65536 && q->current_cutoff == 2000,
               "inactive request did not preserve filter independence");
         CHECK(audio_driver_pipeline_transport_request_speed(131072, false, false, true),
               "speed request retry");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
               && q->current_control == 65536 && q->current_cutoff == 10800,
               "speed cutoff depended on WSOLA activation");
         CHECK(audio_driver_pipeline_transport_request_speed(131072, true, false, false),
               "speed request disable LPF");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
               && q->current_control == (131072 | AUDIO_PIPELINE_STRETCH)
               && q->current_cutoff == 0, "disabled speed LPF was not dry");
         {
            static const struct {
               uint32_t flags, tempo, cutoff;
               float slow;
               int mult;
               bool speedup;
            } modes[] = {
               {0, 65536, 0, 2, 16384, true},
               {RUNLOOP_FLAG_SLOWMOTION, 32768, 0, 2, 16384, true},
               {RUNLOOP_FLAG_SLOWMOTION, 16384, 0, 4, 16384, true},
               {RUNLOOP_FLAG_FASTMOTION, 262144, 5400, 2, 16384, true},
               {RUNLOOP_FLAG_FASTMOTION, 2097152, 675, 2, 2048, true},
               {RUNLOOP_FLAG_FASTMOTION, 262144, 5400, 2, 16384, false},
               {RUNLOOP_FLAG_FASTMOTION | RUNLOOP_FLAG_SLOWMOTION,
                  131072, 10800, 2, 16384, true},
               {RUNLOOP_FLAG_PAUSED | RUNLOOP_FLAG_FASTMOTION,
                  65536, 0, 2, 0, true}
            };
            unsigned m;
            for (m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
            {
               runloop_state_get_ptr()->flags = modes[m].flags;
               config_get_ptr()->floats.slowmotion_ratio = modes[m].slow;
               config_get_ptr()->bools.audio_fastforward_speedup = modes[m].speedup;
               retro_atomic_store_release_int(&st->pipe_ff_mult_q16, modes[m].mult);
               audio_driver_publish_runloop();
               CHECK(audio_driver_pipeline_transport_request_runloop(false, true),
                     "runloop request publish");
               CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block)
                     && q->current_control == (modes[m].tempo == 65536 ? 65536
                        : modes[m].tempo | AUDIO_PIPELINE_STRETCH)
                     && q->current_cutoff == modes[m].cutoff,
                     "runloop request speed/cutoff composition");
            }
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION;
            audio_driver_publish_runloop();
            head = retro_atomic_load_relaxed_size(&q->head);
            gen = retro_atomic_load_acquire_int(&st->pipe_data_gen);
            config_get_ptr()->floats.slowmotion_ratio = 8;
            CHECK(!audio_driver_pipeline_transport_request_runloop(true, true),
                  "unsupported slow motion accepted");
            config_get_ptr()->floats.slowmotion_ratio = NAN;
            CHECK(!audio_driver_pipeline_transport_request_runloop(true, true),
                  "nonfinite slow motion accepted");
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
            retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 0);
            audio_driver_publish_runloop();
            CHECK(!audio_driver_pipeline_transport_request_runloop(true, true),
                  "unseeded fast-forward accepted");
            CHECK(retro_atomic_load_relaxed_size(&q->head) == head
                  && retro_atomic_load_acquire_int(&st->pipe_data_gen) == gen
                  && q->published_control == 65536 && q->published_cutoff == 0,
                  "rejected runloop request changed queued state");
            runloop_state_get_ptr()->flags = 0;
            config_get_ptr()->floats.slowmotion_ratio = 1;
            config_get_ptr()->bools.audio_fastforward_speedup = false;
            audio_driver_publish_runloop();
         }
         CHECK(audio_driver_pipeline_transport_start_runloop(48000, 1, true),
               "automatic producer start");
         for (i = 0; i < AUDIO_PIPELINE_LAYOUT_CAPACITY; i++)
            CHECK(audio_driver_pipeline_transport_request(65536, false, true, 0),
                  "automatic pressure fill");
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
         config_get_ptr()->bools.audio_fastforward_speedup = true;
         retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 16384);
         audio_driver_publish_runloop();
         audio_driver_submit_width(st, 1.0f, &input, st->pipe_channels,
               floating, false, true, true, st->pipe_channels);
         CHECK(!retro_spsc_read_avail(&st->pipe_ring)
               && (st->pipe_transport_follow & AUDIO_TRANSPORT_UPDATE)
               && q->published_control == 65536 && q->published_cutoff == 0,
               "automatic pressure published source or partial controls");
         CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 1, &block),
               "automatic pressure retirement");
         audio_driver_submit_width(st, 1.0f, &input, st->pipe_channels,
               floating, false, true, true, st->pipe_channels);
         CHECK(retro_spsc_read_avail(&st->pipe_ring) == st->pipe_frame_bytes
               && !(st->pipe_transport_follow & AUDIO_TRANSPORT_UPDATE)
               && q->published_control == (262144 | AUDIO_PIPELINE_STRETCH)
               && q->published_cutoff == 5400, "automatic producer retry");
         head = retro_atomic_load_relaxed_size(&q->head);
         config_get_ptr()->bools.audio_fastforward_speedup = false;
         audio_driver_publish_runloop();
         audio_driver_submit_width(st, 1.0f, &input, st->pipe_channels,
               floating, false, false, true, st->pipe_channels);
         CHECK(retro_atomic_load_relaxed_size(&q->head) == head,
               "automatic producer updated twice in one frame");
         audio_driver_frame_end();
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION;
         config_get_ptr()->floats.slowmotion_ratio = 8;
         audio_driver_publish_runloop();
         position = retro_spsc_read_avail(&st->pipe_ring);
         retained = st->pipe_transport;
         transport_allocations = transport_frees = 0; transport_track = true;
         audio_driver_submit_width(st, 8.0f, &input, st->pipe_channels,
               floating, true, false, true, st->pipe_channels);
         CHECK(!st->pipe_transport && st->pipe_transport_follow
               && st->pipe_transport_suspended == retained
               && retro_spsc_read_avail(&st->pipe_ring) == position + st->pipe_frame_bytes,
               "automatic fallback lost queued source or stayed active");
         runloop_state_get_ptr()->flags = 0;
         config_get_ptr()->floats.slowmotion_ratio = 1;
         audio_driver_publish_runloop();
         CHECK(!audio_driver_pipeline_transport_start_runloop(48000, 1, true),
               "automatic restart accepted queued source");
         audio_driver_frame_end();
         audio_driver_submit_width(st, 1.0f, &input, st->pipe_channels,
               floating, false, false, true, st->pipe_channels);
         CHECK(!st->pipe_transport && st->pipe_transport_suspended == retained
               && retro_spsc_read_avail(&st->pipe_ring) == position + 2 * st->pipe_frame_bytes,
               "recovery replaced queued legacy source");
         retro_spsc_skip(&st->pipe_ring, retro_spsc_read_avail(&st->pipe_ring));
         st->pipe_pending = (const uint8_t*)&input; st->pipe_pending_bytes = 1;
         audio_driver_frame_end();
         CHECK(audio_driver_transport_update_runloop(st) && !st->pipe_transport
               && st->pipe_pending_bytes == 1, "recovery cancelled pending device output");
         st->pipe_pending = NULL; st->pipe_pending_bytes = 0;
         audio_driver_frame_end();
         CHECK(audio_driver_transport_update_runloop(st) && st->pipe_transport == retained
               && !st->pipe_transport_suspended && q->current_control == 65536
               && q->current_cutoff == 0, "automatic drained recovery");
         transport_track = false;
         CHECK(!transport_allocations && !transport_frees, "fallback/recovery replaced storage");
         audio_driver_set_core_float(!floating);
         CHECK(st->pipe_transport && st->pipe_transport_follow
               && st->pipe_float == !floating, "native rebind lost automatic mode");
         CHECK(audio_driver_transport_recover(false, 65536), "suspend before native rebind");
         audio_driver_set_core_float(floating);
         CHECK(!st->pipe_transport && st->pipe_transport_suspended
               && st->pipe_float == floating, "suspended rebind lost native format");
         CHECK(audio_driver_transport_update_runloop(st) && st->pipe_transport
               && !st->pipe_transport_suspended, "recovery after native rebind");
         CHECK(audio_driver_transport_recover(false, 65536), "suspend before release");
         audio_driver_pipeline_transport_release();
         CHECK(!st->pipe_transport_suspended && !st->pipe_transport_output
               && !st->pipe_transport_follow, "release retained suspended storage");
         CHECK(audio_driver_pipeline_transport_start_runloop(48000, 1, true)
               && audio_driver_transport_recover(false, 65536), "suspended teardown setup");
         audio_driver_deinit_internal(true);
         CHECK(!st->pipe_transport_suspended && !st->pipe_transport_output,
               "teardown retained suspended storage");
      }
   printf("native transport request: 4 cases, %u failures\n", failures - before);
}

static void transport_discard_cases(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned floating, wide, wet, before = failures;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
         for (wet = 0; wet < 2; wet++)
         {
            union { float f[34*11]; int16_t i[34*11]; } input;
            struct audio_pipeline_stretch_block block;
            size_t queued, tail;
            uint32_t serial;
            unsigned gen, j;
            const void *pending;
            CHECK(pipe_up(floating, floating), "discard stand-up");
            if (!wide)
            {
               st->pipe_channels = 2;
               st->pipe_frame_bytes = 2 * (floating ? sizeof(float) : sizeof(int16_t));
            }
            CHECK(!audio_driver_pipeline_transport_discard(0), "discard absent transport");
            CHECK(audio_driver_pipeline_transport_prepare(48000, 1), "discard prepare");
            CHECK(audio_pipeline_stretch_needs_input(st->pipe_transport), "fresh stage has retained work");
            if (wet)
               CHECK(audio_pipeline_layout_publish_cutoff(&st->pipe_layouts, 0, 1000),
                     "discard cutoff");
            for (j = 0; j < 34 * st->pipe_channels; j++)
               if (floating) input.f[j] = 0.25f; else input.i[j] = 8192;
            CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 34, st->pipe_frame_bytes) == 34,
                  "discard source");
            CHECK(audio_pipeline_stretch_next(st->pipe_transport, 17, 17, &block)
                  && block.frames == 17, "discard retained output");
            CHECK(!audio_pipeline_stretch_needs_input(st->pipe_transport), "retained output may sleep");
            serial = block.reset_serial;
            pending = block.data;
            st->pipe_pending = (const uint8_t*)pending;
            st->pipe_pending_bytes = 17 * st->pipe_frame_bytes;
            queued = retro_spsc_read_avail(&st->pipe_ring) / st->pipe_frame_bytes;
            tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
            gen = retro_atomic_load_acquire_int(&st->pipe_gen);
            retro_atomic_store_release_int(&st->pipe_stalled, 1);
            CHECK(!audio_driver_pipeline_transport_discard(queued + 1), "oversized discard accepted");
            CHECK(!audio_driver_pipeline_transport_discard((size_t)-1), "overflow discard accepted");
            CHECK(retro_atomic_load_relaxed_size(&st->pipe_ring.tail) == tail
                  && retro_atomic_load_acquire_int(&st->pipe_gen) == gen
                  && retro_atomic_load_acquire_int(&st->pipe_stalled)
                  && st->pipe_pending == pending && st->pipe_pending_bytes == 17 * st->pipe_frame_bytes,
                  "failed discard changed driver state");
            CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 17, &block)
                  && block.frames == 17 && block.reset_serial == serial,
                  "failed discard changed transport");
            transport_allocations = transport_frees = 0; transport_track = true;
            CHECK(audio_driver_pipeline_transport_discard(1), "exact discard failed");
            CHECK(audio_pipeline_stretch_needs_input(st->pipe_transport), "discard retained synthesis");
            transport_track = false;
            CHECK(!transport_allocations && !transport_frees, "discard replaced storage");
            CHECK(!st->pipe_pending && !st->pipe_pending_bytes
                  && retro_atomic_load_acquire_int(&st->pipe_gen) == gen + 1
                  && !retro_atomic_load_acquire_int(&st->pipe_stalled),
                  "discard did not cancel output/notify progress");
            CHECK(retro_spsc_read_avail(&st->pipe_ring) == (queued - 1) * st->pipe_frame_bytes,
                  "discard released wrong source count");
            CHECK(audio_pipeline_stretch_next(st->pipe_transport, 0, 17, &block)
                  && !block.frames && block.reset_serial == serial + 1,
                  "discard retained output or epoch");
            gen = retro_atomic_load_acquire_int(&st->pipe_gen);
            CHECK(audio_driver_pipeline_transport_discard(0), "zero discard failed");
            CHECK(retro_atomic_load_acquire_int(&st->pipe_gen) == gen && retro_spsc_read_avail(&st->pipe_ring)
                  == (queued - 1) * st->pipe_frame_bytes, "zero discard released source");
            CHECK(audio_driver_pipeline_transport_discard(queued - 1), "remaining discard failed");
            CHECK(!retro_spsc_read_avail(&st->pipe_ring), "discard did not empty source");
            for (j = 0; j < 17 * st->pipe_channels; j++)
               if (floating) input.f[j] = -0.25f; else input.i[j] = -8192;
            CHECK(retro_spsc_write_frames(&st->pipe_ring, &input, 17, st->pipe_frame_bytes) == 17,
                  "discard restart source");
            CHECK(audio_pipeline_stretch_next(st->pipe_transport, 17, 17, &block)
                  && block.frames == 17, "discard restart output");
            CHECK(!memcmp(block.data, &input, 17 * st->pipe_frame_bytes), "discard retained history");
            audio_driver_deinit_internal(true);
         }
   printf("native transport discard: 8 cases, %u failures\n", failures - before);
}

static void native_render_cases(void)
{
   unsigned floating, wide, hq, before = failures;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
         for (hq = 0; hq < 2; hq++)
         {
            size_t dry = native_render_case(floating, wide, hq, false);
            size_t wet = native_render_case(floating, wide, hq, true);
            CHECK(dry == wet, "LPF changed transport duration");
         }
   printf("native WSOLA frontend render: 48 runs, %u failures\n", failures - before);
}

static void canonical_reserve_cases(void)
{
   static union { float f[4097 * 8]; int16_t i[4097 * 8]; } input;
   static const size_t batches[] = {1, 17, 1024, 4097};
   audio_driver_state_t *st = &audio_driver_st;
   unsigned floating, wide, n, before = failures;
   for (floating = 0; floating < 2; floating++)
      for (wide = 0; wide < 2; wide++)
      {
         size_t frames = 0;
         CHECK(pipe_up(floating, floating), "canonical direct stand-up");
         canonical_reallocations = 0; canonical_track = true;
         canonical_fail = true;
         for (n = 0; n < ARRAY_SIZE(batches); n++)
         {
            CHECK(audio_driver_multi_pipe(st, &input, batches[n], wide ? 8 : 6,
                  wide ? AUDIO_LAYOUT_7POINT1 : AUDIO_LAYOUT_5POINT1, floating),
                  "canonical reserved publish");
            frames += batches[n];
         }
         canonical_track = canonical_fail = false;
         CHECK(!canonical_reallocations, "canonical direct publish allocated staging");
         CHECK(retro_spsc_read_avail(&st->pipe_ring) == frames * st->pipe_frame_bytes,
               "reserved callback lost source frames");
         audio_driver_deinit_internal(true);
      }
   printf("canonical allocation-free publish: 4 cases, %u failures\n", failures - before);
}

#include "transport_quality.h"

static void inline_transport_cases(void)
{
   static const float durations[] = {4.0f, 2.0f, 1.0f, 0.5f, 0.03125f};
   union { float f[257 * 2]; int16_t i[257 * 2]; } input;
   unsigned floating, speed, before = failures;
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings = config_get_ptr();
   for (floating = 0; floating < 2; floating++)
      for (speed = 0; speed < 5; speed++)
      {
         size_t submitted = 0, f, count;
         double duration = durations[speed], expected;
         size_t total = (size_t)(16384 * (duration < 1 ? 1 / duration : 1));
         struct audio_inline_transport *saved;
         CHECK(up(floating, AUDIO_LAYOUT_STEREO, floating), "inline stand-up");
         if (!floating)
         {
            settings->bools.audio_fastpath_s16 = true;
            st->resampler_data_int16 = audio_driver_int16_resampler_new(st);
            st->resampler_int16_process = sinc_resampler_int16_process;
            st->resampler_int16_free = sinc_resampler_int16_free;
            st->resampler_int16_reset = sinc_resampler_int16_reset;
         }
         snap_pause(false);
         settings->bools.audio_time_stretch = false;
         settings->bools.audio_time_stretch_lowpass = false;
         CHECK(audio_driver_transport_configure(settings) && !st->inline_transport,
               "disabled inline allocated state");
         settings->bools.audio_time_stretch = true;
         settings->bools.audio_time_stretch_lowpass = false;
         transport_fail_output = true;
         CHECK(!audio_driver_transport_configure(settings) && !st->inline_transport,
               "failed inline allocation retained state");
         transport_fail_output = false;
         CHECK(audio_driver_transport_configure(settings) && st->inline_transport,
               "inline configuration did not activate");
         saved = st->inline_transport;
         if (!saved) return;
         settings->floats.slowmotion_ratio = durations[speed];
         /* Controlled duration exercises both tempo directions independent of wall time. */
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_SLOWMOTION;
         audio_driver_publish_runloop();
         while (submitted < total)
         {
            size_t n = total - submitted;
            if (n > 257) n = 257;
            for (f = 0; f < n; f++)
            {
               int16_t v = (int16_t)(12000 * sin(2 * M_PI * 440 * (submitted + f) / 44100.0));
               if (floating)
               {
                  input.f[2 * f] = v / 32768.0f;
                  input.f[2 * f + 1] = -v / 32768.0f;
               }
               else { input.i[2 * f] = v; input.i[2 * f + 1] = -v; }
            }
            CHECK((floating ? audio_driver_sample_batch_float(input.f, n)
                     : audio_driver_sample_batch(input.i, n)) == n, "inline source accounting");
            CHECK(!audio_stretch_stream_peek(saved->stream, &count) && !count,
                  "inline retained borrowed callback storage");
            submitted += n;
         }
         expected = total * duration * st->src_ratio_orig;
         CHECK(fabs((double)cap_frames - expected) < 1024 * (1 + duration) * st->src_ratio_orig,
               "inline duration %.5f: %u expected %.1f", duration, (unsigned)cap_frames, expected);
         CHECK(cap_frames > 8192, "inline capture too short");
         if (cap_frames > 8192)
         {
            double own = tone_energy(cap + 2048, cap_frames - 2048, 2, 0, 440);
            CHECK(own > 0.01 && own > 20 * tone_energy(cap + 2048, cap_frames - 2048, 2, 0, 660),
                  "inline pitch changed at duration %.5f: %.6f", duration, own);
         }
         CHECK(st->stat_core_is_float == floating && st->stat_frontend_is_float == floating,
               "inline native lane changed");
         CHECK(audio_driver_stop() && audio_stretch_stream_quiescent(saved->stream), "inline stop retained tail");
         CHECK(audio_driver_start(false), "inline restart");
         CHECK(!audio_driver_inline_flush(st, 8.0f, &input, 34, floating, true, false)
               && saved->bypassed, "unsupported inline duration did not fall back");
         CHECK(audio_driver_inline_flush(st, 1.0f, &input, 34, floating, false, false)
               && !saved->bypassed && st->inline_transport == saved, "inline fallback did not recover");
         st->core_layout = AUDIO_LAYOUT_5POINT1;
         st->extra.pending = true;
         CHECK(!audio_driver_inline_flush(st, 1.0f, &input, 34, floating, false, false), "wide inline did not fall back");
         CHECK(st->extra.pending, "inline fallback canceled prepared extra channels");
         st->extra.pending = false;
         st->core_layout = AUDIO_LAYOUT_STEREO;
         CHECK(!audio_driver_inline_flush(st, 1.0f, &input, 34, !floating, false, false), "format mismatch did not fall back");
         settings->bools.audio_fastforward_speedup = true;
         settings->bools.audio_time_stretch_lowpass = true;
         audio_driver_publish_runloop();
         CHECK(audio_driver_inline_flush(st, 0.5f, &input, 34, floating, true, false)
               && !audio_speed_lpf_quiescent(&saved->lpf), "inline speed LPF inactive");
         st->last_flush_time = 0;
         audio_driver_inline_flush(st, 1.0f, &input, 34, floating, false, true);
         CHECK(st->last_flush_time > 0, "inline output reset source cadence");
         audio_driver_deinit_internal(true);
         CHECK(!st->inline_transport, "inline teardown retained state");
      }
   runloop_state_get_ptr()->flags = 0;
   settings->floats.slowmotion_ratio = 1;
   settings->bools.audio_time_stretch = settings->bools.audio_time_stretch_lowpass = false;
   settings->bools.audio_fastforward_speedup = false;
   audio_driver_publish_runloop();
   printf("inline native transport: 10 cases, %u failures\n", failures - before);
}

static void inline_hold_frame(const float *input)
{
   fake_now += (retro_time_t)(735 * 1000000.0 / 44100.0) / 2;
   CHECK(audio_driver_sample_batch_float(input, 735) == 735, "hold source accounting");
   audio_driver_frame_end();
}

/* A gap inside a fast-forward hold, with Speedup off so only the
 * stretch follows the measured speed. A pause is not measured at all:
 * the estimate holds the hold's speed through it. A stall seeds it
 * again, so the stretch stays on. After a slow spell the stretch is
 * back within a few frames, not once fast-forward is released. */
static void inline_hold_gap_case(bool pause, bool slow)
{
   static float input[735 * 2];
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings = config_get_ptr();
   unsigned before = failures;
   int i, last_off = -1, drift = -1;
   double speed;
   size_t f;
   for (f = 0; f < 735; f++)
      input[2 * f] = input[2 * f + 1] = 0.3f * (float)sin(2 * M_PI * 441 * f / 44100.0);
   CHECK(up(true, AUDIO_LAYOUT_STEREO, true), "hold stand-up");
   settings->bools.audio_time_stretch = true;
   settings->bools.audio_time_stretch_lowpass = false;
   settings->bools.audio_fastforward_speedup = false;
   settings->floats.fastforward_ratio = 2.0f;
   CHECK(audio_driver_transport_configure(settings) && st->inline_transport,
         "hold inline configuration");
   if (!st->inline_transport)
   {
      settings->bools.audio_time_stretch = false;
      settings->floats.fastforward_ratio = 0.0f;
      audio_driver_deinit_internal(true);
      return;
   }
   fake_now   = 1000000;
   fake_clock = true;
   runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   for (i = 0; i < 64; i++)
      inline_hold_frame(input);
   CHECK(!st->inline_transport->bypassed, "inline stretch did not follow a 2x hold");
   speed = (double)st->avg_flush_delta / st->avg_expected_delta;
   /* A pause shorter than a gap: measured, it would read as a slower
    * hold without ever leaving the stretch's range. */
   if (pause)
   {
      audio_driver_pause_fade(true);
      fake_now += 125000;
      audio_driver_pause_fade(false);
   }
   else if (slow)
   {
      /* 0.2x, each interval under a gap, until the estimate leaves
       * the stretch's range. */
      for (i = 0; i < 64 && !st->inline_transport->bypassed; i++)
      {
         fake_now += (retro_time_t)(735 * 1000000.0 / 44100.0) * 9 / 2;
         inline_hold_frame(input);
      }
      CHECK(st->inline_transport->bypassed,
            "inline slow spell stayed in the stretch's range");
   }
   else
      fake_now += 3 * 1000000;
   for (i = 0; i < 64; i++)
   {
      inline_hold_frame(input);
      if (st->inline_transport->bypassed)
         last_off = i;
      if (fabs((double)st->avg_flush_delta / st->avg_expected_delta - speed)
            > speed * 0.05)
         drift = i;
   }
   if (pause)
   {
      CHECK(last_off < 0, "inline stretch off %d frames after a pause",
            last_off + 1);
      CHECK(drift < 0, "inline pause measured: off the hold's speed until %d",
            drift);
   }
   else if (slow)
      CHECK(last_off < 8, "inline stretch still off %d frames after a slow spell",
            last_off + 1);
   else
      CHECK(last_off < 0, "inline stretch off %d frames after a stall",
            last_off + 1);
   fake_clock = false;
   runloop_state_get_ptr()->flags = 0;
   settings->bools.audio_time_stretch = false;
   settings->floats.fastforward_ratio = 0.0f;
   audio_driver_publish_runloop();
   audio_driver_deinit_internal(true);
   printf("inline fast-forward %s: %u failures\n",
         pause ? "pause" : slow ? "slow spell" : "stall", failures - before);
}

/* A core that submits from a thread of its own, without the threaded
 * pipeline, while the main thread ends frames, releases and holds
 * fast-forward and pauses. The submitting thread measures the hold's
 * speed (last_flush_time and the averages), so no other thread may
 * write them: the frame end, a pause and a stop ask for the reset, and
 * the submitter carries it out before its next measurement. Judged by
 * ThreadSanitizer; the checks below are what the reset must still do. */
static float core_thread_input[735 * 2];
static retro_atomic_int_t core_thread_frames, core_thread_done;
static void core_thread_hold(void *data)
{
   int i;
   (void)data;
   for (i = 0; i < 600; i++)
   {
      audio_driver_sample_batch_float(core_thread_input, 735);
      retro_atomic_fetch_add_int(&core_thread_frames, 1);
      /* Wait a millisecond per batch, as the main thread does per
       * frame. With only a yield, a fast CPU submits all 600 before
       * the main thread ends its sixth frame, and the check "the main
       * thread ended frames beside it" fails. */
      retro_sleep(1);
   }
   retro_atomic_store_release_int(&core_thread_done, 1);
}

static void inline_core_thread_case(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   unsigned before          = failures;
   unsigned step            = 0;
   sthread_t *th;
   size_t f;
   for (f = 0; f < 735; f++)
      core_thread_input[2 * f] = core_thread_input[2 * f + 1]
         = 0.3f * (float)sin(2 * M_PI * 441 * f / 44100.0);
   CHECK(up(true, AUDIO_LAYOUT_STEREO, true), "core thread stand-up");
   settings->bools.audio_time_stretch         = true;
   settings->bools.audio_time_stretch_lowpass = false;
   settings->bools.audio_fastforward_speedup  = false;
   settings->floats.fastforward_ratio         = 2.0f;
   CHECK(audio_driver_transport_configure(settings) && st->inline_transport,
         "core thread inline configuration");
   fake_clock = false;
   runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   retro_atomic_int_init(&core_thread_frames, 0);
   retro_atomic_int_init(&core_thread_done, 0);
   th = sthread_create(core_thread_hold, NULL);
   CHECK(th != NULL, "core thread started");
   while (th && !retro_atomic_load_acquire_int(&core_thread_done))
   {
      /* Hold, release, hold, pause and resume, a frame end each. */
      switch (step++ % 5)
      {
         case 0: case 2:
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
            break;
         case 1:
            runloop_state_get_ptr()->flags = 0;
            break;
         case 3:
            audio_driver_pause_fade(true);
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION
               | RUNLOOP_FLAG_PAUSED;
            break;
         case 4:
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
            audio_driver_pause_fade(false);
            break;
      }
      audio_driver_frame_end();
      retro_sleep(1);
   }
   if (th)
      sthread_join(th);
   CHECK(retro_atomic_load_acquire_int(&core_thread_frames) == 600,
         "the core thread's audio was all taken");
   CHECK(step > 5, "the main thread ended frames beside it");
   runloop_state_get_ptr()->flags = 0;
   settings->bools.audio_time_stretch = false;
   settings->floats.fastforward_ratio = 0.0f;
   audio_driver_publish_runloop();
   audio_driver_deinit_internal(true);
   printf("inline core thread: %u failures\n", failures - before);
}

#include "inline_wide.h"
#include "producer_spans.h"

static void float_fold_dispatch_case(uint64_t features, unsigned layout)
{
   static const uint32_t bits[] = {
#ifdef __FAST_MATH__
      0, /* Scalar and vector folds may disagree on the sign of zero. */
#else
      0x80000000u,
#endif
      0x7fc01234u, 0x7f800000u, 0xff800000u,
      0x37800000u, 0xb7800000u, 0x3f800000u, 0xbf800000u,
      0x3e800000u, 0xbe800000u, 0x3fc00000u, 0xbfc00000u
   };
   enum { count = 19, stride = AUDIO_PIPE_CANON_CHANNELS };
   union { float f[count * stride + 2]; int16_t i[count * stride + 2]; } result[2];
   unsigned channels = audio_layout_channels(layout);
   float input[count * 8 + 1];
   unsigned n, mode, pass;
   for (n = 0; n < count * channels; n++)
      input[1 + n] = ((int)(n * 9193u % 65536) - 32768) / 32768.0f;
   /* One special value per frame, including zero-weight channels. */
   for (n = 0; n < ARRAY_SIZE(bits); n++)
      memcpy(input + 1 + n * channels + n % channels, bits + n, sizeof(float));
   for (mode = 0; mode < 6; mode++)
      for (n = 0; n <= count; n++)
      {
         memset(result, 0xa5, sizeof(result));
         for (pass = 0; pass < 2; pass++)
         {
            void *dst = mode & 1 ? (void*)(result[pass].f + 1)
                                 : (void*)(result[pass].i + 1);
            audio_upmix_init_simd(pass ? features : 0);
            if (mode >= 4)
               audio_downmix_rewind(dst, mode & 1, input + 1, true,
                     n, layout, channels);
            else if (mode == 1)
               audio_downmix_f32((float*)dst, input + 1, n, layout, channels);
            else
               audio_downmix_wide(dst, mode & 1, input + 1, true,
                     n, layout, channels, mode < 2 ? 2 : stride);
         }
         CHECK(!memcmp(result, result + 1, sizeof(result[0])),
               "float fold mask %x changed mode %u at %u frames", layout, mode, n);
      }
}

static void surround_pcm_dispatch_case(uint64_t features, unsigned layout)
{
   enum { count = 257, stride = AUDIO_PIPE_CANON_CHANNELS };
   unsigned channels = audio_layout_channels(layout);
   int16_t input[count * 8 + 1];
   union { float f[count * stride + 2]; int16_t i[count * stride + 2]; } result[2];
   unsigned base, mode, pass, j;
   /* Sweep every center or rear value against both clipping limits and changing
    * front samples. Vary the final SIMD group's remainder as well. */
   for (base = 0; base < 65536; base += 254)
   {
      unsigned n = 254 + (base / 254) % 4;
      for (j = 0; j < n; j++)
      {
         int16_t *p = input + 1 + j * channels;
         p[0] = j & 1 ? INT16_MIN : INT16_MAX;
         p[1] = (int16_t)(j * 9193u + base);
         if (channels == 5 || channels == 7)
         {
            p[2] = j & 2 ? (int16_t)(base + j) : (int16_t)(j * 3319u);
            p++;
         }
         else if (channels >= 6)
         {
            /* Exercise cancellation after the weighted sum exceeds s16.
             * The LFE channel must have no effect on either output. */
            p[2] = j & 2 ? (int16_t)(base + j) : (int16_t)(j * 3319u);
            p[3] = (int16_t)(base * 17u + j * 777u);
            p += 2;
         }
         p[2] = (int16_t)(base + j);
         if (channels > 3)
            p[3] = (int16_t)(65535u - base - j);
         if (channels == 7 || channels == 8)
         {
            /* Aligned peaks overflow a 32-bit Q15 accumulator. Also
             * vary the side pair independently to catch slot swaps. */
            p[4] = j & 2 ? p[2] : (int16_t)(base - j * 739u);
            p[5] = j & 2 ? p[3] : (int16_t)(base + j * 971u);
         }
      }
      for (mode = 0; mode < 6; mode++)
      {
         memset(result, 0xa5, sizeof(result));
         for (pass = 0; pass < 2; pass++)
         {
            void *dst = mode & 1 ? (void*)(result[pass].f + 1)
                                 : (void*)(result[pass].i + 1);
            audio_upmix_init_simd(pass ? features : 0);
            if (mode >= 4)
               audio_downmix_rewind(dst, mode & 1, input + 1, false,
                     n, layout, channels);
            else if (mode >= 2)
               audio_downmix_wide(dst, mode & 1, input + 1, false,
                     n, layout, channels, stride);
            else if (mode)
               audio_downmix_s16_to_float((float*)dst, input + 1,
                     n, layout, channels, 1.25f);
            else
               audio_downmix_s16((int16_t*)dst, input + 1, n, layout, channels);
         }
         CHECK(!memcmp(result, result + 1, sizeof(result[0])),
               "PCM fold mask %x changed mode %u at %u", layout, mode, base);
      }
   }
}

static void gather_fronts_case(void)
{
   int16_t input[8 * 17 + 1], output[2 * 17 + 2];
   float mixed[36], synth[34];
   unsigned ch, n, i;
   for (i = 0; i < 34; i++)
      synth[i] = ((int)i - 13) / 32.0f;
   for (i = 0; i < 8 * 17 + 1; i++)
      input[i] = (int16_t)(i * 5917);
   for (ch = 3; ch <= 8; ch++)
      for (n = 0; n <= 17; n++)
      {
         mixed[0] = mixed[2 * n + 1] = 9.0f;
         audio_gather_pcm_pair_f32(mixed + 1, input + 1, ch, n, 1.75f, synth, true);
         CHECK(mixed[0] == 9.0f && mixed[2 * n + 1] == 9.0f, "mixed pair bounds");
         for (i = 0; i < 2 * n; i++)
            CHECK(mixed[i + 1] == input[1 + (i / 2) * ch + i % 2]
                  * (1.75f / 32768.0f) + synth[i] * 1.75f, "mixed pair gather");
         output[0] = output[2 * n + 1] = 123;
         audio_gather_fronts_s16(output + 1, input + 1, ch, n);
         CHECK(output[0] == 123 && output[2 * n + 1] == 123, "front pair bounds");
         for (i = 0; i < 2 * n; i++)
            CHECK(output[i + 1] == input[1 + (i / 2) * ch + i % 2],
                  "front pair gather");
      }
}

static void runtime_simd_case(void)
{
   uint64_t features = cpu_features_get();
   int16_t pcm[30], scalar[10], selected[10];
   float input[30];
   unsigned i;
   for (i = 0; i < 30; i++)
   {
      pcm[i] = (int16_t)(i * 5917);
      input[i] = pcm[i] / 32768.0f;
   }
   audio_upmix_init_simd(0);
   CHECK(!audio_upmix_simd_enabled, "zero feature mask enabled SIMD");
   gather_fronts_case();
   canonical_prefix_case();
   stereo_widen_blocks_case();
   canonical_widen_case();
   canonical_narrow_case();
   audio_downmix_s16(scalar, pcm, 5, AUDIO_LAYOUT_5POINT1, 6);
   audio_upmix_init_simd(features);
#if defined(__SSE2__)
   CHECK(audio_upmix_simd_enabled == !!(features & RETRO_SIMD_SSE2), "SSE2 dispatch");
#elif defined(AUDIO_HAVE_NEON)
   CHECK(audio_upmix_simd_enabled == !!(features & RETRO_SIMD_NEON), "NEON dispatch");
#elif defined(__ALTIVEC__)
   CHECK(audio_upmix_simd_enabled == !!(features & RETRO_SIMD_VMX), "VMX dispatch");
#endif
   gather_fronts_case();
   canonical_prefix_case();
   stereo_widen_blocks_case();
   audio_downmix_s16(selected, pcm, 5, AUDIO_LAYOUT_5POINT1, 6);
   CHECK(!memcmp(scalar, selected, sizeof(scalar)), "PCM dispatch changed fold");
   audio_upmix_init_simd(0);
   audio_downmix_f32_to_s16(scalar, input, 5, AUDIO_LAYOUT_5POINT1, 6);
   audio_upmix_init_simd(features);
   audio_downmix_f32_to_s16(selected, input, 5, AUDIO_LAYOUT_5POINT1, 6);
   CHECK(!memcmp(scalar, selected, sizeof(scalar)), "float dispatch changed fold");
   float_fold_dispatch_case(features, AUDIO_SPEAKER_FRONT_CENTER);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_STEREO);
   float_fold_dispatch_case(features, AUDIO_SPEAKER_FRONT_CENTER |
         AUDIO_SPEAKER_LOW_FREQUENCY);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_QUAD);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_5POINT1);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_5POINT1_SURROUND);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_7POINT1);
   float_fold_dispatch_case(features, AUDIO_LAYOUT_STEREO |
         AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_QUAD);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_5POINT1);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_5POINT1_SURROUND);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY);
   surround_pcm_dispatch_case(features, AUDIO_LAYOUT_7POINT1);
}

int main(void)
{
   /* One case at a time, for when a single one is being worked on:
    * DM_ONLY=ac3 runs the bitstream case alone. */
   const char *only = getenv("DM_ONLY");
#define RUN(tag, call) do { if (!only || strstr(only, tag)) { call; } } while (0)
   printf("discrete multi-channel:\n");
#ifdef __SSE2__
   RUN("discretepack", discrete_pack_case());
#endif
   RUN("rewindframes", rewind_frame_cases());
   RUN("multireverse", multi_rewind_cases());
   RUN("mixedreverse", rewind_mixed_cases());
   RUN("reverseboundary", rewind_boundary_cases());
   RUN("statereverse", rewind_state_cases());
   RUN("independentlpf", independent_lpf_cases());
   RUN("rawspeed", raw_speed_cases());
   RUN("producerspans", producer_span_cases());
   RUN("unityclamp", unity_clamp_cases());
   RUN("bufferingcallback", callback_buffering_case());
   RUN("menutiming", menu_timing_cases());
   RUN("inlinewide", inline_wide_cases());
   RUN("inlineformat", inline_format_cases());
   RUN("callbackcontinuity", inline_callback_cases());
   RUN("inline", inline_transport_cases());
   RUN("inlinehold", inline_hold_gap_case(true, false));
   RUN("inlinehold", inline_hold_gap_case(false, false));
   RUN("inlinehold", inline_hold_gap_case(false, true));
   RUN("inlinethread", inline_core_thread_case());
   RUN("canonicalreserve", canonical_reserve_cases());
   RUN("transportowner", transport_owner_cases());
   RUN("transportdiscard", transport_discard_cases());
   RUN("transportquality", transport_quality_cases());
   RUN("transportsettings", transport_settings_cases());
   RUN("transportrequest", transport_request_cases());
   RUN("transportscheduler", transport_scheduler_cases());
   RUN("nativerender", native_render_cases());
   RUN("srcreset", resampler_discontinuity_cases());
   RUN("ratechange", rate_change_extras_case(true));
   RUN("ratechange", rate_change_extras_case(false));
   RUN("suspended", suspended_multichannel_case(true, true));
   RUN("suspended", suspended_multichannel_case(false, true));
   RUN("suspended", suspended_multichannel_case(true, false));
   RUN("suspended", suspended_multichannel_case(false, false));
   RUN("prefix", runtime_simd_case());
   RUN("prefix", canonical_widen_case());
   RUN("prefix", packed_prefix_wrap_case());
   RUN("prefix", stereo_narrow_wrap_case());
   RUN("prefix", canonical_narrow_case());
   RUN("prefix", canonical_prefix_case());
   RUN("pending", pending_lifecycle_case(false));
   RUN("pending", pending_lifecycle_case(true));
   RUN("pending", pending_surround_pair_case(false, true, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD));
   RUN("pending", pending_surround_pair_case(false, true, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND));
   RUN("pending", pending_surround_pair_case(false, true, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1));
   RUN("pending", pending_surround_pair_case(false, true, AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1));
   RUN("pending", pending_surround_pair_case(false, false, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD));
   RUN("pending", pending_surround_pair_case(true, true, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD));
   RUN("pending", pending_surround_pair_case(false, false, AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1));
   RUN("pending", pending_surround_pair_case(true, true, AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1));
   RUN("pending", pending_surround_pair_case(false, false, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND));
   RUN("pending", pending_surround_pair_case(false, false, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1));
   RUN("pending", pending_surround_pair_case(true, true, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1_SURROUND));
   RUN("pending", pending_identity_case(false));
   RUN("pending", pending_identity_case(true));
   RUN("pending", pending_output_case(false, false));
   RUN("pending", pending_output_case(true, false));
   RUN("pending", pending_output_case(false, true));
   RUN("pending", pending_output_case(true, true));
   RUN("epoch", layout_epoch_pressure_case(false));
   RUN("epoch", layout_epoch_pressure_case(true));
   RUN("epoch", layout_epoch_case(false, false));
   RUN("epoch", layout_epoch_case(true, false));
   RUN("epoch", layout_epoch_case(false, true));
   RUN("epoch", layout_epoch_case(true, true));
   RUN("wrap", wide_wrap_case(false));
   RUN("wrap", wide_wrap_case(true));
   RUN("fullring", full_wide_ring_case(false));
   RUN("fullring", full_wide_ring_case(true));
   RUN("wideformat", stereo_ring_format_case(false, true));
   RUN("wideformat", stereo_ring_format_case(true, false));
   RUN("wideformat", stereo_ring_format_case(false, false));
   RUN("wideformat", stereo_ring_format_case(true, true));
   RUN("canonical", bounded_canonical_case(true));
   RUN("canonical", bounded_canonical_case(false));
   RUN("large", large_inline_batch_case(true, false));
   RUN("large", large_inline_batch_case(false, false));
   RUN("discrete", discrete_case(true, true));
   RUN("discrete", discrete_case(false, false));
   RUN("discrete", discrete_case(false, true));
   RUN("discrete", discrete_case(true, false));
   RUN("extras",   extras_allocation_case(true, true));
   RUN("extras",   extras_allocation_case(true, false));
   RUN("extras",   extras_allocation_case(false, true));
   RUN("extras",   extras_allocation_case(false, false));
   RUN("threaded", threaded_case(true, true));
   RUN("threaded", threaded_case(false, false));
   RUN("threaded", stereo_on_wide_ring_case());
   RUN("record",   record_case());
   RUN("rawcapture", check_packed_pcm_identity());
   RUN("rawcapture", remapped_pcm_identity_case());
   RUN("rawcapture", check_muted_fronts());
   RUN("rawcapture", check_wide_pcm_destination());
   RUN("rawcapture", check_wide_pcm_unity());
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
   RUN("rawcapture", check_wide_float_gain());
#endif
   RUN("rawcapture", record_folded_playback_case(false, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_STEREO));
   RUN("rawcapture", record_folded_playback_case(false, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1));
   RUN("rawcapture", record_folded_playback_case(false, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_STEREO));
   RUN("rawcapture", record_folded_playback_case(false, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1));
   RUN("rawcapture", record_folded_playback_case(false, AUDIO_SPEAKER_FRONT_CENTER, AUDIO_LAYOUT_STEREO));
   RUN("rawcapture", record_folded_playback_case(false, AUDIO_SPEAKER_FRONT_CENTER, AUDIO_LAYOUT_5POINT1));
   RUN("rawcapture", record_folded_playback_case(true, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_STEREO));
   RUN("rawcapture", record_folded_playback_case(true, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1));
   RUN("rawcapture", record_folded_playback_case(true, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_STEREO));
   RUN("rawcapture", record_folded_playback_case(true, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1));
   RUN("rawcapture", record_folded_playback_case(true, AUDIO_SPEAKER_FRONT_CENTER, AUDIO_LAYOUT_STEREO));
   RUN("rawcapture", record_folded_playback_case(true, AUDIO_SPEAKER_FRONT_CENTER, AUDIO_LAYOUT_5POINT1));
   RUN("recordentry", record_stereo_entry_case(0, AUDIO_LAYOUT_STEREO));
   RUN("recordentry", record_stereo_entry_case(0, AUDIO_LAYOUT_5POINT1));
   RUN("recordentry", record_stereo_entry_case(0, AUDIO_LAYOUT_7POINT1));
   RUN("recordentry", record_stereo_entry_case(1, AUDIO_LAYOUT_STEREO));
   RUN("recordentry", record_stereo_entry_case(1, AUDIO_LAYOUT_5POINT1));
   RUN("recordentry", record_stereo_entry_case(1, AUDIO_LAYOUT_7POINT1));
   RUN("recordentry", record_stereo_entry_case(2, AUDIO_LAYOUT_STEREO));
   RUN("recordentry", record_stereo_entry_case(2, AUDIO_LAYOUT_5POINT1));
   RUN("recordentry", record_stereo_entry_case(2, AUDIO_LAYOUT_7POINT1));
   RUN("ac3",      ac3_bitstream_case());
   RUN("virtual",  virtual_pcm_identity_case(false));
   RUN("virtual",  virtual_pcm_identity_case(true));
   RUN("virtual",  virtual_surround_case());
   RUN("fold",     float_fold_rounding_case());
   RUN("fold",     pcm_fold_case());
   RUN("fold",     mono_pcm_fold_case());
   RUN("fold",     stereo_lfe_pcm_fold_case());
   RUN("fold",     wide_fold_case());
   RUN("fold",     fold_case());
   RUN("ringfold", stereo_ring_fold_case(false, false, false));
   RUN("ringfold", stereo_ring_fold_case(true, true, false));
   RUN("ringfold", stereo_ring_fold_case(false, true, false));
   RUN("ringfold", stereo_ring_fold_case(true, false, false));
   RUN("ringfold", stereo_ring_fold_case(false, false, true));
   RUN("ringfold", stereo_ring_fold_case(true, true, true));
   RUN("ringfold", stereo_ring_fold_case(false, true, true));
   RUN("ringfold", stereo_ring_fold_case(true, false, true));
   {
      unsigned b;
      for (b = 0; b < UFOLD_COUNT; b++)
         RUN("unthreadedfold", unthreaded_fold_case((enum unthreaded_fold_branch)b));
   }
   RUN("fold",     large_inline_batch_case(true, true));
   RUN("fold",     large_inline_batch_case(false, true));
   audio_driver_deinit_internal(true);
   owned_free();
   table_parents_free();
   free(cap); free(rec_cap);
   if (failures) { printf("%u failure(s)\n", failures); return 1; }
   printf("discrete multi-channel: a core's channels reach their speakers as they are\n");
   return 0;
}
