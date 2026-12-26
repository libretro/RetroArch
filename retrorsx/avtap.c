/* RetroRSX: live sound and video measurement over the network, for debug builds
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copies what goes to the audio port, the time of every flip and small copies of the picture to a computer that
 * asks for them over UDP. The driver threads only write to rings; a thread of low priority sends. When it can't
 * keep up it drops, and counts what it dropped, so a loss here never looks like a fault of the game.
 *
 * Request (text, port 55356, repeated every second; without it all stops after 5 s):
 *   RTAP1 <session> <audio 0|1> <width> <height> <every> <burst> <pool MB>
 *     width 0: no picture. every: each n-th picture. burst: that many pictures in a row, once per session; 0: live
 * Answers (big-endian): magic RTAP, type, version, length of the rest, session, time in us, number; then
 *   A  underrun, channels, frames(16), clipped samples(32), 16-bit samples
 *   F  flips:       count(16), 0(16), then time(64), number(32), 0(32) each
 *   C  frame calls: count(16), 0(16), then time(64), number(32), fresh(32) each
 *   V  width, height, chunk, chunks (16 each), offset(32), R5G6B5 pixels; number: the picture, time: when drawn
 *   S  see send_status() */

#ifdef HAVE_AVTAP

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ppu-types.h>
#include <rsx/gcm_sys.h>
#include <rsx/rsx.h>
#include <sys/systime.h>
#include <sys/thread.h>

#include <net/net_compat.h>
#include <net/net_socket.h>
#include <retro_atomic.h>
#include <retro_spsc.h>

#include "../verbosity.h"
#include "avtap.h"

#define AVTAP_PORT      55356
#define AVTAP_LABEL     197 /* the RSX driver has 198 and 199, cores 68, 70 and 200 and up */
#define AVTAP_TIMEOUT   5000000
#define AVTAP_HEADER    28
#define AVTAP_CHUNK     1400
#define AVTAP_SLOTS     32
#define AVTAP_BLOCK_MAX 256
#define AVTAP_BLOCKS    256 /* 1.3 s of sound */
#define AVTAP_EVENT_RING (1024 * sizeof(struct event))

struct audio_block
{
   uint64_t time;
   uint32_t number;
   uint16_t frames, channels;
   uint32_t underrun, pad;
   float samples[AVTAP_BLOCK_MAX * 2];
};

struct event
{
   uint64_t time;
   uint32_t number, fresh;
};

enum { SLOT_FREE = 0, SLOT_DRAWING, SLOT_READY };

struct slot
{
   retro_atomic_int_t state;
   uint32_t fence, number;
   uint64_t time;
};

static struct
{
   sys_ppu_thread_t thread;
   int started;
   retro_atomic_int_t quit, ready; /* ready: the rings exist */
   retro_atomic_int_t audio_on, picture_on;

   /* One writer, one reader; the counters only grow */
   struct audio_block *blocks;
   retro_atomic_int_t blocks_in, blocks_out;
   retro_spsc_t flips, calls;
   uint32_t audio_number, flip_number, call_number, picture_number;
   retro_atomic_int_t underruns, audio_lost, events_lost, pictures_lost;

   /* Written by the sender while picture_on is 0, then read by the thread that draws */
   unsigned width, height, every, burst, pool_mb;
   retro_atomic_int_t burst_left;

   /* The thread that draws; the sender reads them once a slot is SLOT_READY */
   uint8_t *pool;
   uint32_t pool_offset, pool_size, fence;
   unsigned slots_used, slot_size, next_slot, skip;
   int pool_failed;
   struct slot slots[AVTAP_SLOTS];
   retro_atomic_int_t screen; /* width << 16 | height */

   /* The sender */
   int fd;
   struct sockaddr_in to;
   uint32_t session;
   uint64_t asked, began;
   uint32_t send_errors;
   int sending; /* slot, -1: none */
   unsigned chunk;
   uint32_t picture_next;
} T;

/* ---- the drivers' side ---- */

