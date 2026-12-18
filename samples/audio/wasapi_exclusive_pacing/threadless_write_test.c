/* A full exclusive ring is drained by the writer when its event is ready. */
#undef HAVE_THREADS
#include "wasapi_sim.c"

static bool reject_release;
static unsigned fail_on_release;
static BYTE period[IEC61937_AC3_BURST_BYTES / 2];

static HRESULT get_period(IAudioRenderClient *client, UINT32 frames, BYTE **dest)
{
   (void)client;
   *dest = period;
   return (frames == 2 || frames == 768) ? S_OK : E_FAIL;
}

static HRESULT release_period(IAudioRenderClient *client, UINT32 frames, DWORD flags)
{
   (void)client;
   if (fail_on_release && !--fail_on_release)
      return E_FAIL;
   return !reject_release && (frames == 2 || frames == 768) && !flags ? S_OK : E_FAIL;
}

static int ac3_retry(IAudioRenderClient *renderer)
{
   wasapi_t w = {0};
   static float input[1536 * 2];
   float accumulator[1536 * 2];
   BYTE frame[RAC3_MAX_FRAME_BYTES];
   BYTE first[IEC61937_AC3_BURST_BYTES];
   void *region = NULL;
   unsigned type;
   size_t payload;
   int passed;
   w.flags = WASAPI_FLG_RUNNING | WASAPI_FLG_EXCLUSIVE | WASAPI_FLG_NONBLOCK;
   w.renderer = renderer;
   w.frame_size = 4;
   w.engine_buffer_size = sizeof(period);
   w.fifo_size = sizeof(first);
   if (!retro_spsc_init(&w.ring, w.fifo_size))
      return 0;
   w.ac3 = rac3_encoder_new(48000, AUDIO_LAYOUT_STEREO, 256);
   w.ac3_frame = frame;
   w.ac3_in = accumulator;
   w.ac3_frame_size = 2 * sizeof(float);
   w.write_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   passed = w.ac3 && audio_wasapi.write_begin(&w, sizeof(input), &region) == sizeof(input) &&
         region == accumulator && audio_wasapi.write_end(&w, 0) == 0 &&
         audio_wasapi.write_begin(&w, sizeof(input), &region) == sizeof(input);
   if (passed)
      memset(region, 0, sizeof(input));
   passed = passed && audio_wasapi.write_end(&w, sizeof(input)) == sizeof(input) &&
         retro_spsc_peek(&w.ring, first, sizeof(first)) == sizeof(first) &&
         iec61937_probe(first, sizeof(first), &type, &payload) && type == IEC61937_AC3 &&
         wasapi_write(&w, input, sizeof(input)) == 0 &&
         audio_wasapi.write_begin(&w, sizeof(input), &region) == sizeof(input) - w.ac3_frame_size;
   if (passed)
      memset(region, 0, sizeof(input) - w.ac3_frame_size);
   passed = passed && audio_wasapi.write_end(&w, sizeof(input) - w.ac3_frame_size) ==
         (ssize_t)(sizeof(input) - w.ac3_frame_size);
   SetEvent(w.write_event);
   passed = passed && wasapi_write(&w, input, w.ac3_frame_size) == 0 &&
         !memcmp(period, first, sizeof(period));
   /* The ring has half a burst free, but the partial PCM block already
    * accounts for all that room. Only another device period frees input. */
   passed = passed && wasapi_write_avail(&w) == 0;
   SetEvent(w.write_event);
   passed = passed && audio_wasapi.wait_writable(&w, w.ac3_frame_size) == w.ac3_frame_size &&
         audio_wasapi.write_begin(&w, w.ac3_frame_size, &region) == w.ac3_frame_size &&
         region == accumulator + 1535 * 2;
   if (passed)
      memset(region, 0, w.ac3_frame_size);
   passed = passed && audio_wasapi.write_end(&w, w.ac3_frame_size) == (ssize_t)w.ac3_frame_size &&
         !memcmp(period, first + sizeof(period), sizeof(period)) &&
         retro_spsc_peek(&w.ring, first, sizeof(first)) == sizeof(first) &&
         iec61937_probe(first, sizeof(first), &type, &payload) && type == IEC61937_AC3;
   /* A blocking submit that fails before queuing the new burst must
    * charge only the previous burst against subsequent input room. */
   w.flags &= ~WASAPI_FLG_NONBLOCK;
   reject_release = true;
   SetEvent(w.write_event);
   passed = passed && wasapi_write(&w, input, sizeof(input)) < 0;
   reject_release = false;
   SetEvent(w.write_event);
   passed = passed && audio_wasapi.wait_writable(&w, w.ac3_frame_size) ==
         sizeof(period) / w.frame_size * w.ac3_frame_size;
   CloseHandle(w.write_event);
   rac3_encoder_free(w.ac3);
   retro_spsc_free(&w.ring);
   return passed;
}

static unsigned padding_queries;

