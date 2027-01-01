/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_mixer_loop_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Regression test for a repeating mixer voice that stops producing
 * audio at its first loop point (libretro/RetroArch#19262).
 *
 * The menu's background music is a repeating stream voice, and the
 * mixer's repeat path is: read, and if nothing came out, seek the
 * stream back to zero and read again.  Two independent things have to
 * hold for that to terminate, and each has been broken separately:
 *
 *   - The decoder's seek has to actually put the stream somewhere
 *     readable.  audio_transfer's Vorbis arm bounds emission by the
 *     container's summed granule positions, and a seek that moved the
 *     stream without moving the emission cursor left the bound already
 *     spent, so every read after the loop point produced nothing.  The
 *     seek reported success, so the caller had no way to tell.
 *
 *   - The mixer has to give up if the seek did not help.  It looped on
 *     `goto again` with the seek's result discarded and no bound, so an
 *     unreadable stream spun the audio path at full speed with no
 *     frame ever emitted.  Not a deadlock and not a crash: the process
 *     stays alive, burns a core, and the frontend simply stops.
 *
 * Both halves are covered, and the failures they produce are
 * deliberately different, because that is what tells them apart.
 *
 *   1, 2  audio_transfer directly: after a seek to zero a stream hands
 *         out the same audio it just did, to the byte.  That is the
 *         contract the mixer's repeat path is built on.  WAV as well
 *         as Vorbis, so a second decoder holds the same line.
 *
 *   3     The mixer's repeat path on a real coded stream, which is the
 *         end-to-end shape of the report.  Two assertions, one per
 *         half: the run terminates, and the voice is still audible on
 *         the last call.  A broken decoder with the guard in place
 *         fails the second - a stopped voice, reported.  A broken
 *         decoder without it never reaches the assertion at all and
 *         the watchdog reports a spin.  Both are failures; which one
 *         appears says which half regressed.
 *
 *   4     A stream with no audio in it, which is the shape the guard
 *         exists for.  It does not currently get that far - the empty
 *         WAV is refused before a voice is made - so this records
 *         where the line is rather than crossing it.  Should some
 *         future arm let such a stream through, this is where it will
 *         show up, bounded by the watchdog instead of hanging.
 *
 *   5     The guard did not overshoot into cutting off sounds shorter
 *         than one mixing buffer, which legitimately wrap several
 *         times inside a single call.
 *
 * A spin is a hang, and a hang is not a test result, so the whole run
 * sits under a watchdog where one is available.  What it prints names
 * the case, because by then the stack is not going to.
 *
 * Self-contained: the Vorbis fixture is embedded and the WAV ones are
 * built in memory.  Takes no arguments.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <audio/audio_mixer.h>
#include <audio/audio_mix.h>
#include <features/features_cpu.h>
#include <formats/audio.h>
#ifdef HAVE_RAC3
#include <formats/rac3.h>
#ifdef HAVE_RLPCM
#include <formats/rlpcm.h>
#endif
#include <math.h>
#endif

#include "ogg_fixture.h"

#if defined(__unix__) || defined(__APPLE__)
#include <signal.h>
#include <unistd.h>
#define HAVE_WATCHDOG 1
#endif

#define MIX_RATE       8000
#define MIX_FRAMES     1024
#define MIX_SAMPLES    (MIX_FRAMES * 2)

/* Enough mixing calls to pass the fixture's own length many times
 * over, so the repeat path is not merely reached but re-entered. */
#define MIX_CALLS      400

/* Seconds the whole run is allowed.  Generous by three orders of
 * magnitude against what it costs when it works, so this only ever
 * fires on a spin. */
#define WATCHDOG_SECS  30

typedef struct pcm_fixture
{
   int16_t samples[16];
   size_t position, available, observed;
   unsigned releases, lends, commits;
   bool lent;
} pcm_fixture_t;

static const char *current_case = "startup";

#ifdef HAVE_WATCHDOG
static void watchdog_fired(int sig)
{
   (void)sig;
   /* Deliberately write(2) and _exit(2): this runs from a signal
    * handler, and by definition the thing it interrupted was not
    * making progress. */
   {
      static const char msg[] =
         "\nFAIL: watchdog fired - the mixer is spinning in ";
      ssize_t ignored;
      ignored = write(2, msg, sizeof(msg) - 1);
      ignored = write(2, current_case, strlen(current_case));
      ignored = write(2, "\n", 1);
      (void)ignored;
   }
   _exit(1);
}
#endif

/* ------------------------------------------------------------------ */

/* A PCM16 WAV holding 'frames' frames of a triangle at 'rate', mono.
 * Zero frames is a legitimate ask: a header with an empty data chunk
 * is what case 4 needs. */
static unsigned char *make_wav(unsigned frames, unsigned rate,
      size_t *size_out)
{
   unsigned char *w;
   size_t         data_bytes = (size_t)frames * 2;
   size_t         total      = 44 + data_bytes;
   unsigned       i;
   unsigned long  byte_rate  = (unsigned long)rate * 2;

   if (!(w = (unsigned char*)calloc(1, total)))
      return NULL;

   memcpy(w,      "RIFF", 4);
   w[4]  = (unsigned char)((total - 8)       & 0xff);
   w[5]  = (unsigned char)(((total - 8) >> 8)  & 0xff);
   w[6]  = (unsigned char)(((total - 8) >> 16) & 0xff);
   w[7]  = (unsigned char)(((total - 8) >> 24) & 0xff);
   memcpy(w + 8,  "WAVEfmt ", 8);
   w[16] = 16;                            /* fmt chunk size      */
   w[20] = 1;                             /* PCM                 */
   w[22] = 1;                             /* channels            */
   w[24] = (unsigned char)( rate        & 0xff);
   w[25] = (unsigned char)((rate >> 8)  & 0xff);
   w[26] = (unsigned char)((rate >> 16) & 0xff);
   w[27] = (unsigned char)((rate >> 24) & 0xff);
   w[28] = (unsigned char)( byte_rate        & 0xff);
   w[29] = (unsigned char)((byte_rate >> 8)  & 0xff);
   w[30] = (unsigned char)((byte_rate >> 16) & 0xff);
   w[31] = (unsigned char)((byte_rate >> 24) & 0xff);
   w[32] = 2;                             /* block align         */
   w[34] = 16;                            /* bits per sample     */
   memcpy(w + 36, "data", 4);
   w[40] = (unsigned char)( data_bytes        & 0xff);
   w[41] = (unsigned char)((data_bytes >> 8)  & 0xff);
   w[42] = (unsigned char)((data_bytes >> 16) & 0xff);
   w[43] = (unsigned char)((data_bytes >> 24) & 0xff);

   for (i = 0; i < frames; i++)
   {
      /* Never zero, so "did any audio come out" is answerable by
       * looking for a nonzero sample. */
      int      tri = (int)(i % 64) * 500 - 16000;
      unsigned s   = (unsigned)(int16_t)tri;
      w[44 + i * 2]     = (unsigned char)( s       & 0xff);
      w[44 + i * 2 + 1] = (unsigned char)((s >> 8) & 0xff);
   }

   *size_out = total;
   return w;
}

/* ------------------------------------------------------------------ */

/* Drain a stream to its end, into 'buf' when there is room for it.
 * A read writes channels samples per frame and leaves the rest of the
 * buffer alone, so the copy has to follow the channel count or it
 * carries stale samples from the previous read into the comparison. */
static size_t drain(void *h, enum audio_type_enum type, unsigned channels,
      float *buf, size_t cap)
{
   size_t total = 0;

   for (;;)
   {
      float  tmp[512 * 8];
      size_t got = 0;

      audio_transfer_read_f32(h, type, tmp, 512, &got);
      if (!got)
         break;
      if (buf && total + got * channels <= cap)
         memcpy(buf + total, tmp, got * channels * sizeof(float));
      total += got * channels;
   }

   return total / channels;
}

/* The contract the mixer's repeat path depends on: a stream that has
 * been played out and seeked back to zero plays out again, identically.
 * A decoder that reports a successful seek and then hands out nothing
 * is what turns the mixer's loop into a spin. */
static int check_seek_replays(void *buf, size_t size,
      enum audio_type_enum type, const char *what)
{
   void    *h;
   float   *a, *b;
   size_t   first, second;
   size_t   cap    = 1u << 20;
   int      ret    = 1;
   unsigned ch     = 0;
   unsigned rate   = 0;
   uint64_t frames = 0;

   if (!(h = audio_transfer_new(type)))
   {
      printf("  %s: audio_transfer_new failed\n", what);
      return 0;
   }
   audio_transfer_set_buffer_ptr(h, type, buf, size);
#ifdef HAVE_RLPCM
   /* Raw samples carry no shape, so whoever starts the arm supplies
    * one - the mixer does it for a sound it loads, and here this does
    * it for the arm on its own. */
   if (type == AUDIO_TYPE_LPCM)
   {
      rlpcm_format_t *fmt = (rlpcm_format_t*)audio_transfer_lpcm_format(h);
      if (fmt)
      {
         fmt->sample_rate = 48000;
         fmt->bits        = 16;
         fmt->channels    = 2;
         fmt->big_endian  = false;
      }
   }
#endif
   if (!audio_transfer_start(h, type))
   {
      printf("  %s: audio_transfer_start failed\n", what);
      audio_transfer_free(h, type);
      return 0;
   }

   if (     !audio_transfer_info(h, type, &ch, &rate, &frames)
         || ch == 0 || ch > 8)
   {
      printf("  %s: audio_transfer_info gave %u channels\n", what, ch);
      audio_transfer_free(h, type);
      return 0;
   }

   a = (float*)malloc(cap * sizeof(float));
   b = (float*)malloc(cap * sizeof(float));
   if (!a || !b)
   {
      free(a);
      free(b);
      audio_transfer_free(h, type);
      return 0;
   }

   first = drain(h, type, ch, a, cap);
   if (!first)
   {
      printf("  %s: nothing decoded on the first pass\n", what);
      ret = 0;
   }
   else if (!audio_transfer_seek(h, type, 0))
   {
      printf("  %s: seek to 0 failed\n", what);
      ret = 0;
   }
   else
   {
      second = drain(h, type, ch, b, cap);

      if (!second)
      {
         printf("  %s: the repeat yielded nothing - "
                "the mixer would spin here\n", what);
         ret = 0;
      }
      else if (second != first)
      {
         printf("  %s: the repeat is %lu frames against %lu\n", what,
               (unsigned long)second, (unsigned long)first);
         ret = 0;
      }
      else if (first * ch <= cap
            && memcmp(a, b, first * ch * sizeof(float)))
      {
         printf("  %s: the repeat is not the same audio\n", what);
         ret = 0;
      }
      else
         printf("  %s: %lu frames, replayed byte-exact\n", what,
               (unsigned long)first);
   }

   free(a);
   free(b);
   audio_transfer_free(h, type);
   return ret;
}

/* The mixer takes ownership of the buffer it is handed and frees it in
 * audio_mixer_destroy, so every sound gets its own copy and the
 * originals stay ours. */
static void *dup_bytes(const void *src, size_t size)
{
   void *d = malloc(size);
   if (d)
      memcpy(d, src, size);
   return d;
}

/* ------------------------------------------------------------------ */

/* Run a repeating voice through the mixer for longer than the sound
 * lasts.  Returns 0 only on a wrong answer; a spin never returns at
 * all and is the watchdog's to report. */
/* Set from the mixer's own callback so the sound is not destroyed
 * while a voice still points into its bytes: a voice that ended by
 * itself must not be stopped again, and one that did not must not be
 * left running. */
static int voice_ended;

static void voice_stopped(audio_mixer_sound_t *sound, unsigned reason)
{
   (void)sound;
   if (     reason == AUDIO_MIXER_SOUND_FINISHED
         || reason == AUDIO_MIXER_SOUND_STOPPED)
      voice_ended = 1;
}

static int mix_repeating(audio_mixer_sound_t *sound, int s16,
      int expect_audio, const char *what)
{
   audio_mixer_voice_t *voice;
   float                out[MIX_SAMPLES];
   int16_t              out16[MIX_SAMPLES];
   int                  i;
   int                  nonzero = 0;

   voice_ended = 0;

   voice = s16
      ? audio_mixer_play_s16(sound, true, 0x10000, NULL,
            RESAMPLER_QUALITY_DONTCARE, voice_stopped)
      : audio_mixer_play(sound, true, 1.0f, NULL,
            RESAMPLER_QUALITY_DONTCARE, voice_stopped);

   if (!voice)
   {
      printf("  %s: the voice would not play\n", what);
      return 0;
   }

   for (i = 0; i < MIX_CALLS; i++)
   {
      int k;

      if (s16)
      {
         memset(out16, 0, sizeof(out16));
         audio_mixer_mix_s16(out16, MIX_FRAMES, 0x10000, false);
      }
      else
      {
         memset(out, 0, sizeof(out));
         audio_mixer_mix(out, MIX_FRAMES, 1.0f, false);
      }

      /* Only the last call is judged: what matters is whether the
       * voice is still alive after every loop point it has crossed,
       * not whether it was alive at the start. */
      if (i + 1 == MIX_CALLS)
         for (k = 0; k < MIX_SAMPLES; k++)
            if (s16 ? (out16[k] != 0) : (out[k] != 0.0f))
            {
               nonzero = 1;
               break;
            }
      if (expect_audio && !voice_ended)
      {
         size_t frames = 0;
         unsigned rate = 0;
         if (!audio_mixer_voice_clock(voice, &frames, &rate, NULL)
               || frames != (size_t)(i + 1) * MIX_FRAMES || rate != MIX_RATE)
         {
            printf("  %s: clock counted %lu frames at %u Hz after %d blocks\n",
                  what, (unsigned long)frames, rate, i + 1);
            audio_mixer_stop(voice);
            return 0;
         }
      }
   }

   if (!voice_ended)
      audio_mixer_stop(voice);

   if (expect_audio && !nonzero)
   {
      printf("  %s: the voice went silent before the run ended\n", what);
      return 0;
   }
   if (!expect_audio && nonzero)
   {
      printf("  %s: a stream with no audio in it produced some\n", what);
      return 0;
   }

   printf("  %s: %d mixing calls, no spin%s\n", what, MIX_CALLS,
         expect_audio ? ", still audible" : "");
   return 1;
}

#ifdef HAVE_RLPCM
/* Mix a voice for some calls and report the furthest its decoder got. */
static size_t feed_run(audio_mixer_voice_t *voice, int calls)
{
   float  out[MIX_SAMPLES];
   size_t top = 0;
   int    i;
   for (i = 0; i < calls; i++)
   {
      size_t at;
      memset(out, 0, sizeof(out));
      audio_mixer_mix(out, MIX_FRAMES, 1.0f, false);
      at = audio_mixer_voice_buffer_tell(voice);
      if (at > top)
         top = at;
   }
   return top;
}

/* The windowed feeder's two calls, which take no lock: the position is
 * the one the mix published, and a bound is applied by the mix before
 * its next decode - unless the decoder has rewound since the position
 * the bound was worked out from, in which case the bytes it promises
 * may be gone and it is dropped. */
static int check_feed_bound(const uint8_t *lpcm, size_t len)
{
   const size_t b0 = len / 6, b1 = len / 2;
   audio_mixer_sound_t *snd = audio_mixer_load_lpcm(dup_bytes(lpcm, len), len);
   audio_mixer_voice_t *voice;
   size_t top, serial = 0, next_serial = 0;
   int ok = 1;

   if (!snd)
      return 0;
   if (!(voice = audio_mixer_play(snd, true, 1.0f, NULL,
               RESAMPLER_QUALITY_DONTCARE, NULL)))
   {
      audio_mixer_destroy(snd);
      return 0;
   }

   if (!audio_mixer_voice_clock(voice, NULL, NULL, &serial))
      ok = 0;

   /* a bound set with no position read stands on its own, across the
    * loops this run makes */
   audio_mixer_voice_set_avail(voice, b0);
   top = feed_run(voice, 60);
   if (top == 0 || top > b0)
   {
      printf("  the decoder reached %u under a bound of %u\n",
            (unsigned)top, (unsigned)b0);
      ok = 0;
   }

   /* a bound for the position just read: taken */
   (void)audio_mixer_voice_buffer_tell(voice);
   audio_mixer_voice_set_avail(voice, b1);
   top = feed_run(voice, 120);
   if (top <= b0 || top > b1)
   {
      printf("  a raised bound of %u left the decoder at %u\n",
            (unsigned)b1, (unsigned)top);
      ok = 0;
   }

   /* the voice loops after a position is read: a bound still worked
    * out from that position is dropped */
   (void)audio_mixer_voice_buffer_tell(voice);
   {
      float out[MIX_SAMPLES];
      int   i;
      for (i = 0; i < 120; i++)
      {
         memset(out, 0, sizeof(out));
         audio_mixer_mix(out, MIX_FRAMES, 1.0f, false);
      }
   }
   audio_mixer_voice_set_avail(voice, len);
   top = feed_run(voice, 240);
   if (top > b1)
   {
      printf("  a bound from before the loop was applied after it (%u)\n",
            (unsigned)top);
      ok = 0;
   }

   /* read again, set again: taken */
   (void)audio_mixer_voice_buffer_tell(voice);
   audio_mixer_voice_set_avail(voice, len);
   top = feed_run(voice, 240);
   if (top <= b1)
   {
      printf("  a fresh bound after the loop was not applied (%u)\n",
            (unsigned)top);
      ok = 0;
   }
   audio_mixer_stop(voice);
   audio_mixer_destroy(snd);
   snd = audio_mixer_load_lpcm(dup_bytes(lpcm, len), len);
   if (!snd)
      return 0;
   voice = audio_mixer_play(snd, true, 1.0f, NULL,
         RESAMPLER_QUALITY_DONTCARE, NULL);
   if (!voice)
   {
      audio_mixer_destroy(snd);
      return 0;
   }
   if (!audio_mixer_voice_clock(voice, NULL, NULL, &next_serial)
         || !next_serial || next_serial == serial)
      ok = 0;
   audio_mixer_voice_set_avail_bound(voice, b0, next_serial);
   top = feed_run(voice, 60);
   if (!top || top > b0)
      ok = 0;
   audio_mixer_voice_set_avail_bound(voice, b1, serial);
   top = feed_run(voice, 60);
   if (!top || top > b0)
   {
      printf("  a stale play bound reached %u (initial bound %u)\n",
            (unsigned)top, (unsigned)b0);
      ok = 0;
   }
   (void)audio_mixer_voice_buffer_tell(voice);
   audio_mixer_voice_set_avail_bound(voice, b1, next_serial);
   top = feed_run(voice, 120);
   if (top <= b0 || top > b1)
      ok = 0;
   audio_mixer_stop(voice);
   audio_mixer_destroy(snd);
   if (ok)
      printf("  bounds applied by the mix, stale loop/play bounds dropped\n");
   return ok;
}
#endif

/* ------------------------------------------------------------------ */

/* The mix summed over audio in place of a copy of it: the sample for
 * sample the same as copying it across first, whether the voice runs to
 * the end of the mix, ends inside it, or there is none. */
static int check_mix_over(void)
{
   enum { FRAMES = 64, SAMPLES = 128 };
   static int16_t base[SAMPLES], copied[SAMPLES], over[SAMPLES];
   size_t size = 0;
   unsigned char *wav;
   audio_mixer_sound_t *snd;
   audio_mixer_voice_t *voice, *muted;
   unsigned k, lens[3];
   int bad = 0, c;

   for (k = 0; k < SAMPLES; k++)
      base[k] = (int16_t)(k * 311 - 12000);
   /* no voice */
   audio_mixer_mix_s16_over(over, base, FRAMES, 0x10000, false);
   bad += memcmp(over, base, sizeof(base)) != 0;

   lens[0] = 400; lens[1] = 20; lens[2] = 7;
   for (c = 0; c < 6; c++)
   {
      if (!(wav = make_wav(lens[c % 3], MIX_RATE, &size)))
         return 1;
      if (!(snd = audio_mixer_load_wav(wav, size, NULL,
                  RESAMPLER_QUALITY_DONTCARE, true)))
         return 1;
      free(wav);
      voice = audio_mixer_play_s16(snd, false, 0x10000, NULL,
            RESAMPLER_QUALITY_DONTCARE, NULL);
      memcpy(copied, base, sizeof(base));
      audio_mixer_mix_s16(copied, FRAMES, 0x10000, false);
      audio_mixer_stop(voice);
      /* A silent first voice must leave the game audio for the next. */
      muted = NULL;
      if (c >= 3)
      {
         muted = audio_mixer_play_s16(snd, false, 0, NULL,
               RESAMPLER_QUALITY_DONTCARE, NULL);
         if (!muted)
            bad++;
      }
      voice = audio_mixer_play_s16(snd, false, 0x10000, NULL,
            RESAMPLER_QUALITY_DONTCARE, NULL);
      audio_mixer_mix_s16_over(over, base, FRAMES, 0x10000, false);
      bad += memcmp(over, copied, sizeof(over)) != 0;
      audio_mixer_stop(voice);
      if (muted)
         audio_mixer_stop(muted);
      audio_mixer_destroy(snd);
   }
   if (bad)
      printf("FAIL  mix over audio differs from mix over a copy: %d\n", bad);
   else
      printf("ok    mix over audio matches a copy, voice or none\n");
   return bad != 0;
}



#define PCM_SUM_FRAMES 700
struct pcm_sum { const int16_t *pcm; size_t done; };

static size_t pcm_sum_begin(void *user, const int16_t **pcm, size_t frames,
      unsigned rate)
{
   struct pcm_sum *p = (struct pcm_sum*)user;
   (void)rate;
   *pcm = p->pcm + p->done * 2;
   return frames < PCM_SUM_FRAMES - p->done ? frames : PCM_SUM_FRAMES - p->done;
}

static void pcm_sum_end(void *user, size_t frames)
{
   ((struct pcm_sum*)user)->done += frames;
}

static size_t pcm_fixture_begin(void *user, const int16_t **pcm,
      size_t frames, unsigned rate)
{
   pcm_fixture_t *p = (pcm_fixture_t*)user;
   if (rate != MIX_RATE || p->lent) return 0;
   if (frames > p->available - p->position) frames = p->available - p->position;
   if (frames > 2) frames = 2; /* Deliberately short ring spans. */
   *pcm = p->samples + 2 * p->position;
   if (frames) { p->lent = true; p->lends++; }
   return frames;
}
static void pcm_fixture_end(void *user, size_t frames)
{
   pcm_fixture_t *p = (pcm_fixture_t*)user;
   if (p->lent) p->commits++;
   p->lent = false;
   p->position += frames;
}
static void pcm_fixture_release(void *user)
{ ((pcm_fixture_t*)user)->releases++; }

#ifdef AUDIO_MIX_HAVE_SSE2
static int check_gain_kernel(size_t (*kernel)(int16_t *, const int16_t *,
         const int16_t *, size_t, int32_t), bool masked)
{
   static const int32_t gains[] = { INT32_MIN, -98304, -1, 0, 32768,
      65535, 65537, 260904, INT32_MAX };
   int16_t pcm[66], base[66], out[66];
   unsigned g, i, mode, n;
   for (n = 0; n <= 66; n++)
      for (g = 0; g < sizeof(gains) / sizeof(gains[0]); g++)
         for (mode = 0; mode < 2; mode++)
         {
            for (i = 0; i < 66; i++)
            {
               pcm[i] = (int16_t)((int)(i * 997) - 32768);
               base[i] = (int16_t)(16000 - (int)i * 733);
               out[i] = mode ? base[i] : pcm[i];
            }
            if (kernel(out, mode ? out : NULL, mode ? pcm : out, n, gains[g])
                  != (masked ? n : n & ~7u))
               return 1;
            for (i = 0; i < 66; i++)
            {
               int64_t product = (int64_t)pcm[i] * gains[g];
               int64_t v = product < 0 ? -((-product + 32768) >> 16)
                                       : ((product + 32768) >> 16);
               if (mode)
                  v += base[i];
               if (i >= (masked ? n : n & ~7u))
                  v = mode ? base[i] : pcm[i];
               if (out[i] != (v > 32767 ? 32767 : v < -32768 ? -32768 : v))
               {
                  printf("FAIL SIMD gain %d mode %u sample %u\n", gains[g], mode, i);
                  return 1;
               }
            }
         }
   return 0;
}
#endif

/* Use exactly representable inputs and gains so fused and separate
 * multiply-adds have the same reference. Leave guards on both sides. */
static int check_float_mix(const char *name,
      void (*volume)(float *, const float *, float, size_t),
      void (*widen)(float *, const int16_t *, float, size_t))
{
   static const float gains[] = { 1.0f, 0.0f, -0.75f, 1.5f };
   int16_t pcm[132];
   float in[132], out[132];
   unsigned i, n, g;
   for (i = 0; i < 132; i++)
   {
      pcm[i] = (int16_t)((int)(i * 991 % 65536) - 32768);
      in[i] = pcm[i] / 32768.0f;
   }
   for (g = 0; g < sizeof(gains) / sizeof(gains[0]); g++)
      for (n = 0; n <= 130; n++)
      {
         for (i = 0; i < 132; i++)
            out[i] = 0.25f;
         if (volume)
            volume(out + 1, in + 1, gains[g], n);
         else
            widen(out + 1, pcm + 1, gains[g] / 32768.0f, n);
         for (i = 0; i < 132; i++)
         {
            float expected = 0.25f;
            if (i && i <= n)
               expected += in[i] * gains[g];
            if (out[i] != expected)
            {
               printf("FAIL %s gain %g length %u sample %u\n",
                     name, gains[g], n, i);
               return 1;
            }
         }
      }
   return 0;
}

static void pcm_fixture_observe(void *user, const void *pcm,
      size_t frames, bool floating)
{
   pcm_fixture_t *p = (pcm_fixture_t*)user;
   if (p->lent && !floating && pcm == p->samples + 2 * p->position)
      p->observed += frames;
}

static int check_pcm_starvation_over(void)
{
   pcm_fixture_t p[2];
   audio_mixer_sound_t *sound[2] = {NULL, NULL};
   audio_mixer_voice_t *voice[2] = {NULL, NULL};
   int16_t base[8], out[8];
   unsigned i, pass;
   int bad = 0;
   memset(p, 0, sizeof(p));
   for (i = 0; i < 2; i++)
   {
      sound[i] = audio_mixer_load_pcm_source(&p[i], pcm_fixture_begin,
            pcm_fixture_end, pcm_fixture_release);
      if (sound[i])
         voice[i] = audio_mixer_play_s16(sound[i], false, 0x10000, NULL,
               RESAMPLER_QUALITY_DONTCARE, NULL);
      if (!voice[i])
      {
         bad = 1;
         goto cleanup;
      }
   }
   for (i = 0; i < 16; i++)
   {
      p[0].samples[i] = 100;
      p[1].samples[i] = 20;
   }
   p[1].available = 8;
   /* First voice starves immediately, then after three frames. */
   for (pass = 0; pass < 2; pass++)
   {
      p[0].available = pass * 3;
      for (i = 0; i < 8; i++)
         base[i] = (int16_t)i;
      memset(out, 0, sizeof(out));
      audio_mixer_mix_s16_over(out, base, 4, 0, false);
      for (i = 0; i < 8; i++)
         bad += base[i] != (int)i ||
               out[i] != (int)i + 20 + (pass && i < 6 ? 100 : 0);
   }
   bad += p[0].position != 3 || p[1].position != 8;
cleanup:
   for (i = 0; i < 2; i++)
   {
      if (voice[i]) audio_mixer_stop(voice[i]);
      if (sound[i]) audio_mixer_destroy(sound[i]);
   }
   printf("%s borrowed base with a starved first PCM voice\n", bad ? "FAIL" : "ok");
   return bad != 0;
}

static int check_pcm_source(void)
{
   unsigned mode, i;
   int bad = 0;
   for (mode = 0; mode < 6; mode++)
   {
      bool s16 = mode > 0 && mode < 5;
      pcm_fixture_t p;
      audio_mixer_observer_t observer = {0};
      audio_mixer_sound_t *sound;
      audio_mixer_voice_t *voice;
      float floating[16];
      int16_t fixed[16], base[16];
      memset(&p, 0, sizeof(p));
      memset(floating, 0, sizeof(floating));
      memset(fixed, 0, sizeof(fixed));
      for (i = 0; i < 16; i++)
      { p.samples[i] = i & 1 ? -2048 : 1024; base[i] = 100; }
      sound = audio_mixer_load_pcm_source(&p, pcm_fixture_begin,
            pcm_fixture_end, pcm_fixture_release);
      if (!sound) return 1;
      if (mode >= 2)
      {
         observer.user = &p;
         observer.samples = pcm_fixture_observe;
      }
      audio_mixer_sound_set_observer(sound, mode >= 2 ? &observer : NULL);
      bad += p.releases != 0;
      voice = s16 ? audio_mixer_play_s16(sound, false, 0x8000, NULL,
            RESAMPLER_QUALITY_DONTCARE, NULL)
         : audio_mixer_play(sound, false, 0.5f, NULL,
               RESAMPLER_QUALITY_DONTCARE, NULL);
      if (!voice) { audio_mixer_destroy(sound); return 1; }
      if (s16) audio_mixer_mix_s16(fixed, 8, 0x10000, false);
      else audio_mixer_mix(floating, 8, 1.0f, false);
      bad += p.position != 0; /* Starvation must retain the voice. */
      p.available = 8;
      audio_mixer_voice_set_paused(voice, true);
      if (s16) audio_mixer_mix_s16(fixed, 8, 0x10000, false);
      else audio_mixer_mix(floating, 8, 1.0f, false);
      bad += p.position != 0;
      audio_mixer_voice_set_paused(voice, false);
      if (mode == 5)
      {
         for (i = 0; i < 16; i++)
            floating[i] = -0.0f;
         audio_mixer_mix_unclipped(floating, 8, 0.0f, true);
         bad += p.observed != 8;
      }
      else if (mode >= 3)
      {
         /* A zero override leaves both buffers intact. With override
          * disabled the same argument must use the voice's half gain. */
         for (i = 0; i < 16; i++)
         {
            fixed[i] = 1234;
            floating[i] = 0.25f;
         }
         audio_mixer_mix_s16_into_float(floating, 8, 0, mode == 3);
         bad += p.observed != 8;
      }
      else if (mode == 2)
      {
         audio_mixer_mix_s16_over(fixed, base, 8, 0, true);
         bad += p.observed != 8;
      }
      else if (mode) audio_mixer_mix_s16_over(fixed, base, 8, 0x10000, false);
      else audio_mixer_mix(floating, 8, 1.0f, false);
      for (i = 0; i < 16; i++)
         if (mode == 5)
         {
            float untouched = -0.0f;
            bad += memcmp(&floating[i], &untouched, sizeof(float)) != 0;
         }
         else if (mode == 3)
            bad += fixed[i] != 1234 || floating[i] != 0.25f;
         else if (mode == 4)
            bad += floating[i] != 0.25f + (i & 1 ? -0.03125f : 0.015625f);
         else if (mode == 2) bad += fixed[i] != base[i];
         else if (mode) bad += fixed[i] != (i & 1 ? -924 : 612);
         else bad += fabs(floating[i] - (i & 1 ? -0.03125f : 0.015625f)) > 0.000001f;
      bad += p.position != 8 || p.lent || p.lends != 4 || p.commits != 4;
      audio_mixer_stop(voice);
      bad += p.releases != 0;
      audio_mixer_destroy(sound);
      bad += p.releases != 1;
   }
   {
      /* Int16 voices on a float mix: what leaves full scale between two
       * voices is still there for the third, and only the whole is
       * clipped. Unity, a fraction and a boost, each to the last bit. */
      static int16_t wave[3][2 * PCM_SUM_FRAMES];
      static float mix[2 * PCM_SUM_FRAMES];
      static const int32_t gain[3] = { 0x10000, 0x8000, 0x20000 };
      audio_mixer_sound_t *sum[3];
      audio_mixer_voice_t *sv[3];
      struct pcm_sum src[3];
      unsigned v;
      for (v = 0; v < 3; v++)
      {
         for (i = 0; i < 2 * PCM_SUM_FRAMES; i++)
            wave[v][i] = v == 0 ? 32767 : v == 1 ? 30000 : (int16_t)(-9000 - (int)i);
         src[v].pcm  = wave[v];
         src[v].done = 0;
         sum[v] = audio_mixer_load_pcm_source(&src[v], pcm_sum_begin,
               pcm_sum_end, NULL);
         sv[v]  = sum[v] ? audio_mixer_play_s16(sum[v], false, gain[v], NULL,
               RESAMPLER_QUALITY_DONTCARE, NULL) : NULL;
         if (!sv[v])
            return 1;
      }
      for (i = 0; i < 2 * PCM_SUM_FRAMES; i++)
         mix[i] = 0.5f;
      audio_mixer_mix_s16_into_float(mix, PCM_SUM_FRAMES, 0x10000, false);
      for (i = 0; i < 2 * PCM_SUM_FRAMES; i++)
         bad += mix[i] != 0.5f + (32767 + 15000 + 2 * (-9000 - (int)i)) / 32768.0f;
      for (v = 0; v < 3; v++)
      {
         audio_mixer_stop(sv[v]);
         audio_mixer_destroy(sum[v]);
      }
   }
   printf("%s live PCM lends, starvation, pause, float and s16 mixing\n", bad ? "FAIL" : "ok");
   return bad != 0;
}

/* An idle mixer still clips game samples. Exercise an unaligned span,
 * a scalar tail and bit patterns that must pass through unchanged. */
static int check_float_clip(void)
{
   static const uint32_t input[] = {
      0x40000000, 0x80000000, 0x00000001, 0x80000001, 0x7fc12345,
      0x7f800000, 0xff800000, 0x3f800000, 0xbf800000, 0xbf800001,
      0x7fa12345, 0xc0000000
   };
   static const uint32_t expected[] = {
      0x40000000, 0x80000000, 0x00000001, 0x80000001, 0x7fc12345,
      0x3f800000, 0xbf800000, 0x3f800000, 0xbf800000, 0xbf800000,
      0x7fa12345, 0xc0000000
   };
   float samples[sizeof(input) / sizeof(input[0])];
   memcpy(samples, input, sizeof(input));
   audio_mixer_mix(samples + 1, 5, 1.0f, false);
   if (memcmp(samples, expected, sizeof(expected)) == 0)
      return 0;
   puts("float clipping changed sample bits or exceeded the span");
   return 1;
}

int main(void)
{
   unsigned char       *wav      = NULL;
   unsigned char       *wav_short= NULL;
   unsigned char       *wav_empty= NULL;
   size_t               wav_size, wav_short_size, wav_empty_size;
   audio_mixer_sound_t *snd;
   int                  fails    = 0;

#ifdef HAVE_WATCHDOG
   signal(SIGALRM, watchdog_fired);
   alarm(WATCHDOG_SECS);
#endif

   /* Half a second at the mixing rate: several mixing buffers long,
    * so it loops a handful of times over the run rather than once. */
   wav       = make_wav(MIX_RATE / 2, MIX_RATE, &wav_size);
   /* Shorter than one mixing buffer, so it wraps repeatedly inside a
    * single call to the mixer. */
   wav_short = make_wav(200,          MIX_RATE, &wav_short_size);
   /* No audio at all. */
   wav_empty = make_wav(0,            MIX_RATE, &wav_empty_size);

   if (!wav || !wav_short || !wav_empty)
   {
      printf("out of memory\n");
      return 1;
   }

   audio_mixer_init(MIX_RATE);
   fails += check_float_clip();
   fails += check_pcm_source();
   fails += check_pcm_starvation_over();
#ifdef AUDIO_MIX_HAVE_SSE2
   fails += check_gain_kernel(audio_mix_gain_s16_SSE2, false);
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
   if (cpu_features_get() & RETRO_SIMD_AVX2)
      fails += check_gain_kernel(audio_mix_gain_s16_AVX2, false);
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
   if (cpu_features_get() & RETRO_SIMD_AVX512)
      fails += check_gain_kernel(audio_mix_gain_s16_AVX512, true);
#endif
#endif
#endif
   fails += check_float_mix("baseline volume", audio_mix_volume, NULL);
#ifdef AUDIO_MIX_HAVE_AVX_TARGET
   if (cpu_features_get() & RETRO_SIMD_AVX)
   {
      fails += check_float_mix("AVX volume", audio_mix_volume_AVX, NULL);
      fails += check_float_mix("AVX PCM", NULL, audio_mix_s16_to_float_AVX);
   }
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
   if (cpu_features_get() & RETRO_SIMD_AVX2)
      fails += check_float_mix("AVX2 PCM", NULL, audio_mix_s16_to_float_AVX2);
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
   if (cpu_features_get() & RETRO_SIMD_AVX512)
   {
      fails += check_float_mix("AVX512 volume", audio_mix_volume_AVX512, NULL);
      fails += check_float_mix("AVX512 PCM", NULL, audio_mix_s16_to_float_AVX512);
   }
#endif
#endif
#endif

   current_case = "mix over audio";
   fails += check_mix_over();

   printf("1. audio_transfer: a WAV stream replays after a seek to 0\n");
   current_case = "case 1 (WAV seek contract)";
   if (!check_seek_replays(wav, wav_size, AUDIO_TYPE_WAV, "wav"))
      fails++;

   printf("2. audio_transfer: an Ogg Vorbis stream replays after a seek to 0\n");
   current_case = "case 2 (Vorbis seek contract)";
   if (!check_seek_replays((void*)ogg_fixture, sizeof(ogg_fixture),
            AUDIO_TYPE_VORBIS, "ogg"))
      fails++;

   printf("3. audio_mixer: a repeating Ogg voice keeps playing past its loop point\n");
   current_case = "case 3 (mixer repeat, float)";
   if (!(snd = audio_mixer_load_ogg(
               dup_bytes(ogg_fixture, sizeof(ogg_fixture)),
               OGG_FIXTURE_SIZE)))
   {
      printf("  the fixture would not load\n");
      fails++;
   }
   else
   {
      if (!mix_repeating(snd, 0, 1, "float"))
         fails++;
      audio_mixer_destroy(snd);
   }

   current_case = "case 3 (mixer repeat, int16)";
   if (!(snd = audio_mixer_load_ogg(
               dup_bytes(ogg_fixture, sizeof(ogg_fixture)),
               OGG_FIXTURE_SIZE)))
   {
      printf("  the fixture would not load\n");
      fails++;
   }
   else
   {
      if (!mix_repeating(snd, 1, 1, "int16"))
         fails++;
      audio_mixer_destroy(snd);
   }

#ifdef HAVE_RAC3
   /* The AC-3 arm and the mixer's AC-3 sound type, on a fixture made
    * here with the encoder: ten 5.1 frames of tones, folded to stereo
    * by the mixer. The same seek and repeat contracts as Vorbis. */
   {
      static float in[1536 * 6];
      uint8_t *ac3 = (uint8_t*)malloc(4096 * 10);
      size_t ac3_len = 0; unsigned f, i, c;
      rac3_encoder_t *enc = rac3_encoder_new(48000, 0x60Fu, 448);
      for (f = 0; f < 10 && enc; f++)
      {
         for (i = 0; i < 1536; i++)
            for (c = 0; c < 6; c++)
               in[i * 6 + c] = 0.3f * (float)sin(2.0 * 3.14159265 * (220.0 * (c + 1)) * (double)(f * 1536 + i) / 48000.0);
         ac3_len += rac3_encode_frame(enc, in, ac3 + ac3_len, 4096 * 10 - ac3_len);
      }
      rac3_encoder_free(enc);
      printf("3b. audio_transfer: an AC-3 stream replays after a seek to 0\n");
      current_case = "case 3b (AC-3 seek contract)";
      if (!ac3_len || !check_seek_replays(ac3, ac3_len, AUDIO_TYPE_AC3, "ac3"))
         fails++;
      printf("3c. audio_mixer: a repeating AC-3 voice keeps playing past its loop point\n");
      current_case = "case 3c (mixer repeat, AC-3 float)";
      if (!(snd = audio_mixer_load_ac3(dup_bytes(ac3, ac3_len), ac3_len)))
      {
         printf("  the fixture would not load\n");
         fails++;
      }
      else
      {
         if (!mix_repeating(snd, 0, 1, "AC-3 float"))
            fails++;
         audio_mixer_destroy(snd);
      }
      current_case = "case 3c (mixer repeat, AC-3 int16)";
      if (!(snd = audio_mixer_load_ac3(dup_bytes(ac3, ac3_len), ac3_len)))
      {
         printf("  the fixture would not load\n");
         fails++;
      }
      else
      {
         if (!mix_repeating(snd, 1, 1, "AC-3 int16"))
            fails++;
         audio_mixer_destroy(snd);
      }
      free(ac3);
   }
#endif

#ifdef HAVE_RLPCM
   /* Linear PCM through the same two contracts. The fixture is raw
    * 16-bit stereo with no header, which is what the mixer's default
    * shape is for, and it is the one arm whose seek is exact - so a
    * replay after a seek to 0 has to be the same samples, not merely
    * the same length. */
   {
      size_t   lpcm_frames = 4800;
      size_t   lpcm_len    = lpcm_frames * 4;
      uint8_t *lpcm        = (uint8_t*)malloc(lpcm_len);
      size_t   i;
      for (i = 0; i < lpcm_frames; i++)
      {
         int v = (int)(10000.0 * sin(2.0 * 3.14159265 * 440.0 * (double)i / 48000.0));
         lpcm[i * 4 + 0] = (uint8_t)(v & 0xFF);
         lpcm[i * 4 + 1] = (uint8_t)((v >> 8) & 0xFF);
         lpcm[i * 4 + 2] = (uint8_t)(v & 0xFF);
         lpcm[i * 4 + 3] = (uint8_t)((v >> 8) & 0xFF);
      }
      printf("3d. audio_transfer: an LPCM stream replays after a seek to 0\n");
      current_case = "case 3d (LPCM seek contract)";
      if (!check_seek_replays(lpcm, lpcm_len, AUDIO_TYPE_LPCM, "lpcm"))
         fails++;
      printf("3e. audio_mixer: a repeating LPCM voice keeps playing past its loop point\n");
      current_case = "case 3e (mixer repeat, LPCM float)";
      if (!(snd = audio_mixer_load_lpcm(dup_bytes(lpcm, lpcm_len), lpcm_len)))
      {
         printf("  the fixture would not load\n");
         fails++;
      }
      else
      {
         if (!mix_repeating(snd, 0, 1, "LPCM float"))
            fails++;
         audio_mixer_destroy(snd);
      }
      current_case = "case 3e (mixer repeat, LPCM int16)";
      if (!(snd = audio_mixer_load_lpcm(dup_bytes(lpcm, lpcm_len), lpcm_len)))
      {
         printf("  the fixture would not load\n");
         fails++;
      }
      else
      {
         if (!mix_repeating(snd, 1, 1, "LPCM int16"))
            fails++;
         audio_mixer_destroy(snd);
      }
      free(lpcm);
   }
   {
      size_t   feed_len = 96000 * 4;
      uint8_t *feed     = (uint8_t*)malloc(feed_len);
      size_t   i;
      for (i = 0; i < feed_len; i++)
         feed[i] = (uint8_t)(i * 7 + 1);
      printf("3f. audio_mixer: a windowed feeder's position and bound, without the lock\n");
      current_case = "case 3f (feeder position and bound)";
      if (!check_feed_bound(feed, feed_len))
         fails++;
      free(feed);
   }
#endif

   printf("4. audio_mixer: a stream with no audio in it never becomes a voice\n");
   current_case = "case 4 (empty stream)";
   if (!(snd = audio_mixer_load_wav_stream(
               dup_bytes(wav_empty, wav_empty_size),
               (int32_t)wav_empty_size)))
      printf("  empty: refused at load\n");
   else
   {
      audio_mixer_voice_t *v;

      voice_ended = 0;
      v = audio_mixer_play(snd, true, 1.0f, NULL,
            RESAMPLER_QUALITY_DONTCARE, voice_stopped);

      if (v)
      {
         /* It played, so the repeat path is reachable with nothing to
          * hand out and the guard is what has to end it.  Bounded by
          * the watchdog either way. */
         printf("  empty: playing; the repeat has nothing to hand out\n");
         if (!voice_ended)
            audio_mixer_stop(v);
         if (!mix_repeating(snd, 0, 0, "empty"))
            fails++;
      }
      else
         printf("  empty: refused at play\n");

      audio_mixer_destroy(snd);
   }

   printf("5. audio_mixer: a sound shorter than one mixing buffer is not cut off\n");
   current_case = "case 5 (short sound liveness)";
   if (!(snd = audio_mixer_load_wav_stream(
               dup_bytes(wav_short, wav_short_size),
               (int32_t)wav_short_size)))
   {
      printf("  the short WAV would not load\n");
      fails++;
   }
   else
   {
      if (!mix_repeating(snd, 0, 1, "short"))
         fails++;
      audio_mixer_destroy(snd);
   }

   audio_mixer_done();
   free(wav);
   free(wav_short);
   free(wav_empty);

   if (fails)
   {
      printf("\nFAIL: %d case(s)\n", fails);
      return 1;
   }

   printf("\nOK\n");
   return 0;
}