void avtap_audio(const float *block, unsigned frames, unsigned channels, int underrun)
{
   struct audio_block *b;
   unsigned i, in;
   uint32_t number;
   if (!retro_atomic_load_acquire_int(&T.audio_on))
      return;
   number = T.audio_number++;
   if (underrun)
      retro_atomic_inc_int(&T.underruns);
   in = (unsigned)retro_atomic_load_acquire_int(&T.blocks_in);
   if (     frames > AVTAP_BLOCK_MAX
         || in - (unsigned)retro_atomic_load_acquire_int(&T.blocks_out) >= AVTAP_BLOCKS)
   {
      retro_atomic_inc_int(&T.audio_lost);
      return;
   }
   b           = &T.blocks[in % AVTAP_BLOCKS];
   b->time     = sysGetSystemTime();
   b->number   = number;
   b->frames   = frames;
   b->channels = channels;
   b->underrun = underrun;
   /* The front pair of a wider layout */
   if (channels == 2)
      memcpy(b->samples, block, frames * 2 * sizeof(float));
   else
      for (i = 0; i < frames; i++)
      {
         b->samples[i * 2]     = block[i * channels];
         b->samples[i * 2 + 1] = block[i * channels + (channels > 1)];
      }
   retro_atomic_store_release_int(&T.blocks_in, (int)(in + 1));
}

static void add_event(retro_spsc_t *ring, uint32_t number, int fresh)
{
   struct event e;
   e.time   = sysGetSystemTime();
   e.number = number;
   e.fresh  = fresh;
   if (retro_spsc_write_avail(ring) < sizeof(e))
      retro_atomic_inc_int(&T.events_lost);
   else
      retro_spsc_write(ring, &e, sizeof(e));
}

void avtap_flip(void)
{
   if (retro_atomic_load_acquire_int(&T.audio_on))
      add_event(&T.flips, T.flip_number++, 1);
}

void avtap_core_frame(int fresh)
{
   if (retro_atomic_load_acquire_int(&T.audio_on))
      add_event(&T.calls, T.call_number++, fresh != 0);
}

/* Main memory that the RSX can write to. Kept: unmapping it under a running RSX isn't worth the risk. */
static int picture_pool(void)
{
   uint32_t size = T.pool_mb << 20;
   if (T.pool)
      return 1;
   if (T.pool_failed)
      return 0;
   T.pool = (uint8_t*)memalign(1 << 20, size);
   if (T.pool && gcmMapMainMemory(T.pool, size, &T.pool_offset) != 0)
   {
      free(T.pool);
      T.pool = NULL;
   }
   if (!T.pool)
   {
      T.pool_failed = 1;
      return 0;
   }
   T.pool_size = size;
   *(volatile uint32_t*)gcmGetLabelAddress(AVTAP_LABEL) = T.fence;
   return 1;
}

void avtap_picture(void *context_, uint32_t offset, unsigned width, unsigned height)
{
   gcmContextData *context = (gcmContextData*)context_;
   gcmTransferScale scale;
   gcmTransferSurface surface;
   struct slot *s;
   unsigned i;
   uint32_t done;

   retro_atomic_store_release_int(&T.screen, (int)(width << 16 | height));
   if (T.pool)
   {
      done = *(volatile uint32_t*)gcmGetLabelAddress(AVTAP_LABEL);
      for (i = 0; i < AVTAP_SLOTS; i++)
         if (     retro_atomic_load_acquire_int(&T.slots[i].state) == SLOT_DRAWING
               && (int32_t)(done - T.slots[i].fence) >= 0)
            retro_atomic_store_release_int(&T.slots[i].state, SLOT_READY);
   }
   if (!retro_atomic_load_acquire_int(&T.picture_on) || !picture_pool())
      return;
   if (T.slot_size != T.width * T.height * 2)
   {
      /* A new size: only once the sender has given everything back */
      for (i = 0; i < AVTAP_SLOTS; i++)
         if (retro_atomic_load_acquire_int(&T.slots[i].state) != SLOT_FREE)
            return;
      T.slot_size  = T.width * T.height * 2;
      T.slots_used = T.pool_size / ((T.slot_size + 127) & ~127u);
      if (T.slots_used > AVTAP_SLOTS)
         T.slots_used = AVTAP_SLOTS;
      T.next_slot  = 0;
   }
   if (!T.slots_used)
      return;
   if (T.burst)
   {
      if (retro_atomic_load_acquire_int(&T.burst_left) <= 0)
         return;
   }
   else if (T.skip)
   {
      T.skip--;
      return;
   }
   s = &T.slots[T.next_slot];
   if (retro_atomic_load_acquire_int(&s->state) != SLOT_FREE)
   {
      if (!T.burst)
         retro_atomic_inc_int(&T.pictures_lost);
      return;
   }

   memset(&scale, 0, sizeof(scale));
   memset(&surface, 0, sizeof(surface));
   surface.format   = GCM_TRANSFER_SURFACE_FORMAT_R5G6B5;
   surface.pitch    = T.width * 2;
   surface.offset   = T.pool_offset + T.next_slot * ((T.slot_size + 127) & ~127u);
   scale.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
   scale.format     = GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8;
   scale.operation  = GCM_TRANSFER_OPERATION_SRCCOPY;
   scale.clipW      = scale.outW = T.width;
   scale.clipH      = scale.outH = T.height;
   scale.ratioX     = rsxGetFixedSint32((float)width / T.width);
   scale.ratioY     = rsxGetFixedSint32((float)height / T.height);
   scale.inW        = width;
   scale.inH        = height;
   scale.pitch      = width * 4;
   scale.origin     = GCM_TRANSFER_ORIGIN_CORNER;
   scale.interp     = GCM_TRANSFER_INTERPOLATOR_LINEAR;
   scale.offset     = offset;
   rsxSetWaitForIdle(context);
   rsxSetTransferScaleMode(context, GCM_TRANSFER_LOCAL_TO_MAIN, GCM_TRANSFER_SURFACE);
   rsxSetTransferScaleSurface(context, &scale, &surface);
   rsxSetWaitForIdle(context);
   rsxSetWriteBackendLabel(context, AVTAP_LABEL, ++T.fence);

   s->fence    = T.fence;
   s->number   = T.picture_number++;
   s->time     = sysGetSystemTime();
   retro_atomic_store_release_int(&s->state, SLOT_DRAWING);
   T.next_slot = (T.next_slot + 1) % T.slots_used;
   T.skip      = T.every - 1;
   if (T.burst)
      retro_atomic_dec_int(&T.burst_left);
}

