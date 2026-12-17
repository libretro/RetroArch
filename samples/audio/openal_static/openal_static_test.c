/* The OpenAL driver on static buffers (AL_EXT_STATIC_BUFFER), against
 * the real OpenAL Soft: its wave backend writes what it mixes to a
 * file, and what it mixed is compared with what the driver was given.
 *
 * On static buffers every AL buffer plays its own slice of the
 * driver's memory, and write() copies into the slice of a buffer the
 * source has finished with. What has to hold:
 *
 * - every slice is the buffer's own, so no write lands in a buffer
 *   still queued: the audio comes out whole and in order, over many
 *   more writes than there are buffers, with the short last chunk of
 *   each write moving buffers between sizes;
 * - writes whose size is not whole buffers cost AL no storage: the
 *   allocations AL makes on a write are counted, against the same
 *   writes through alBufferData() (OpenAL Soft reallocates a buffer's
 *   storage, zero-filled, whenever its size changes);
 * - frames_consumed() counts what each buffer held, the short last
 *   chunk of a write included, not a full buffer for every one: once
 *   played out it is exactly the frames written;
 * - a library without the extension keeps alBufferData(), which
 *   openal_notify_test covers.
 *
 * The source is set to direct channels and the backend to float with
 * no limiter, so the mix is the input sample for sample once the
 * start-up fade has passed. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>

#include "../../../audio/drivers/openal.c"

#ifndef AL_DIRECT_CHANNELS_SOFT
#define AL_DIRECT_CHANNELS_SOFT 0x1033
#endif

static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* AL's allocations, counted while a write runs. OpenAL Soft takes its
 * memory through these; the driver's own thread is the only one
 * counting. Not under a sanitizer, which owns the allocator: there the
 * run checks the audio and the memory, and leaves the count alone. */
static unsigned long allocs;
static int counting;
#ifndef OPENAL_STATIC_NO_COUNT
static void *(*real_malloc)(size_t);
static int (*real_memalign)(void**, size_t, size_t);
void *malloc(size_t n)
{
   if (!real_malloc)
      real_malloc = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
   if (counting)
      allocs++;
   return real_malloc(n);
}
int posix_memalign(void **p, size_t a, size_t n)
{
   if (!real_memalign)
      real_memalign = (int (*)(void**, size_t, size_t))dlsym(RTLD_NEXT, "posix_memalign");
   if (counting)
      allocs++;
   return real_memalign(p, a, n);
}
#endif

#define RATE   48000
#define WRITE  6400       /* 800 stereo float frames: not whole buffers */
#define WRITES 120        /* two seconds, many times round the buffers */

static float seq_value(unsigned n)
{
   /* Exact in float, inside the mix's range, never repeating within
    * the run: (n % 8191 - 4095) / 16384 with a slow ramp folded in */
   return (float)((int)(n % 8191) - 4095) / 16384.0f
        + (float)(n / 8191) / 1048576.0f;
}