static HRESULT get_padding(IAudioClient *client, UINT32 *padding)
{
   padding_queries++;
   *padding = *(UINT32*)client->fake;
   return S_OK;
}

static int shared_lend(IAudioRenderClient *renderer)
{
   IAudioClientVtbl vtable = {0};
   UINT32 padding = 2;
   IAudioClient client = {&vtable, &padding};
   wasapi_t w = {0};
   void *region = NULL;
   int passed;
   vtable.GetCurrentPadding = get_padding;
   w.flags = WASAPI_FLG_RUNNING | WASAPI_FLG_NONBLOCK;
   w.client = &client;
   w.renderer = renderer;
   w.frame_size = 2;
   w.engine_buffer_size = 4;
   w.fifo_size = 8;
   if (!wasapi_init_ring(&w))
      return 0;
   passed = w.ring.capacity == w.fifo_size &&
         audio_wasapi.write_begin(&w, 8, &region) == 8;
   if (passed)
      memcpy(region, "abcdefgh", 8);
   passed = passed && audio_wasapi.write_end(&w, 8) == 8 &&
         !audio_wasapi.write_begin(&w, 4, &region);
   padding = 0;
   passed = passed && audio_wasapi.write_begin(&w, 4, &region) == 4 &&
         !memcmp(period, "abcd", 4) && audio_wasapi.write_end(&w, 0) == 0 &&
         retro_spsc_read_avail(&w.ring) == 4;
   passed = passed && audio_wasapi.write_begin(&w, 4, &region) == 4 &&
         !memcmp(period, "efgh", 4);
   if (passed)
      memcpy(region, "ijkl", 4);
   passed = passed && audio_wasapi.write_end(&w, 4) == 4 &&
         !memcmp(period, "ijkl", 4) && !retro_spsc_read_avail(&w.ring);
   /* With an empty queue, four bytes go straight to the endpoint and
    * the odd byte waits for the rest of its frame. */
   passed = passed && wasapi_write(&w, "mnopq", 5) == 5 &&
         !memcmp(period, "mnop", 4) && retro_spsc_read_avail(&w.ring) == 1;
   /* A partial queued frame cannot be submitted by itself. */
   padding_queries = 0;
   passed = passed && audio_wasapi.write_begin(&w, 1, &region) == 1 &&
         region && !padding_queries && audio_wasapi.write_end(&w, 0) == 0 &&
         retro_spsc_read_avail(&w.ring) == 1;
   reject_release = true;
   passed = passed && wasapi_write(&w, "rst", 3) < 0 &&
         retro_spsc_read_avail(&w.ring) == 1;
   reject_release = false;
   passed = passed && wasapi_write(&w, "rst", 3) == 3 &&
         !memcmp(period, "qrst", 4) && !retro_spsc_read_avail(&w.ring);
   reject_release = true;
   passed = passed && wasapi_write(&w, "uvwx", 4) < 0 && !retro_spsc_read_avail(&w.ring);
   reject_release = false;
   passed = passed && wasapi_write(&w, "uvwx", 4) == 4 && !memcmp(period, "uvwx", 4);
   /* A one-byte commit stays in the FIFO until a later write completes it. */
   padding_queries = 0;
   passed = passed && audio_wasapi.write_begin(&w, 1, &region) == 1;
   if (passed)
      memcpy(region, "q", 1);
   passed = passed && audio_wasapi.write_end(&w, 1) == 1 && !padding_queries &&
         wasapi_write(&w, "rst", 3) == 3 && !memcmp(period, "qrst", 4);
   padding_queries = 0;
   passed = passed && wasapi_write(&w, "u", 1) == 1 && !padding_queries &&
         wasapi_write(&w, "vwx", 3) == 3 && padding_queries == 1 &&
         !memcmp(period, "uvwx", 4) && !retro_spsc_read_avail(&w.ring);
   /* Empty writes can flush queued frames without consuming caller data. */
   padding_queries = 0;
   passed = passed && wasapi_write(&w, NULL, 0) == 0 && !padding_queries;
   retro_spsc_write(&w.ring, "a", 1);
   passed = passed && wasapi_write(&w, NULL, 0) == 0 && !padding_queries;
   retro_spsc_write(&w.ring, "bcd", 3);
   passed = passed && wasapi_write(&w, NULL, 0) == 0 && padding_queries == 1 &&
         !memcmp(period, "abcd", 4) && !retro_spsc_read_avail(&w.ring);
   /* A full queue frees only one endpoint period for this call. */
   padding = 2;
   passed = passed && wasapi_write(&w, "abcdefgh", 8) == 8;
   padding = 0;
   passed = passed && wasapi_write(&w, "ijklmnop", 8) == 4 &&
         !memcmp(period, "abcd", 4) &&
         retro_spsc_read(&w.ring, period, 8) == 8 && !memcmp(period, "efghijkl", 8);
   /* A queued odd byte combines with three caller bytes at the endpoint.
    * The entire FIFO is then available for the remaining eight bytes. */
   retro_spsc_write(&w.ring, "a", 1);
   passed = passed && wasapi_write_avail(&w) == 11 &&
         wasapi_write(&w, "bcdefghijkl", 11) == 11 && !memcmp(period, "abcd", 4) &&
         retro_spsc_read(&w.ring, period, 8) == 8 && !memcmp(period, "efghijkl", 8);
   /* A blocking call can span submissions. Failure on the second one
    * must report the accepted prefix and retain its queued tail. */
   w.flags &= ~WASAPI_FLG_NONBLOCK;
   fail_on_release = 2;
   passed = passed && wasapi_write(&w, "abcdefghijklmnop", 16) == 12 &&
         retro_spsc_read_avail(&w.ring) == 8;
   passed = passed && wasapi_write(&w, "mnop", 4) == 4 &&
         !memcmp(period, "efgh", 4) && retro_spsc_read(&w.ring, period, 8) == 8 &&
         !memcmp(period, "ijklmnop", 8);
   passed = passed && wasapi_write(&w, "mnop", 4) == 4 &&
         !memcmp(period, "mnop", 4) && !retro_spsc_read_avail(&w.ring);
   /* An unsignaled event must not hide space already at the endpoint. */
   w.write_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   retro_spsc_write(&w.ring, "abcdefgh", 8);
   padding_queries = 0;
   passed = passed && wasapi_wait_writable(&w, 4) == 4 && padding_queries == 1 &&
         !memcmp(period, "abcd", 4) && retro_spsc_read_avail(&w.ring) == 4;
   padding = 3;
   passed = passed && wasapi_write_avail(&w) == 0;
   CloseHandle(w.write_event);
   retro_spsc_free(&w.ring);
   return passed;
}

