/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the shipping private mapper with scripted native COM clock reads. */
#include "../../../audio/drivers/wasapi.c"
#include <stdio.h>

static UINT64 presentation_test_raw;
static HRESULT presentation_test_result;

static HRESULT STDMETHODCALLTYPE presentation_test_get_position(IAudioClock *clock,
      UINT64 *position, UINT64 *qpc)
{
   (void)clock;
   *position = presentation_test_raw;
   if (qpc) *qpc = 0;
   return presentation_test_result;
}

static void presentation_test_require(bool condition, const char *message)
{
   if (!condition)
   {
      fprintf(stderr, "FAIL: scripted WASAPI %s\n", message);
      exit(EXIT_FAILURE);
   }
}

static HRESULT STDMETHODCALLTYPE test_release(IAudioRenderClient *client, UINT32 frames, DWORD flags)
{
   (void)client;
   presentation_test_require(frames == 2 && !flags, "partial render packet flags");
   return presentation_test_result;
}

static void test_render_retry(wasapi_t *w)
{
   IAudioRenderClientVtbl vtable = {0};
   IAudioRenderClient renderer;
   const BYTE data[] = {7, 9};
   BYTE dest[4];
   vtable.ReleaseBuffer = test_release;
   renderer.lpVtbl = &vtable;
   w->renderer = &renderer;
   w->frame_size = 2;
   presentation_test_require(retro_spsc_init(&w->ring, 8), "render ring");
   retro_spsc_write(&w->ring, data, sizeof(data));
   presentation_test_result = E_FAIL;
   presentation_test_require(FAILED(wasapi_release_audio(w, dest, 2, 2)) &&
         retro_spsc_read_avail(&w->ring) == 2, "rejected audio stays queued");
   memset(dest, 0xff, sizeof(dest));
   presentation_test_result = S_OK;
   presentation_test_require(SUCCEEDED(wasapi_release_audio(w, dest, 2, 2)) &&
         !retro_spsc_read_avail(&w->ring) && !memcmp(data, dest, 2) &&
         !dest[2] && !dest[3], "retry consumes audio once and pads the tail");
   retro_spsc_free(&w->ring);
   w->renderer = NULL;
}

static void test_split_ac3_burst(wasapi_t *w)
{
   BYTE expected[IEC61937_AC3_BURST_BYTES];
   BYTE actual[IEC61937_AC3_BURST_BYTES];
   float pcm[1536];
   BYTE frame[] = { 'o', 'd', 'd' };
   size_t bytes = sizeof(expected);
   w->ac3_in = pcm;
   w->ac3_frame_size = sizeof(float);
   w->fifo_size = 8192;
   presentation_test_require(retro_spsc_init(&w->ring, w->fifo_size), "split burst ring");
   w->ac3_frame = frame;
   presentation_test_require(iec61937_wrap_ac3(w->ac3_frame, sizeof(frame), 0, expected, bytes) == bytes,
         "reference burst");
   /* Leave the empty, non-mirrored ring with only 4096 contiguous bytes. */
   retro_spsc_write(&w->ring, expected, 4096);
   retro_spsc_skip(&w->ring, 4096);
   memset(pcm, 0x5a, sizeof(pcm));
   presentation_test_require(wasapi_write_ac3_burst(w, sizeof(frame), false) == (ssize_t)bytes &&
         retro_spsc_read(&w->ring, actual, bytes) == bytes &&
         !memcmp(expected, actual, bytes) && ((BYTE*)pcm)[12] == 0x5a,
         "split AC-3 burst pads the ring without staging zeros");
   retro_spsc_free(&w->ring);
   w->ac3_in = NULL;
   w->ac3_frame = NULL;
}

