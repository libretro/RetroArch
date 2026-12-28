/* audio/drivers/oss.c's write_avail() and buffer_size() on a device that
 * cannot answer, and its wait_writable() on a device whose select()
 * does not wait for room.
 *
 * Both reports ask SNDCTL_DSP_GETOSPACE, and write_avail() is asked
 * every frame: a device that has gone away failed it every frame, and
 * each failure was a logged error. And buffer_size() answered 1 rather
 * than 0, which is how a driver says it has no size - audio_driver.h:
 * zero turns rate control off for the session; a one-byte buffer gave
 * it a setpoint of half a byte.
 *
 * The wait is RetroFW's jz4760 OSS driver, which has no poll method:
 * select() reports the descriptor ready at once, full or not, while
 * GETOSPACE counts whole free fragments. The threaded pipeline's
 * consumer asks wait_writable() for room, and the 0 that eight instant
 * wakes without room returned sent it straight back to ask again. At
 * real-time priority on that single core nothing else ran. The wait is
 * the blocking write's, which sleeps in the driver until a fragment is
 * played.
 *
 * free() on a device whose SNDCTL_DSP_RESET fails returned before
 * closing it, leaking the descriptor, the stage and the driver.
 *
 * Built with RETROFW=1: that driver's DMA moves 16-byte units, drops a
 * node's remainder and starts no transfer for a node under one unit.
 * The threaded pipeline writes any number of frames, and every
 * remainder dropped was a click - static, at its rate of writes.
 *
 * The driver is this translation unit; a closed descriptor makes the
 * real ioctl fail. ioctl and select are the driver's by name, and
 * write and close are wrapped (--wrap), so one descriptor is the
 * modelled device. A C library with a 64-bit time_t on a 32-bit system
 * links the first two under other names, which --wrap would miss. */

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>

static int dev_ioctl(int fd, unsigned long req, ...);
static int dev_select(int n, fd_set *r, fd_set *w, fd_set *e,
      struct timeval *tv);
#define ioctl  dev_ioctl
#define select dev_select
#include "../../../audio/drivers/oss.c"
#undef ioctl
#undef select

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

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; log_lines++; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; log_lines++; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; log_lines++; }
uint32_t audio_driver_requested_layout(void) { return 0x3; }
unsigned audio_layout_channels(uint32_t layout) { (void)layout; return 2; }

/* The modelled device: jz4760_i2s.c's playback endpoint. */
#define DEV_FD        1000
#define DEV_FRAGSIZE  16384
#define DEV_FRAGS     16
/* A publish of 16-bit stereo at 32 kHz and 60 fps, in samples */
#define DEV_PUBLISH   1066

static int      dev_free_nodes;
static unsigned dev_selects;
static unsigned dev_write_sleeps;
/* select() as a driver without a poll method answers it (1), or as one
 * that waits for a fragment and times out on a full device (0) */
static int      dev_select_blind;
static unsigned dev_closes;
/* What the DMA played, and the nodes it could not play whole */
static uint8_t  dev_played[1 << 16];
static size_t   dev_played_bytes;
static unsigned dev_cut_nodes;

ssize_t __real_write(int fd, const void *buf, size_t len);
int __real_close(int fd);

int __wrap_close(int fd)
{
   if (fd != DEV_FD)
      return __real_close(fd);
   dev_closes++;
   return 0;
}

static int dev_ioctl(int fd, unsigned long req, ...)
{
   va_list ap;
   void *arg;
   va_start(ap, req);
   arg = va_arg(ap, void*);
   va_end(ap);
   if (fd != DEV_FD)
      return ioctl(fd, req, arg);
   if (req == SNDCTL_DSP_GETOSPACE)
   {
      audio_buf_info *info = (audio_buf_info*)arg;
      info->fragments      = dev_free_nodes;
      info->fragstotal     = DEV_FRAGS;
      info->fragsize       = DEV_FRAGSIZE;
      info->bytes          = dev_free_nodes * DEV_FRAGSIZE;
      return 0;
   }
   return -1;
}

static int dev_select(int n, fd_set *r, fd_set *w, fd_set *e,
      struct timeval *tv)
{
   if (!w || !FD_ISSET(DEV_FD, w))
      return select(n, r, w, e, tv);
   dev_selects++;
   if (dev_select_blind)
      return 1;
   FD_ZERO(w);
   return 0;
}

/* A node per fragment's worth, however short, as endpoint_put_userdata()
 * takes them; a blocking write on a full device sleeps until the DMA
 * interrupt frees one. */
static const void *dev_write_src;
/* While set, a write takes at most this much, as one that may not wait
 * takes a fragment. */
static size_t dev_take;