int main(void)
{
   static float buf[WRITE / sizeof(float)];
   static const char *conf = "openal_static.conf";
   static const char *wav  = "openal_static_out.wav";
   FILE    *f;
   al_t    *al;
   unsigned rate = 0, seq = 0, w;
   unsigned long static_allocs, copy_allocs;

   f = fopen(conf, "w");
   fprintf(f, "[general]\ndrivers=wave\nsample-type=float32\nchannels=stereo\n"
         "frequency=%d\noutput-limiter=false\ndither=false\nperiod_size=512\n"
         "[wave]\nfile=%s\n", RATE, wav);
   fclose(f);
   setenv("ALSOFT_CONF", conf, 1);
   unsetenv("ALSOFT_DRIVERS");
   remove(wav);

   /* A deep queue: a source that runs dry restarts with a fade, which
    * a sample-for-sample comparison would read as damage. A sanitizer
    * slows the writer, not OpenAL's mixer. */
   if (!(al = (al_t*)al_init(NULL, RATE, 500, &rate)))
   {
      printf("FAIL: no OpenAL device\n");
      return 1;
   }
   CHECK(al->static_data && al->static_mem,
         "OpenAL Soft offers AL_EXT_STATIC_BUFFER, and the driver takes it");
   CHECK(al->format == alGetEnumValue("AL_FORMAT_STEREO_FLOAT32"),
         "stereo float");
   alSourcei(al->source, AL_DIRECT_CHANNELS_SOFT, AL_TRUE);

   /* Static: the writes, through write(), blocking on the device */
   {
      void *span = NULL;
      size_t free_count = al->res_ptr;
      CHECK(al_write_begin(al, WRITE, &span) && span, "reserve static slice");
      CHECK(al_write_end(al, 0) == 0 && al->res_ptr == free_count,
            "cancel returns the static slice");
   }
   allocs = 0;
   for (w = 0; w < WRITES; w++)
   {
      size_t i;
      for (i = 0; i < WRITE / sizeof(float); i++)
         buf[i] = seq_value(seq++);
      counting = 1;
      if (w & 1)
      {
         size_t pos = 0;
         while (pos < WRITE)
         {
            void *span;
            size_t n;
            if (!al_wait_free(al, 1))
               break;
            n = al_write_begin(al, OPENAL_BUFSIZE, &span);
            if (!n)
               break;
            n = MIN(n, WRITE - pos);
            memcpy(span, (uint8_t*)buf + pos, n);
            if (al_write_end(al, n) != (ssize_t)n)
               break;
            pos += n;
         }
         CHECK(pos == WRITE, "lent write %u taken whole", w);
      }
      else
         CHECK(al_write(al, buf, WRITE) == WRITE, "write %u taken whole", w);
      counting = 0;
   }
   static_allocs = allocs;
   CHECK(al_underruns(al) == 0, "the queue never ran dry: %u underruns",
         (unsigned)al_underruns(al));

   /* Played out */
   {
      ALint q = 1;
      int   laps = 400;
      while (q > 0 && laps--)
      {
         usleep(5000);
         alGetSourcei(al->source, AL_BUFFERS_QUEUED, &q);
         al_unqueue_buffers(al);
         alGetSourcei(al->source, AL_BUFFERS_QUEUED, &q);
      }
   }

   CHECK(al_frames_consumed(al) == (size_t)WRITES * (WRITE / al->frame_size),
         "played out, frames consumed is the frames written: %u of %u",
         (unsigned)al_frames_consumed(al),
         (unsigned)(WRITES * (WRITE / al->frame_size)));

   /* The same writes through alBufferData(), for the count */
   {
      al_buffer_data_static_t keep = al->static_data;
      al->static_data = NULL;
      allocs = 0;
      for (w = 0; w < 24; w++)
      {
         counting = 1;
         al_write(al, buf, WRITE);
         counting = 0;
      }
      copy_allocs     = allocs;
      al->static_data = keep;
   }
   printf("AL allocations per write: static %.2f, alBufferData %.2f\n",
         static_allocs / (double)WRITES, copy_allocs / 24.0);
#ifndef OPENAL_STATIC_NO_COUNT
   CHECK(static_allocs * 24 < copy_allocs * WRITES,
         "static buffers cost AL fewer allocations than alBufferData");
#endif
   al_free(al);

   /* The file: float stereo after a 44-byte header (OpenAL Soft writes
    * WAVE_FORMAT_EXTENSIBLE; find the data chunk) */
   {
      long   size;
      char  *wavbuf;
      size_t at, n, total = (size_t)WRITES * (WRITE / sizeof(float));
      const float *pcm = NULL;
      size_t samples = 0, start = (size_t)-1;
      f = fopen(wav, "rb");
      CHECK(f != NULL, "the wave backend wrote %s", wav);
      if (!f)
         return 1;
      fseek(f, 0, SEEK_END);
      size   = ftell(f);
      fseek(f, 0, SEEK_SET);
      wavbuf = (char*)malloc((size_t)size);
      n      = fread(wavbuf, 1, (size_t)size, f);
      fclose(f);
      for (at = 12; at + 8 <= n; )
      {
         uint32_t len;
         memcpy(&len, wavbuf + at + 4, 4);
         if (!memcmp(wavbuf + at, "data", 4))
         {
            pcm     = (const float*)(wavbuf + at + 8);
            samples = (n - at - 8) / sizeof(float);
            break;
         }
         at += 8 + len;
      }
      CHECK(pcm != NULL, "a data chunk");
      /* Past the start-up fade: find a sample from the second write and
       * line the sequence up from there */
      if (pcm)
      {
         size_t i, from = WRITE / sizeof(float), bad = 0;
         float  key = seq_value((unsigned)from);
         for (i = 0; i < samples; i++)
            if (pcm[i] == key && i + 1 < samples
                  && pcm[i + 1] == seq_value((unsigned)from + 1))
            {
               start = i;
               break;
            }
         CHECK(start != (size_t)-1, "the second write is in the mix");
         if (start != (size_t)-1)
         {
            size_t left = total - from;
            CHECK(start + left <= samples, "and all that follows it: %u of %u",
                  (unsigned)(samples - start), (unsigned)left);
            if (start + left > samples)
               left = samples - start;
            for (i = 0; i < left; i++)
               if (pcm[start + i] != seq_value((unsigned)(from + i)))
               {
                  if (!bad)
                     printf("  first difference at %u: %g, wanted %g\n", (unsigned)i,
                           pcm[start + i], seq_value((unsigned)(from + i)));
                  bad++;
               }
            CHECK(bad == 0, "played exactly as written, in order: %u samples differ",
                  (unsigned)bad);
         }
      }
      free(wavbuf);
   }
   remove(wav);
   remove(conf);
   printf("OpenAL static buffers: %u failures\n", failures);
   return failures ? 1 : 0;
}
