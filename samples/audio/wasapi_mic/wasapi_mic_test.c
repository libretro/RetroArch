/* The WASAPI microphone's capture fetch, against a scripted capture
 * client.
 *
 * In shared mode the capture FIFO's length comes from the user's
 * setting, and the engine hands over a packet at a time - up to its own
 * buffer. A packet goes into the FIFO whole or waits for room, so one
 * larger than the whole FIFO never went in: the microphone delivered
 * nothing for the rest of the session. The FIFO is now never shorter
 * than the engine buffer.
 *
 * The driver's text is generated from audio/drivers/wasapi.c with its
 * Windows includes swapped for the fake's (see the Makefile) and
 * included here whole, so the test reaches its static functions. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake_wasapi_mic.h"

static unsigned closed_handles;
static BOOL count_close(HANDLE h)
{
   closed_handles++;
   return CloseHandle(h);
}

#define CloseHandle count_close
#include "wasapi_mic_sim.c"
#undef CloseHandle

static unsigned failures = 0;

#define CHECK(cond, msg, a, b) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s (%ld, %ld)\n", __FILE__, __LINE__, \
               msg, (long)(a), (long)(b)); \
         failures++; \
      } \
   } while (0)

/* --- the capture client: a queue of packets of a fixed length -------- */

#define FRAME_BYTES    4u      /* mono float */
#define ENGINE_FRAMES  480u    /* 10 ms at 48 kHz: the engine buffer */
#define PACKET_FRAMES  480u    /* what the engine hands over at a time */

static BYTE     g_packet[PACKET_FRAMES * FRAME_BYTES];
static DWORD g_flags;
static bool g_fail_release;
static unsigned g_fail_release_number;
static unsigned g_acquired;
static unsigned g_releases;
static unsigned g_packets;      /* packets waiting */
static unsigned g_taken;        /* packets the driver released whole */

static HRESULT cc_qi(IAudioCaptureClient *t, REFIID iid, void **out) { (void)t; (void)iid; *out = NULL; return E_NOINTERFACE; }
static DWORD   cc_addref(IAudioCaptureClient *t) { (void)t; return 1; }
static DWORD   cc_release(IAudioCaptureClient *t) { (void)t; return 0; }
static HRESULT cc_getbuffer(IAudioCaptureClient *t, BYTE **pp, UINT32 *n, DWORD *flags, UINT64 *p, UINT64 *q)
{
   (void)t; (void)p; (void)q;
   g_acquired++;
   *flags = g_flags;
   *pp    = g_packets ? g_packet : NULL;
   *n     = g_packets ? PACKET_FRAMES : 0;
   return S_OK;
}
/* All of the packet or none of it, as WASAPI requires. */
static HRESULT cc_releasebuffer(IAudioCaptureClient *t, UINT32 n)
{
   (void)t;
   g_releases++;
   if (g_fail_release || g_releases == g_fail_release_number)
      return E_FAIL;
   if (n == PACKET_FRAMES && g_packets)
   {
      g_packets--;
      g_taken++;
   }
   return S_OK;
}
static bool g_gone;
static HRESULT cc_getnextpacketsize(IAudioCaptureClient *t, UINT32 *n)
{
   (void)t;
   if (g_gone)
      return (HRESULT)0x88890004; /* AUDCLNT_E_DEVICE_INVALIDATED */
   *n = g_packets ? PACKET_FRAMES : 0;
   return S_OK;
}
static const IAudioCaptureClientVtbl capture_vtbl = {
   cc_qi, cc_addref, cc_release, cc_getbuffer, cc_releasebuffer, cc_getnextpacketsize };
static IAudioCaptureClient g_capture = { &capture_vtbl, NULL };

static void open_shared(wasapi_microphone_handle_t *mic, unsigned sh_frames)
{
   memset(mic, 0, sizeof(*mic));
   mic->capture            = &g_capture;
   mic->frame_size         = FRAME_BYTES;
   mic->engine_buffer_size = ENGINE_FRAMES * FRAME_BYTES;
   wasapi_microphone_fifo_init(mic, wasapi_microphone_fifo_bytes(
            sh_frames, mic->frame_size, mic->engine_buffer_size));
}