ssize_t __wrap_write(int fd, const void *buf, size_t len)
{
   size_t done = 0;
   if (fd != DEV_FD)
      return __real_write(fd, buf, len);
   dev_write_src = buf;
   if (dev_take && len > dev_take)
      len = dev_take;
   while (done < len)
   {
      size_t n = len - done;
      if (n > DEV_FRAGSIZE)
         n = DEV_FRAGSIZE;
      if (!dev_free_nodes)
      {
         dev_write_sleeps++;
         dev_free_nodes++;
      }
      dev_free_nodes--;
      if (n % 16)
         dev_cut_nodes++;
#ifdef RETROFW
      n -= n % 16;
#endif
      if (dev_played_bytes + n <= sizeof(dev_played))
         memcpy(dev_played + dev_played_bytes,
               (const uint8_t*)buf + done, n);
      dev_played_bytes += n;
      done += len - done > DEV_FRAGSIZE ? DEV_FRAGSIZE : len - done;
   }
   return (ssize_t)done;
}

static void dev_close(oss_audio_t *oss)
{
#ifdef RETROFW
   free(oss->units);
#endif
   free(oss->stage);
   memset(oss, 0, sizeof(*oss));
}

static void dev_open(oss_audio_t *oss, int blind)
{
   dev_close(oss);
   oss->fd          = DEV_FD;
   oss->rate        = 32000;
   oss->channels    = 2;
   dev_free_nodes   = 0;
   dev_selects      = 0;
   dev_write_sleeps = 0;
   dev_select_blind = blind;
   dev_played_bytes = 0;
   dev_cut_nodes    = 0;
}