/* ---- the sender ---- */

static uint8_t *put16(uint8_t *p, unsigned v) { p[0] = v >> 8; p[1] = v; return p + 2; }
static uint8_t *put32(uint8_t *p, uint32_t v) { return put16(put16(p, v >> 16), v & 0xffff); }
static uint8_t *put64(uint8_t *p, uint64_t v) { return put32(put32(p, (uint32_t)(v >> 32)), (uint32_t)v); }

/* false: the network has no room now, try again later */
static int send_packet(uint8_t *packet, int type, uint64_t time, uint32_t number, const uint8_t *end)
{
   uint8_t *p = packet;
   ssize_t n;
   memcpy(p, "RTAP", 4); p += 4;
   *p++ = type;
   *p++ = 1;
   p    = put16(p, (unsigned)(end - packet - AVTAP_HEADER));
   p    = put32(p, T.session);
   p    = put64(p, time);
   p    = put32(p, number);
   put32(p, 0);
   n    = sendto(T.fd, (const char*)packet, end - packet, 0, (struct sockaddr*)&T.to, sizeof(T.to));
   if (n == end - packet)
      return 1;
   T.send_errors++;
   return 0;
}

static int send_audio(uint8_t *packet)
{
   const struct audio_block *b;
   uint8_t *p = packet + AVTAP_HEADER, *clips;
   uint32_t clipped = 0;
   unsigned i, out = (unsigned)retro_atomic_load_acquire_int(&T.blocks_out);
   if (out == (unsigned)retro_atomic_load_acquire_int(&T.blocks_in))
      return 0;
   b     = &T.blocks[out % AVTAP_BLOCKS];
   p     = put16(p, b->underrun);
   p     = put16(p, b->channels);
   p     = put16(p, b->frames);
   p     = put16(p, 0);
   clips = p;
   p    += 4;
   for (i = 0; i < b->frames * 2u; i++)
   {
      float v = b->samples[i];
      if (!(v <= 1.0f && v >= -1.0f)) /* also not a number */
      {
         clipped++;
         v = v > 0 ? 1.0f : v < 0 ? -1.0f : 0.0f;
      }
      p = put16(p, (uint16_t)(int16_t)(v * 32767.0f));
   }
   put32(clips, clipped);
   if (!send_packet(packet, 'A', b->time, b->number, p))
      retro_atomic_inc_int(&T.audio_lost);
   retro_atomic_store_release_int(&T.blocks_out, (int)(out + 1));
   return 1;
}

static void send_events(uint8_t *packet, int type, retro_spsc_t *ring)
{
   struct event e;
   unsigned count = 0;
   uint8_t *p     = packet + AVTAP_HEADER + 4;
   while (count < 60 && retro_spsc_read(ring, &e, sizeof(e)) == sizeof(e))
   {
      p = put64(p, e.time);
      p = put32(p, e.number);
      p = put32(p, e.fresh);
      count++;
   }
   if (!count)
      return;
   put32(packet + AVTAP_HEADER, count << 16);
   if (!send_packet(packet, type, sysGetSystemTime(), 0, p))
      while (count--)
         retro_atomic_inc_int(&T.events_lost);
}