static void test_stopped_ac3_pump(void)
{
   wasapi_t w = {0};
   float pcm[1536 * 2] = {0};
   float accumulator[1536 * 2] = {0};
   BYTE frame[IEC61937_AC3_BURST_BYTES];
   void *region = NULL;
   size_t half = sizeof(pcm) / 2;
   IAudioRenderClientVtbl vtable = {0};
   IAudioRenderClient renderer;
   BYTE dest[8];
   vtable.ReleaseBuffer = test_release;
   renderer.lpVtbl = &vtable;
   w.renderer = &renderer;
   w.frame_size = 4;
   w.flags = WASAPI_FLG_EXCLUSIVE | WASAPI_FLG_RUNNING;
   w.ac3_in = accumulator;
   w.ac3_frame = frame;
   w.ac3_frame_size = 2 * sizeof(float);
   w.fifo_size = 8192;
   w.ac3 = rac3_encoder_new(48000, AUDIO_LAYOUT_STEREO, 256);
   presentation_test_require(w.ac3 && retro_spsc_init(&w.ring, w.fifo_size),
         "stopped pump setup");
   retro_atomic_int_init(&w.ac3_inflight, 0);
   retro_atomic_int_init(&w.pump_run, 0);
   retro_atomic_int_init(&w.fed, 0);
   retro_atomic_size_init(&w.fifo_pass_room, 0);
   retro_atomic_size_init(&w.underruns, 0);
   presentation_test_require(wasapi_write_begin(&w, sizeof(pcm), &region) == sizeof(pcm) &&
         region == accumulator && wasapi_write_end(&w, half) == (ssize_t)half &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 768 &&
         !retro_spsc_read_avail(&w.ring), "partial lend charges only committed PCM frames");
   presentation_test_require(wasapi_write_begin(&w, half, &region) == half &&
         region == accumulator + 768 * 2 && !wasapi_write_end(&w, 0) &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 768,
         "canceling the remaining lend preserves staged input");
   presentation_test_require(wasapi_write_begin(&w, half, &region) == half &&
         region == accumulator + 768 * 2 && wasapi_write_end(&w, half) == (ssize_t)half &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 1536 &&
         retro_spsc_read_avail(&w.ring) == IEC61937_AC3_BURST_BYTES,
         "completing the lend publishes one whole burst");
   /* An incomplete second block is already charged, even when the pump
    * cannot make space for the burst that its final frame would produce. */
   presentation_test_require(wasapi_write(&w, pcm, sizeof(pcm) - w.ac3_frame_size) ==
         (ssize_t)(sizeof(pcm) - w.ac3_frame_size) && w.ac3_in_frames == 1535 &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 3071,
         "stopped pump retains an incomplete second block");
   w.flags |= WASAPI_FLG_NONBLOCK;
   presentation_test_require(wasapi_write(&w, pcm, w.ac3_frame_size) == 0 &&
         w.ac3_in_frames == 1535 && retro_atomic_load_acquire_int(&w.ac3_inflight) == 3071 &&
         !retro_atomic_load_acquire_size(&w.underruns),
         "nonblocking refusal keeps staged frames available for retry");
   w.flags &= ~WASAPI_FLG_NONBLOCK;
   presentation_test_require(wasapi_write(&w, pcm, w.ac3_frame_size) == (ssize_t)w.ac3_frame_size &&
         !w.ac3_in_frames &&
         retro_spsc_read_avail(&w.ring) == IEC61937_AC3_BURST_BYTES &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 1536 &&
         retro_atomic_load_acquire_size(&w.underruns) == 1 &&
         !memcmp(accumulator, pcm, sizeof(pcm)),
         "stopped pump discards whole burst and retires its PCM frames");
   presentation_test_require(wasapi_write(&w, pcm, w.ac3_frame_size) == (ssize_t)w.ac3_frame_size,
         "stage one frame alongside the queued burst");
   presentation_test_result = E_FAIL;
   presentation_test_require(FAILED(wasapi_release_audio(&w, dest, 2, sizeof(dest))) &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 1537,
         "failed release keeps the queued and staged AC-3 frames");
   presentation_test_result = S_OK;
   presentation_test_require(SUCCEEDED(wasapi_release_audio(&w, dest, 2, sizeof(dest))) &&
         retro_atomic_load_acquire_int(&w.ac3_inflight) == 1535 && w.ac3_in_frames == 1 &&
         retro_spsc_read_avail(&w.ring) == IEC61937_AC3_BURST_BYTES - sizeof(dest),
         "successful retry retires exactly two carrier frames");
   retro_spsc_free(&w.ring);
   rac3_encoder_free(w.ac3);
}