static int playback_lifecycle(bool exclusive, unsigned min_period)
{
   settings_t *settings = config_get_ptr();
   fake_device_stats_t stats;
   unsigned rate = 0;
   unsigned activations = fake_client_activations();
   wasapi_t *w;
   int passed;
   fake_device_configure_engine(min_period, 0);
   settings->bools.audio_wasapi_exclusive_mode = exclusive;
   settings->uints.audio_wasapi_sh_buffer_length = 256;
   w = (wasapi_t*)audio_wasapi.init(NULL, 48000, 64, &rate);
   if (!w)
      return 0;
   fake_device_stats(&stats);
   passed = fake_client_activations() == activations + 1 &&
         stats.size_queries == 1 && stats.latency_queries == (exclusive ? 0u : 1u) &&
         !stats.clock_requests && rate == 48000 && audio_wasapi.alive(w) &&
         !!(w->flags & WASAPI_FLG_EXCLUSIVE) == exclusive &&
         (exclusive || w->ring.capacity == 256 * w->frame_size);
   audio_wasapi.free(w);
   return passed && !fake_com_refs();
}

int main(void)
{
   static const IAudioRenderClientVtbl vtable = {NULL, NULL, NULL, get_period, release_period};
   IAudioRenderClient renderer = {&vtable, NULL};
   wasapi_t w = {0};
   BYTE queued[8];
   void *region = NULL;
   int passed;
   w.flags = WASAPI_FLG_RUNNING | WASAPI_FLG_EXCLUSIVE | WASAPI_FLG_NONBLOCK;
   w.renderer = &renderer;
   w.frame_size = 2;
   w.engine_buffer_size = 4;
   w.fifo_size = sizeof(queued);
   if (!wasapi_init_ring(&w))
      return 1;
   w.write_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   passed = wasapi_write(&w, "abcdefgh", 8) == 8 &&
         wasapi_write(&w, "ijkl", 4) == 0;
   SetEvent(w.write_event);
   passed = passed && wasapi_write(&w, "ijklmnop", 8) == 4 &&
         !memcmp(period, "abcd", 4) &&
         retro_spsc_read(&w.ring, queued, 8) == 8 && !memcmp(queued, "efghijkl", 8);
   passed = passed && audio_wasapi.write_begin(&w, 8, &region) >= 4;
   if (passed)
      memcpy(region, "qrst", 4);
   passed = passed && audio_wasapi.write_end(&w, 4) == 4 &&
         wasapi_write(&w, "uvwx", 4) == 4 &&
         audio_wasapi.write_begin(&w, 4, &region) == 0;
   SetEvent(w.write_event);
   passed = passed && audio_wasapi.write_begin(&w, 4, &region) == 4 &&
         !memcmp(period, "qrst", 4) && audio_wasapi.write_end(&w, 0) == 0 &&
         retro_spsc_read(&w.ring, queued, 8) == 4 && !memcmp(queued, "uvwx", 4);
   CloseHandle(w.write_event);
   retro_spsc_free(&w.ring);
   return passed && ac3_retry(&renderer) && shared_lend(&renderer) &&
         playback_lifecycle(false, 0) && playback_lifecycle(false, 480) && playback_lifecycle(true, 0) ? 0 : 1;
}