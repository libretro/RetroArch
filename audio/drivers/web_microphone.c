#include <string.h>
#include <retro_math.h>
#include "../common/mic_blocks.h"

int RWebMicAvailable(void);
void RWebMicState(unsigned rate, int tag, void *take, void *head, void *tail,
      void *blocks, unsigned stride, unsigned count, unsigned frames);

/* Process lifetime: a permission prompt or a worklet completion can
 * outlive the requesting core. Each publication carries its take. */
static mic_blocks_t web_mic_queue;
static unsigned web_mic_rate;

static void *web_mic_init(void) { return RWebMicAvailable() ? &microphone_web : NULL; }
static void web_mic_free(void *ctx) {}
static void *web_mic_open(void *ctx, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   if (!ctx || !new_rate || (device && *device && strcmp(device, "default")))
      return NULL;
   web_mic_rate = rate >= 8000 && rate <= 96000 ? rate : 48000;
   *new_rate = web_mic_rate;
   return &web_mic_queue;
}

static bool web_mic_state(void *handle, bool active)
{
   mic_blocks_t *q = (mic_blocks_t*)handle;
   int take;
   if (!q)
      return false;
   take = retro_atomic_load_acquire_int(&q->take);
   if ((bool)(take & 1) != active)
   {
      mic_blocks_state(q, active);
      RWebMicState(web_mic_rate, retro_atomic_load_acquire_int(&q->take),
            (void*)&q->take, (void*)&q->head, (void*)&q->tail, q->block,
            sizeof(q->block[0]), MIC_BLOCK_COUNT, MIC_BLOCK_FRAMES);
   }
   return true;
}

static bool web_mic_start(void *ctx, void *m) { return web_mic_state(m, true); }
static bool web_mic_stop(void *ctx, void *m) { return web_mic_state(m, false); }
static void web_mic_close(void *ctx, void *m) { web_mic_state(m, false); }
static bool web_mic_alive(const void *ctx, const void *m)
{
   return m && (retro_atomic_load_acquire_int(&web_mic_queue.take) & 1);
}

microphone_driver_t microphone_web = {
   web_mic_init, web_mic_free, mic_blocks_read, "webaudio", NULL, NULL,
   web_mic_open, web_mic_close, web_mic_alive, web_mic_start, web_mic_stop,
   mic_blocks_float, NULL, NULL, mic_blocks_release, true, mic_blocks_borrow
};