/* One piece of the oldest picture */
static int send_picture(uint8_t *packet)
{
   uint8_t *p = packet + AVTAP_HEADER;
   struct slot *s;
   unsigned i, chunks, size;
   if (T.sending < 0)
   {
      for (i = 0; i < AVTAP_SLOTS; i++)
         if (     retro_atomic_load_acquire_int(&T.slots[i].state) == SLOT_READY
               && T.slots[i].time < T.began)
            retro_atomic_store_release_int(&T.slots[i].state, SLOT_FREE);
         else if (retro_atomic_load_acquire_int(&T.slots[i].state) == SLOT_READY
               && (T.sending < 0 || (int32_t)(T.slots[i].number - T.slots[T.sending].number) < 0))
            T.sending = (int)i;
      if (T.sending < 0)
         return 0;
      T.chunk = 0;
   }
   s      = &T.slots[T.sending];
   chunks = (T.slot_size + AVTAP_CHUNK - 1) / AVTAP_CHUNK;
   size   = T.slot_size - T.chunk * AVTAP_CHUNK;
   if (size > AVTAP_CHUNK)
      size = AVTAP_CHUNK;
   p = put16(p, T.width);
   p = put16(p, T.height);
   p = put16(p, T.chunk);
   p = put16(p, chunks);
   p = put32(p, T.chunk * AVTAP_CHUNK);
   memcpy(p, T.pool + (size_t)T.sending * ((T.slot_size + 127) & ~127u) + T.chunk * AVTAP_CHUNK, size);
   if (!send_packet(packet, 'V', s->time, s->number, p + size))
      return 0;
   if (++T.chunk >= chunks)
   {
      T.sending = -1;
      retro_atomic_store_release_int(&s->state, SLOT_FREE);
   }
   return 1;
}

static void send_status(uint8_t *packet)
{
   uint8_t *p = packet + AVTAP_HEADER;
   p = put32(p, T.audio_number);
   p = put32(p, retro_atomic_load_acquire_int(&T.underruns));
   p = put32(p, retro_atomic_load_acquire_int(&T.audio_lost));
   p = put32(p, retro_atomic_load_acquire_int(&T.events_lost));
   p = put32(p, retro_atomic_load_acquire_int(&T.pictures_lost));
   p = put32(p, T.send_errors);
   p = put32(p, retro_atomic_load_acquire_int(&T.screen));
   p = put32(p, T.pool_failed ? 0xffffffff : T.slots_used);
   send_packet(packet, 'S', sysGetSystemTime(), 0, p);
}

static void all_off(void)
{
   retro_atomic_store_release_int(&T.audio_on, 0);
   retro_atomic_store_release_int(&T.picture_on, 0);
   T.asked = 0;
}

static void take_request(const char *text, const struct sockaddr_in *from)
{
   unsigned session, audio, width, height, every, burst, pool;
   if (sscanf(text, "RTAP1 %u %u %u %u %u %u %u", &session, &audio, &width, &height, &every, &burst, &pool) != 7)
      return;
   /* The RSX wants lines of whole 64 bytes */
   if (width % 32 || width > 1280 || height > 720 || !every || every > 600 || burst > AVTAP_SLOTS || !pool || pool > 16
         || (width && !height))
      return;
   if (!retro_atomic_load_acquire_int(&T.ready))
   {
      if (     !(T.blocks = (struct audio_block*)calloc(AVTAP_BLOCKS, sizeof(*T.blocks)))
            || !retro_spsc_init(&T.flips, AVTAP_EVENT_RING)
            || !retro_spsc_init(&T.calls, AVTAP_EVENT_RING))
      {
         RARCH_ERR("[AVTAP] no memory\n");
         return;
      }
      retro_atomic_store_release_int(&T.ready, 1);
   }
   T.to    = *from;
   T.asked = sysGetSystemTime();
   if (session == T.session && retro_atomic_load_acquire_int(&T.audio_on))
      return;
   retro_atomic_store_release_int(&T.picture_on, 0);
   usleep(50000); /* past any picture being taken with the old size */
   T.session = session;
   if (!T.pool)
      T.pool_mb = pool;
   /* What the last session left: send_picture throws away its pictures */
   retro_atomic_store_release_int(&T.audio_on, 0);
   usleep(20000);
   T.sending = -1;
   T.began   = sysGetSystemTime();
   retro_atomic_store_release_int(&T.blocks_out, retro_atomic_load_acquire_int(&T.blocks_in));
   retro_spsc_skip(&T.flips, retro_spsc_read_avail(&T.flips));
   retro_spsc_skip(&T.calls, retro_spsc_read_avail(&T.calls));
   T.width  = width;
   T.height = height;
   T.every  = every;
   T.burst  = burst;
   retro_atomic_store_release_int(&T.burst_left, (int)burst);
   (void)audio;
   retro_atomic_store_release_int(&T.audio_on, 1);
   retro_atomic_store_release_int(&T.picture_on, width != 0);
   RARCH_LOG("[AVTAP] session %u: picture %ux%u, every %u, burst %u\n", session, width, height, every, burst);
}

