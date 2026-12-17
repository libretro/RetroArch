/* A full exclusive ring is drained by the writer when its event is ready. */
#undef HAVE_THREADS
#include "wasapi_sim.c"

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
   return (frames == 2 || frames == 768) && !flags ? S_OK : E_FAIL;
}

static int ac3_retry(IAudioRenderClient *renderer)
{
   wasapi_t w = {0};
   static float input[1536 * 2];
   float accumulator[1536 * 2];
   BYTE frame[RAC3_MAX_FRAME_BYTES];
   BYTE first[IEC61937_AC3_BURST_BYTES];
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
   passed = w.ac3 && wasapi_write(&w, input, sizeof(input)) == sizeof(input) &&
         retro_spsc_peek(&w.ring, first, sizeof(first)) == sizeof(first) &&
         iec61937_probe(first, sizeof(first), &type, &payload) && type == IEC61937_AC3 &&
         wasapi_write(&w, input, sizeof(input)) == 0;
   SetEvent(w.write_event);
   passed = passed && wasapi_write(&w, input, sizeof(input)) == 0 &&
         !memcmp(period, first, sizeof(period));
   SetEvent(w.write_event);
   passed = passed && wasapi_write(&w, input, sizeof(input)) == sizeof(input) &&
         !memcmp(period, first + sizeof(period), sizeof(period)) &&
         retro_spsc_read(&w.ring, first, sizeof(first)) == sizeof(first) &&
         iec61937_probe(first, sizeof(first), &type, &payload) && type == IEC61937_AC3;
   CloseHandle(w.write_event);
   rac3_encoder_free(w.ac3);
   retro_spsc_free(&w.ring);
   return passed;
}

int main(void)
{
   static const IAudioRenderClientVtbl vtable = {NULL, NULL, NULL, get_period, release_period};
   IAudioRenderClient renderer = {&vtable, NULL};
   wasapi_t w = {0};
   BYTE queued[8];
   int passed;
   w.flags = WASAPI_FLG_RUNNING | WASAPI_FLG_EXCLUSIVE | WASAPI_FLG_NONBLOCK;
   w.renderer = &renderer;
   w.frame_size = 2;
   w.engine_buffer_size = 4;
   w.fifo_size = sizeof(queued);
   if (!retro_spsc_init(&w.ring, w.fifo_size))
      return 1;
   w.write_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   passed = wasapi_write(&w, "abcdefgh", 8) == 8 &&
         wasapi_write(&w, "ijkl", 4) == 0;
   SetEvent(w.write_event);
   passed = passed && wasapi_write(&w, "ijklmnop", 8) == 4 &&
         !memcmp(period, "abcd", 4) &&
         retro_spsc_read(&w.ring, queued, 8) == 8 && !memcmp(queued, "efghijkl", 8);
   CloseHandle(w.write_event);
   retro_spsc_free(&w.ring);
   return passed && ac3_retry(&renderer) ? 0 : 1;
}