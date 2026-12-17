/* A full exclusive ring is drained by the writer when its event is ready. */
#undef HAVE_THREADS
#include "wasapi_sim.c"

static BYTE period[4];

static HRESULT get_period(IAudioRenderClient *client, UINT32 frames, BYTE **dest)
{
   (void)client;
   *dest = period;
   return frames == 2 ? S_OK : E_FAIL;
}

static HRESULT release_period(IAudioRenderClient *client, UINT32 frames, DWORD flags)
{
   (void)client;
   return frames == 2 && !flags ? S_OK : E_FAIL;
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
   w.engine_buffer_size = sizeof(period);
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
   return passed ? 0 : 1;
}