int main(void)
{
   static uint8_t out[ENGINE_FRAMES * FRAME_BYTES * 4];
   wasapi_microphone_handle_t mic;
   int got;

   open_shared(&mic, 64);
   capture_ring_write(&mic.fifo, g_packet, 16);
   CHECK(microphone_wasapi.borrow_read(&mic, 16) == mic.fifo.buffer,
         "lend the complete packet", 0, 0);
   CHECK(mic.fifo.used == 16, "loan keeps cursor", 0, 0);
   microphone_wasapi.release_read(&mic, 16);
   CHECK(!mic.fifo.used, "release consumes packet", 0, 0);
   mic.fifo.first = mic.fifo.size - FRAME_BYTES;
   capture_ring_write(&mic.fifo, g_packet, 16);
   CHECK(!microphone_wasapi.borrow_read(&mic, 16), "wrapped packet", 0, 0);
   capture_ring_read(&mic.fifo, out, FRAME_BYTES);
   CHECK(microphone_wasapi.borrow_read(&mic, FRAME_BYTES) == mic.fifo.buffer,
         "whole frames stay aligned after wrap", 0, 0);
   microphone_wasapi.release_read(&mic, FRAME_BYTES);
   capture_ring_read(&mic.fifo, out, 1);
   CHECK(!microphone_wasapi.borrow_read(&mic, FRAME_BYTES),
         "unaligned packet", 0, 0);
   free(mic.fifo.buffer);

   /* A shared-buffer setting of 64 frames, shorter than one packet:
    * the packet still goes in, and keeps going in. */
   open_shared(&mic, 64);
   g_packets = 3;
   g_taken   = 0;
   got = wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(got >= (int)(PACKET_FRAMES * FRAME_BYTES),
         "a packet longer than the setting is fetched", got, PACKET_FRAMES * FRAME_BYTES);
   CHECK(g_taken >= 1, "the packet was released whole", g_taken, 1);
   capture_ring_read(&mic.fifo, out, (size_t)got);
   got = wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(got >= (int)(PACKET_FRAMES * FRAME_BYTES),
         "and the next one after it is read", got, PACKET_FRAMES * FRAME_BYTES);
   free(mic.fifo.buffer);

   /* A silent packet carries a frame count even if its payload is stale. */
   open_shared(&mic, 64);
   memset(g_packet, 0x7f, sizeof(g_packet));
   memset(out, 0x7f, sizeof(g_packet));
   /* Leave the cursor near the ring end and dirty the destination. */
   capture_ring_write(&mic.fifo, g_packet, sizeof(g_packet));
   capture_ring_read(&mic.fifo, out, sizeof(g_packet));
   g_flags = AUDCLNT_BUFFERFLAGS_SILENT;
   g_packets = 1;
   got = wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(got == sizeof(g_packet), "silent packet keeps its duration", got, sizeof(g_packet));
   if (got == sizeof(g_packet))
   {
      static const BYTE zeros[sizeof(g_packet)] = {0};
      capture_ring_read(&mic.fifo, out, sizeof(g_packet));
      CHECK(!memcmp(out, zeros, sizeof(zeros)), "silent packet reads as zero", out[0], 0);
   }
   CHECK(g_packets == 0, "silent packet released", g_packets, 0);
   g_flags = 0;
   free(mic.fifo.buffer);

   /* A read larger than the FIFO takes two packets and leaves the third. */
   open_shared(&mic, PACKET_FRAMES);
   g_packets = 3;
   {
      size_t i;
      size_t direct = sizeof(g_packet) + 7;
      for (i = 0; i < sizeof(g_packet); i++)
         g_packet[i] = (BYTE)i;
      got = wasapi_microphone_fetch(&mic, out, direct);
      CHECK(got == (int)direct, "direct read count", got, direct);
      CHECK(g_packets == 1, "no extra prefetch after oversized read", g_packets, 1);
      CHECK(!memcmp(out, g_packet, sizeof(g_packet)) &&
            !memcmp(out + sizeof(g_packet), g_packet, 7), "direct packet order", got, direct);
      got = wasapi_microphone_read_buffered(&mic, out, sizeof(out), 0);
      CHECK(got == (int)sizeof(g_packet) - 7 &&
            !memcmp(out, g_packet + 7, sizeof(g_packet) - 7), "queued packet tail", got, sizeof(g_packet) - 7);
   }
   free(mic.fifo.buffer);

   /* One event covers both the readiness query and the subsequent read. */
   open_shared(&mic, PACKET_FRAMES);
   mic.read_event = CreateEventA(NULL, FALSE, TRUE, NULL);
   g_acquired = 0;
   g_packets = 1;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(g_packet));
   CHECK(got == sizeof(g_packet) && !g_acquired, "wait leaves packet on device", got, sizeof(g_packet));
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(g_packet));
   CHECK(got == sizeof(g_packet), "repeated wait sees same packet", got, sizeof(g_packet));
   got = wasapi_microphone_read_buffered(&mic, out, sizeof(g_packet), 0);
   CHECK(got == sizeof(g_packet) && !memcmp(out, g_packet, sizeof(g_packet)),
         "read consumes announced packet without second event", got, sizeof(g_packet));
   CHECK(!mic.ready_bytes && g_acquired == 1, "read clears readiness", g_acquired, 1);
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* A zero-length probe takes what the endpoint has and does not wait. */
   open_shared(&mic, PACKET_FRAMES);
   mic.read_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   g_packets = 1;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, 0);
   CHECK(got == sizeof(g_packet) && !g_packets, "zero-length probe empties the endpoint",
         got, sizeof(g_packet));
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* An endpoint that is gone signals no event: the wait finds out. */
   open_shared(&mic, PACKET_FRAMES);
   mic.device_name = "fake";
   mic.read_event  = CreateEventA(NULL, FALSE, FALSE, NULL);
   mic.running     = true;
   g_packets = 0;
   wasapi_microphone_read_buffered(&mic, out, 16, 0);
   CHECK(microphone_wasapi.mic_alive(NULL, &mic), "a quiet endpoint is alive", 0, 1);
   g_gone = true;
   wasapi_microphone_read_buffered(&mic, out, 16, 0);
   CHECK(!microphone_wasapi.mic_alive(NULL, &mic), "one that is gone is not", 1, 0);
   g_gone = false;
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* Only the prefix of a multi-packet wait needs staging. */
   open_shared(&mic, 3 * PACKET_FRAMES);
   mic.read_event = CreateEventA(NULL, FALSE, TRUE, NULL);
   g_acquired = 0;
   g_packets = 2;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(g_packet) + 7);
   CHECK(got == 2 * sizeof(g_packet) && g_acquired == 1 &&
         mic.ready_bytes == sizeof(g_packet), "wait leaves final packet on endpoint",
         g_acquired, 1);
   got = wasapi_microphone_read_buffered(&mic, out, sizeof(g_packet) + 7, 0);
   CHECK(got == sizeof(g_packet) + 7 && g_acquired == 2 &&
         !memcmp(out, g_packet, sizeof(g_packet)) &&
         !memcmp(out + sizeof(g_packet), g_packet, 7) &&
         mic.fifo.used == sizeof(g_packet) - 7,
         "read combines staged prefix and device packet", got, sizeof(g_packet) + 7);
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* The announced packet fits only after the queued prefix is read. */
   open_shared(&mic, PACKET_FRAMES);
   capture_ring_write(&mic.fifo, "head", 4);
   mic.read_event = CreateEventA(NULL, FALSE, TRUE, NULL);
   g_acquired = 0;
   g_packets = 1;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(g_packet));
   CHECK(got == sizeof(g_packet) + 4 && !g_acquired, "queued prefix plus endpoint packet",
         got, sizeof(g_packet) + 4);
   got = wasapi_microphone_read_buffered(&mic, out, sizeof(g_packet), 0);
   CHECK(got == sizeof(g_packet) && !memcmp(out, "head", 4) &&
         !memcmp(out + 4, g_packet, sizeof(g_packet) - 4), "prefix precedes endpoint bytes", got, sizeof(g_packet));
   got = wasapi_microphone_read_buffered(&mic, out, 4, 0);
   CHECK(got == 4 && !memcmp(out, g_packet + sizeof(g_packet) - 4, 4) &&
         g_acquired == 1, "one acquisition preserves the tail", got, 4);
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* A large request cannot make the FIFO hold a prefix and a full packet. */
   open_shared(&mic, PACKET_FRAMES);
   capture_ring_write(&mic.fifo, "head", 4);
   mic.read_event = CreateEventA(NULL, FALSE, TRUE, NULL);
   g_acquired = 0;
   g_packets = 0;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(out));
   CHECK(got == 4 && !g_acquired, "empty endpoint needs no acquisition", got, 4);
   SetEvent(mic.read_event);
   g_packets = 1;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(out));
   CHECK(got == sizeof(g_packet) + 4 && !g_acquired, "oversized wait advertises prefix and packet",
         got, sizeof(g_packet) + 4);
   got = wasapi_microphone_read_buffered(&mic, out, got, 0);
   CHECK(got == sizeof(g_packet) + 4 && g_acquired == 1 && !memcmp(out, "head", 4) &&
         !memcmp(out + 4, g_packet, sizeof(g_packet)), "one acquisition for the short read",
         got, sizeof(g_packet) + 4);
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* Byte-sized reads can leave less than a frame after the next packet. */
   open_shared(&mic, PACKET_FRAMES + 1);
   mic.read_event = CreateEventA(NULL, FALSE, TRUE, NULL);
   capture_ring_write(&mic.fifo, "x", 1);
   g_acquired = 0;
   g_packets = 1;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(out));
   CHECK(got == sizeof(g_packet) + 1 && g_acquired == 0,
         "sub-frame spare room leaves packet on endpoint", g_acquired, 0);
   got = wasapi_microphone_read_buffered(&mic, out, sizeof(out), 0);
   CHECK(got == sizeof(g_packet) + 1 && out[0] == 'x' &&
         !memcmp(out + 1, g_packet, sizeof(g_packet)) && g_acquired == 1,
         "unaligned prefix precedes direct packet", got, sizeof(g_packet) + 1);
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* A failed release must discard only the current packet's staged tail. */
   open_shared(&mic, 2 * PACKET_FRAMES);
   mic.device_name = "fake";
   g_packets = 1;
   capture_ring_write(&mic.fifo, g_packet, 7);
   g_fail_release = true;
   got = wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(got < 0 && mic.fifo.used == 7,
         "failed release keeps the earlier bytes", got, -1);
   g_fail_release = false;
   got = wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(got == sizeof(g_packet) + 7, "retry queues the packet once", got, sizeof(g_packet) + 7);
   free(mic.fifo.buffer);

   /* A later packet error must not hide a successful prefetch. */
   open_shared(&mic, 3 * PACKET_FRAMES);
   mic.device_name = "fake";
   mic.read_event = CreateEventA(NULL, FALSE, TRUE, NULL);
   g_packets = 2;
   g_releases = 0;
   g_fail_release_number = 2;
   got = (int)wasapi_microphone_wait_readable(NULL, &mic, sizeof(out));
   CHECK(got == sizeof(g_packet) && g_packets == 1 && g_releases == 2,
         "failed second release reports the first packet", got, sizeof(g_packet));
   got = wasapi_microphone_read_buffered(&mic, out, sizeof(out), 0);
   CHECK(got == sizeof(g_packet) && !memcmp(out, g_packet, sizeof(g_packet)),
         "committed packet reads without another capture event", got, sizeof(g_packet));
   g_fail_release_number = 0;
   CloseHandle(mic.read_event);
   free(mic.fifo.buffer);

   /* An empty endpoint leaves queued bytes readable without a release. */
   open_shared(&mic, PACKET_FRAMES);
   capture_ring_write(&mic.fifo, g_packet, FRAME_BYTES);
   g_packets = 0;
   g_releases = 0;
   got = wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(got == FRAME_BYTES, "empty fetch preserves queued bytes", got, FRAME_BYTES);
   CHECK(!g_releases, "empty fetch skips release", g_releases, 0);
   free(mic.fifo.buffer);

   /* A setting longer than the engine buffer is kept as set. */
   CHECK(wasapi_microphone_fifo_bytes(2048, FRAME_BYTES, ENGINE_FRAMES * FRAME_BYTES)
         == 2048 * FRAME_BYTES, "a longer setting is kept",
         wasapi_microphone_fifo_bytes(2048, FRAME_BYTES, ENGINE_FRAMES * FRAME_BYTES),
         2048 * FRAME_BYTES);

   /* With the FIFO full, a packet waits rather than being dropped, and
    * goes in once the FIFO is read. */
   open_shared(&mic, PACKET_FRAMES + 1);
   g_acquired = 0;
   g_packets = 4;
   g_taken   = 0;
   wasapi_microphone_fetch(&mic, NULL, 0);
   CHECK(g_acquired == 1, "only the packet that fits was acquired", g_acquired, 1);
   CHECK(g_packets > 0, "a packet with no room waits", g_packets, 1);
   {
      unsigned waiting = g_packets;
      capture_ring_read(&mic.fifo, out, mic.fifo.used);
      wasapi_microphone_fetch(&mic, NULL, 0);
      CHECK(g_packets < waiting, "and goes in once there is room", g_packets, waiting);
   }
   free(mic.fifo.buffer);

   /* An endpoint whose mix format is stereo: the engine has no mono
    * shared stream to offer, only its converter. The microphone opens
    * shared and mono all the same, and leaves exclusive mode alone. */
   {
      bool exclusive      = false;
      bool float_fmt      = false;
      unsigned rate       = 48000;
      unsigned channels   = 0;
      UINT32 endpoint_frames;
      DWORD flags         = 0;
      IAudioClient *client;

      fake_device_configure_mix_channels(2);
      client = wasapi_init_client((IMMDevice*)mmdevice_init_device(NULL, 1),
            &exclusive, &float_fmt, &rate, 64, 1, AUDIO_LAYOUT_STEREO, NULL, NULL, &endpoint_frames, NULL);
      fake_device_opened(&channels, &flags);
      CHECK(client != NULL, "a stereo endpoint opens for the microphone", client != NULL, 1);
      CHECK(endpoint_frames > 0, "capture capacity returned in frames", endpoint_frames, 1);
      CHECK(!exclusive, "in shared mode", exclusive, 0);
      CHECK(channels == 1, "as a mono stream", channels, 1);
      CHECK(flags & AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, "the engine converts", flags, 0);
      CHECK(rate == 48000, "at the rate asked for", rate, 48000);
      CHECK(!float_fmt, "in the sample format asked for", float_fmt, 0);
      /* What was queued or announced before a start is dropped by the
       * reader; one that is running already keeps it. */
      open_shared(&mic, PACKET_FRAMES);
      mic.client      = client;
      mic.device_name = "fake";
      mic.ready_bytes = sizeof(g_packet);
      capture_ring_write(&mic.fifo, g_packet, 16);
      CHECK(wasapi_microphone_start_mic(NULL, &mic), "start", 0, 1);
      CHECK(mic.fifo.used == 16, "a start leaves the queue to its reader", mic.fifo.used, 16);
      CHECK(!microphone_wasapi.borrow_read(&mic, 16) && !mic.fifo.used && !mic.ready_bytes,
            "the reader drops what predates the start", mic.fifo.used, 0);
      capture_ring_write(&mic.fifo, g_packet, 16);
      wasapi_microphone_start_mic(NULL, &mic);
      CHECK(microphone_wasapi.borrow_read(&mic, 16) != NULL,
            "starting a running microphone keeps its queue", mic.fifo.used, 16);
      wasapi_microphone_stop_mic(NULL, &mic);
      free(mic.fifo.buffer);
      RELEASE(client);

      /* A rate the engine does not run at is the converter's as well:
       * the stream keeps the rate the core asked for. */
      exclusive = false;
      rate      = 32730;
      client    = wasapi_init_client((IMMDevice*)mmdevice_init_device(NULL, 1),
            &exclusive, &float_fmt, &rate, 64, 1, AUDIO_LAYOUT_STEREO, NULL, NULL, &endpoint_frames, NULL);
      fake_device_opened(&channels, &flags);
      CHECK(client != NULL && !exclusive, "at 32730 Hz it opens shared too", exclusive, 0);
      CHECK(flags & AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, "with the engine converting", flags, 0);
      CHECK(rate == 32730, "at the core's rate, not the engine's", rate, 32730);
      RELEASE(client);

      /* The converter is the microphone's alone: a layout wider than
       * the endpoint's is still refused. */
      client = wasapi_init_client_sh((IMMDevice*)mmdevice_init_device(NULL, 1),
            &float_fmt, &rate, 64, 6, AUDIO_LAYOUT_5POINT1, NULL, NULL);
      CHECK(client == NULL, "a wider layout is refused, not converted", client != NULL, 0);
      RELEASE(client);
      fake_device_configure_mix_channels(0);
   }

   {
      wasapi_microphone_t driver = {0};
      wasapi_microphone_handle_t *idle = calloc(1, sizeof(*idle));
      unsigned before = closed_handles;
      idle->read_event = CreateEventA(NULL, FALSE, FALSE, NULL);
      wasapi_microphone_close_mic(&driver, idle);
      CHECK(closed_handles == before + 1, "close releases unsignaled capture event",
            closed_handles - before, 1);
   }

   if (failures)
   {
      printf("[fail] wasapi_mic_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] wasapi_mic_test\n");
   return 0;
}