static int open_socket(void)
{
   struct sockaddr_in a;
   int fd = socket(AF_INET, SOCK_DGRAM, 0);
   if (fd < 0)
      return -1;
   memset(&a, 0, sizeof(a));
   a.sin_family      = AF_INET;
   a.sin_port        = htons(AVTAP_PORT);
   a.sin_addr.s_addr = htonl(INADDR_ANY);
   if (!socket_nonblock(fd) || bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0)
   {
      socket_close(fd);
      return -1;
   }
   return fd;
}

static void sender(void *unused)
{
   static uint8_t packet[AVTAP_HEADER + AVTAP_CHUNK + 64];
   uint64_t status = 0, events = 0;
   (void)unused;
   while (!retro_atomic_load_acquire_int(&T.quit))
   {
      char text[128];
      struct sockaddr_in from;
      socklen_t size = sizeof(from);
      ssize_t n;
      uint64_t now;
      unsigned i;
      int busy = 0;

      /* RetroArch brings the network up; until then there is no socket */
      if (T.fd < 0 && (T.fd = open_socket()) < 0)
      {
         usleep(500000);
         continue;
      }
      n = recvfrom(T.fd, text, sizeof(text) - 1, 0, (struct sockaddr*)&from, &size);
      if (n > 0)
      {
         text[n] = '\0';
         take_request(text, &from);
      }
      if (!T.asked)
      {
         usleep(100000);
         continue;
      }
      now = sysGetSystemTime();
      if (now - T.asked > AVTAP_TIMEOUT)
      {
         all_off();
         continue;
      }
      /* Sound first: it must not wait for pictures */
      for (i = 0; i < 16 && send_audio(packet); i++)
         busy = 1;
      if (now - events > 100000)
      {
         events = now;
         send_events(packet, 'F', &T.flips);
         send_events(packet, 'C', &T.calls);
      }
      if (now - status > 1000000)
      {
         status = now;
         send_status(packet);
      }
      /* Paced, one piece at a time: the PS3's Wi-Fi dropped half of them, with no error, when four went
       * out together (about 7 Mbit/s this way) */
      if (send_picture(packet))
         usleep(1500);
      else
         usleep(busy ? 1000 : 3000);
   }
   all_off();
   if (T.fd >= 0)
      socket_close(T.fd);
   T.fd = -1;
   sysThreadExit(0);
}

void avtap_start(void)
{
   unsigned i;
   if (T.started)
      return;
   T.fd      = -1;
   T.sending = -1;
   retro_atomic_int_init(&T.quit, 0);
   retro_atomic_int_init(&T.ready, 0);
   retro_atomic_int_init(&T.audio_on, 0);
   retro_atomic_int_init(&T.picture_on, 0);
   retro_atomic_int_init(&T.blocks_in, 0);
   retro_atomic_int_init(&T.blocks_out, 0);
   retro_atomic_int_init(&T.underruns, 0);
   retro_atomic_int_init(&T.audio_lost, 0);
   retro_atomic_int_init(&T.events_lost, 0);
   retro_atomic_int_init(&T.pictures_lost, 0);
   retro_atomic_int_init(&T.burst_left, 0);
   retro_atomic_int_init(&T.screen, 0);
   for (i = 0; i < AVTAP_SLOTS; i++)
      retro_atomic_int_init(&T.slots[i].state, SLOT_FREE);
   /* 2500: behind the game (1000) and the sound (1500) */
   if (sysThreadCreate(&T.thread, sender, NULL, 2500, 0x4000, THREAD_JOINABLE, (char*)"avtap") == 0)
   {
      T.started = 1;
      RARCH_LOG("[AVTAP] debug build: sound and video can be measured on UDP port %d\n", AVTAP_PORT);
   }
}

void avtap_stop(void)
{
   u64 result;
   if (!T.started)
      return;
   retro_atomic_store_release_int(&T.quit, 1);
   sysThreadJoin(T.thread, &result);
   T.started = 0;
}

#endif