int main(void)
{
   static int16_t pcm[DEV_PUBLISH];
   oss_audio_t oss;
   unsigned frame;
   unsigned selects;
   size_t room;

   memset(&oss, 0, sizeof(oss));
   oss.fd = -1;   /* a device that has gone away */

   for (frame = 0; frame < 60; frame++)
      CHECK(oss_write_avail(&oss) == 0, "no room from a device that cannot say",
            oss_write_avail(&oss), 0);
   CHECK(oss_buffer_size(&oss) == 0, "no size from a device that cannot say",
         oss_buffer_size(&oss), 0);
   CHECK(log_lines == 0, "a second of frames logs nothing", log_lines, 0);

   /* A full device whose select() reports ready at once: each pass asks
    * for a publish's worth of room, and the room is claimed so the
    * write sleeps in the driver - and once that is found, select() is
    * not asked again. */
   dev_open(&oss, 1);
   for (frame = 0; frame < 60; frame++)
   {
      room = oss_wait_writable(&oss, sizeof(pcm));
      CHECK(room > 0, "a full poll-less device hands the wait to the write",
            room, frame);
      if (!room)
         break;
      CHECK(oss_write(&oss, pcm, sizeof(pcm)) == (ssize_t)sizeof(pcm),
            "the claimed write is taken whole", frame, 0);
   }
   CHECK(dev_write_sleeps == 60, "every write waited in the driver",
         dev_write_sleeps, 60);
   selects = dev_selects;
   CHECK(selects <= OSS_WAIT_WRITABLE_LAPS + 1,
         "select() is not asked again once it has woken without room",
         selects, OSS_WAIT_WRITABLE_LAPS + 1);
   CHECK(log_lines == 0, "and nothing is logged while it plays", log_lines, 0);

   /* Non-blocking, the write would refuse: no room is claimed, and
    * select() is still not asked. */
   oss.nonblock = true;
   room = oss_wait_writable(&oss, sizeof(pcm));
   CHECK(room == 0, "a non-blocking poll-less device claims no room", room, 0);
   CHECK(dev_selects == selects, "nor asks select() again",
         dev_selects, selects);
   oss.nonblock = false;

   /* With room, the free space comes back, as it always did. */
   dev_free_nodes = 3;
   room = oss_wait_writable(&oss, sizeof(pcm));
   CHECK(room == 3 * DEV_FRAGSIZE, "room on a poll-less device is the free space",
         room, 3 * DEV_FRAGSIZE);

   /* A full device whose select() does wait, and times out: the pass is
    * skipped after one bounded wait, and the device is not taken for a
    * poll-less one. */
   dev_open(&oss, 0);
   room = oss_wait_writable(&oss, sizeof(pcm));
   CHECK(room == 0, "a stalled device with a working select() skips the pass",
         room, 0);
   CHECK(dev_selects == 1, "after one bounded wait", dev_selects, 1);
   CHECK(!oss.select_blind, "and is not latched as poll-less", 1, 0);

   {
      int16_t quad[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
      dev_open(&oss, 1);
      oss.channels = 4;
      CHECK(oss_write(&oss, quad, sizeof(quad)) == 16,
            "quad accepts only the two complete frames", 0, 16);
      CHECK(dev_write_src == quad && !oss.stage,
            "quad writes directly from the caller", 0, 0);
      CHECK(dev_played_bytes == 16 && !memcmp(dev_played, quad, 16),
            "quad preserves channel order", dev_played_bytes, 16);
   }

#ifndef RETROFW
   /* 5.1 and 7.1 in OSS's order whatever the device takes at a time,
    * the caller offering again what a write did not report taken - a
    * fragment ends inside a 5.1 frame. The staging never moves. */
   {
      static const unsigned slots[8] = { 0, 1, 4, 5, 2, 3, 6, 7 };
      static const size_t takes[]    = { 0, 1024, 4096, 2, 10 };
      static int16_t in[2500 * 8], want[2500 * 8];
      unsigned ch, t, c;
      for (ch = 6; ch <= 8; ch += 2)
         for (t = 0; t < sizeof(takes) / sizeof(takes[0]); t++)
         {
            const size_t fb     = ch * sizeof(int16_t);
            const size_t frames = takes[t] && takes[t] < 1024 ? 200 : 2500;
            size_t f, at = 0, offer = 7;
            unsigned laps = 100000;
            const int16_t *stage;
            for (f = 0; f < frames; f++)
               for (c = 0; c < ch; c++)
               {
                  in[f * ch + c]   = (int16_t)(f * 8 + c);
                  want[f * ch + c] = (int16_t)(f * 8 + slots[c]);
               }
            dev_open(&oss, 1);
            dev_free_nodes = 1 << 20;
            oss.channels   = ch;
            oss.stage      = (int16_t*)malloc(OSS_STAGE_FRAMES * fb);
            stage          = oss.stage;
            dev_take       = takes[t];
            while (at < frames && --laps)
            {
               ssize_t w;
               size_t n = frames - at < offer ? frames - at : offer;
               w        = oss_write(&oss, in + at * ch, n * fb);
               CHECK(w >= 0 && !((size_t)w % fb) && (size_t)w <= n * fb,
                     "whole frames are taken", w, n * fb);
               if (w < 0)
                  break;
               at    += (size_t)w / fb;
               offer  = offer * 3 % 2003 + 1;
            }
            CHECK(at == frames, "the device got it all", at, frames);
            while (oss.tail_bytes && !oss_write(&oss, in, fb)) { }
            CHECK(oss.stage == stage, "nothing is allocated to play", ch, t);
            CHECK(dev_played_bytes >= frames * fb
                  && !memcmp(dev_played, want, frames * fb),
                  "every channel in its slot", ch, takes[t]);
            CHECK(oss.frames_written >= frames, "frames counted",
                  oss.frames_written, frames);
            dev_take = 0;
         }
   }
#endif

#ifdef RETROFW
   /* Writes of any number of frames - one, three, a publish - play
    * whole and in order, the last few frames held for the next. */
   {
      static uint8_t in[16384];
      static const size_t frames[] = { 533, 1, 3, 2, 534, 7, 1066, 5 };
      size_t i, off = 0;
      for (i = 0; i < sizeof(in); i++)
         in[i] = (uint8_t)(i * 7 + 3);
      dev_open(&oss, 1);
      dev_free_nodes = DEV_FRAGS;
      for (i = 0; i < sizeof(frames) / sizeof(frames[0]); i++)
      {
         size_t bytes = frames[i] * 4;
         CHECK(oss_write(&oss, in + off, bytes) == (ssize_t)bytes,
               "a write is taken whole", i, bytes);
         off += bytes;
      }
      CHECK(dev_cut_nodes == 0, "every node is whole DMA units",
            dev_cut_nodes, 0);
      CHECK(dev_played_bytes <= off && off - dev_played_bytes < 16,
            "all but a remainder under a unit is played",
            dev_played_bytes, off);
      CHECK(!memcmp(dev_played, in, dev_played_bytes),
            "what plays is what was written, in order", 0, 0);
   }
#endif
   dev_close(&oss);

   /* SNDCTL_DSP_RESET fails on the modelled device: free() still closes
    * it, and LeakSanitizer sees the stage and the driver freed. */
   {
      oss_audio_t *heap = (oss_audio_t*)calloc(1, sizeof(*heap));
      heap->fd          = DEV_FD;
      heap->stage       = (int16_t*)malloc(64);
      dev_closes        = 0;
      oss_free(heap);
      CHECK(dev_closes == 1, "a device that cannot reset is still closed",
            dev_closes, 1);
   }

   if (failures)
   {
      printf("[fail] oss_report_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] oss_report_test\n");
   return 0;
}