static void test_pass_room(wasapi_t *w)
{
   void *region = NULL;
   static const BYTE data[24] = {0};
   w->flags = WASAPI_FLG_EXCLUSIVE;
   w->fifo_size = 16;
   presentation_test_require(retro_spsc_init(&w->ring, 32), "pass room ring");
   retro_atomic_size_init(&w->fifo_pass_room, 8);
   presentation_test_require(wasapi_write_avail(w) == 16 && wasapi_ring_room(w) == 24,
         "pass room is available only to the writer");
   retro_spsc_write(&w->ring, data, 12);
   presentation_test_require(wasapi_write_avail(w) == 4 && wasapi_ring_room(w) == 12,
         "partially filled FIFO reports configured room");
   retro_spsc_write(&w->ring, data, 8);
   presentation_test_require(!wasapi_write_avail(w) && wasapi_ring_room(w) == 4,
         "occupancy above configured capacity clamps reported room to zero");
   retro_spsc_skip(&w->ring, 20);
   w->flags |= WASAPI_FLG_RUNNING;
   presentation_test_require(wasapi_write_begin(w, 24, &region) == 12 && region &&
         wasapi_write_end(w, 0) == 0 && !retro_spsc_read_avail(&w->ring),
         "cancel partial PCM lend at the physical wrap");
   presentation_test_require(wasapi_write_begin(w, 8, &region) == 8 && region &&
         wasapi_write_end(w, 0) == 0, "reserve exact PCM lend after cancellation");
   retro_spsc_free(&w->ring);
   retro_atomic_store_release_size(&w->fifo_pass_room, 0);
   w->flags = 0;
}

void wasapi_presentation_unit(void)
{
   IAudioClockVtbl vtable;
   IAudioClock native_clock;
   wasapi_t *w = (wasapi_t*)calloc(1, sizeof(*w));
   audio_presentation_position_t position;
   presentation_test_require(w != NULL, "allocation");
   test_pass_room(w);
   test_render_retry(w);
   test_split_ac3_burst(w);
   test_stopped_ac3_pump();
   presentation_test_require(!wasapi_presentation_position(w, &position), "unsupported capability");
   memset(&vtable, 0, sizeof(vtable));
   vtable.GetPosition = presentation_test_get_position;
   native_clock.lpVtbl = &vtable;
   w->clock = &native_clock;
   w->clock_frequency = 10000000;
   w->rate = 48000;
   w->presentation = record_pyrowave_clock_new(2);
   presentation_test_require(record_pyrowave_clock_reset(w->presentation, 1, 1), "clock construction");
   retro_atomic_64_init(&w->presentation_position, 0);
   w->presentation_end = 480;
   w->presentation_written = 96;
   wasapi_presentation_commit(w, 192, 96);
   presentation_test_result = S_OK;
   presentation_test_raw = 480 * (uint64_t)10000000 / 48000;
   wasapi_presentation_poll(w);
   presentation_test_require(wasapi_presentation_position(w, &position)
         && position.valid && position.played == 0, "initial silent prefill");
   presentation_test_raw = 516 * (uint64_t)10000000 / 48000;
   wasapi_presentation_poll(w);
   wasapi_presentation_position(w, &position);
   presentation_test_require(position.valid && position.played == 36, "clock frequency conversion");
   presentation_test_raw = 600 * (uint64_t)10000000 / 48000;
   wasapi_presentation_poll(w);
   wasapi_presentation_position(w, &position);
   presentation_test_require(!position.valid && position.drained && position.played == 96,
         "explicit silence preserves only tail-drain proof");
   presentation_test_result = S_FALSE;
   wasapi_presentation_poll(w);
   wasapi_presentation_position(w, &position);
   presentation_test_require(!position.valid && !position.drained && !position.failed,
         "imprecise native clock observation");
   presentation_test_result = S_OK;
   presentation_test_raw = 597 * (uint64_t)10000000 / 48000;
   wasapi_presentation_poll(w);
   wasapi_presentation_position(w, &position);
   presentation_test_require(position.failed && !position.valid && !position.drained,
         "backwards hardware clock invalidates timeline");
   record_pyrowave_clock_free(w->presentation);
   w->presentation = record_pyrowave_clock_new(2);
   presentation_test_require(record_pyrowave_clock_reset(w->presentation, 1, 1), "second construction");
   w->presentation_failed = false;
   w->presentation_cursor = 0;
   presentation_test_raw = 675 * (uint64_t)10000000 / 48000;
   wasapi_presentation_poll(w);
   wasapi_presentation_position(w, &position);
   presentation_test_require(position.failed && !position.valid && !position.drained,
         "unaccounted engine silence invalidates timeline");
   record_pyrowave_clock_free(w->presentation);
   free(w);
   puts("WASAPI presentation mapper: prefill, clock units, explicit silence, imprecise/backwards/missed positions PASS");
}
