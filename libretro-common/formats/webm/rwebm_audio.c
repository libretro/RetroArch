/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rwebm_audio.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
 * LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Decodes the first supported audio track of a WebM file to interleaved
 * s16/f32 PCM, for the animated-thumbnail preview audio feature.
 *
 * Opus (A_OPUS) goes straight through ropus: the CodecPrivate is the
 * OpusHead, packets decode independently, pre-skip is dropped from the
 * start of the stream and DiscardPadding from the end of the packets
 * that carry it.
 *
 * Vorbis (A_VORBIS) lends Matroska packets directly to rvorbis's native
 * packet API. Decoders interleave into the final PCM allocation. WAVE
 * output reserves its header in that allocation before decoding, so no
 * synthesized Ogg stream or second PCM buffer is needed. */

/*
 * What it implements: preview decoding of the first supported WebM
 * audio track to s16/f32, including Opus startup/end trimming and Vorbis
 * borrowed packet decoding.
 *
 * What it does not implement: mixing multiple audio tracks or audio
 * encoding.
 */

#include <stdlib.h>
#include <string.h>

#include <limits.h>
#include <formats/rwebm.h>
#include <formats/rwebm_audio.h>

#ifdef HAVE_ROPUS
#include <formats/ropus.h>
#endif
#ifdef HAVE_RVORBIS
#include <formats/rvorbis.h>
#endif

/* ==================================================================== */
/* Growing PCM accumulator                                              */
/* ==================================================================== */

typedef struct
{
   void    *data;       /* s16 or f32 samples, by elem                  */
   size_t   frames;     /* per-channel                                  */
   size_t   cap_frames; /* allocation size                              */
   size_t   max_frames; /* hard cap from max_ms (0 = none)              */
   unsigned channels;
   size_t   prefix;     /* bytes reserved before PCM, e.g. a WAVE header */
   size_t   elem;       /* sizeof(int16_t) or sizeof(float): selects
                         * the s16 or the float codec pipeline          */
} rwebm_pcm_acc;

static int rwebm_pcm_reserve(rwebm_pcm_acc *a, size_t add_frames)
{
   size_t need, limit, stride;
   if (!a->channels || !a->elem || a->frames > (size_t)-1 - add_frames)
      return 0;
   stride = a->channels * a->elem;
   limit = ((size_t)-1 - a->prefix) / stride;
   need = a->frames + add_frames;
   if (need > limit) return 0;
   if (need <= a->cap_frames) return 1;
   {
      size_t ncap = a->cap_frames ? a->cap_frames : 48000;
      void *nd;
      if (!a->cap_frames && a->max_frames && ncap > a->max_frames) ncap = a->max_frames;
      if (ncap > limit) ncap = need;
      while (ncap < need)
      {
         size_t grow = ncap / 2;
         if (!grow) grow = 1;
         if (grow > limit - ncap) { ncap = need; break; }
         ncap += grow;
      }
      nd = realloc(a->data, a->prefix + ncap * stride);
      if (!nd) return 0;
      a->data = nd; a->cap_frames = ncap;
   }
   return 1;
}

/* byte offset of a frame position in the accumulator */
#define RWEBM_ACC_AT(a, fr) \
   ((uint8_t*)(a)->data + (a)->prefix + (fr) * (a)->channels * (a)->elem)

/* ==================================================================== */
/* Opus                                                                 */
/* ==================================================================== */

#ifdef HAVE_ROPUS
/* Maximum frames one Opus packet can produce: 120 ms at 48 kHz. */
/* The reserve above and the room passed to the decoder are the
 * same number; take it from ropus rather than restating it. */
#define RWEBM_OPUS_MAX_FRAMES ROPUS_MAX_FRAME

/* A packet produces at most ROPUS_MAX_FRAME frames. Cap before the
 * nanoseconds-to-frames multiply: container padding may be INT64_MAX. */
static unsigned rwebm_opus_end_trim(int64_t ns, unsigned frames)
{
   if (ns <= 0) return 0;
   if (ns >= (int64_t)frames * 1000000000 / 48000) return frames;
   return (unsigned)((ns * 48000 + 999999999) / 1000000000);
}

static int rwebm_audio_decode_opus(rwebm_t *m, const rwebm_track *t,
      int track_idx, rwebm_pcm_acc *a, unsigned *rate)
{
   ropus_t *o = ropus_open(t->codec_private, t->codec_private_size);
   size_t   skip;
   rwebm_packet pkt;

   if (!o)
      return 0;

   a->channels = ropus_channels(o);
   *rate       = 48000;
   skip        = ropus_preskip(o);

   while (rwebm_read_packet(m, &pkt) == 1)
   {
      int produced;
      if (pkt.track != track_idx)
         continue;
      if (!rwebm_pcm_reserve(a, RWEBM_OPUS_MAX_FRAMES))
         break;
      /* the two pipelines are genuinely different decoders (s16 is
       * the fixed-point build, f32 the float build), not conversions
       * of one another */
      if (a->elem == sizeof(float))
         produced = ropus_decode_f32(o, pkt.data, pkt.size,
               (float*)RWEBM_ACC_AT(a, a->frames),
               (size_t)RWEBM_OPUS_MAX_FRAMES * a->channels);
      else
         produced = ropus_decode_s16(o, pkt.data, pkt.size,
               (int16_t*)RWEBM_ACC_AT(a, a->frames),
               (size_t)RWEBM_OPUS_MAX_FRAMES * a->channels);
      if (produced < 0)
         break;                    /* malformed packet: keep what we have */
      produced -= (int)rwebm_opus_end_trim(pkt.discard_padding,
            (unsigned)produced);
      if (skip)
      {
         size_t s = ((size_t)produced < skip) ? (size_t)produced : skip;
         size_t keep = (size_t)produced - s;
         /* The decoder still synthesizes the whole packet, but samples
          * beyond a capped preview never need to be compacted. */
         if (a->max_frames && keep > a->max_frames - a->frames)
            keep = a->max_frames - a->frames;
         if (s && keep)
            memmove(RWEBM_ACC_AT(a, a->frames),
                  RWEBM_ACC_AT(a, a->frames + s),
                  keep * a->channels * a->elem);
         produced = (int)keep;
         skip     -= s;
      }
      a->frames += (size_t)produced;
      if (a->max_frames && a->frames >= a->max_frames)
      {
         a->frames = a->max_frames;
         break;
      }
   }
   ropus_close(o);
   return a->frames > 0;
}
#endif /* HAVE_ROPUS */

/* ==================================================================== */
/* Vorbis: borrowed Matroska packets, interleaved into final output      */
/* ==================================================================== */

#ifdef HAVE_RVORBIS
/* Split a Xiph-laced CodecPrivate into its three Vorbis headers. */
static int rwebm_xiph_split(const uint8_t *cp, size_t cps,
      const uint8_t *out[3], size_t out_len[3])
{
   size_t pos = 0, i;
   size_t lens[3];
   if (!cp || cps < 3 || cp[0] != 2)
      return 0;
   pos = 1;
   for (i = 0; i < 2; i++)
   {
      size_t l = 0;
      while (pos < cps && cp[pos] == 255)
      {
         l += 255;
         pos++;
      }
      if (pos >= cps)
         return 0;
      l += cp[pos++];
      lens[i] = l;
   }
   if (pos + lens[0] + lens[1] > cps)
      return 0;
   lens[2]    = cps - pos - lens[0] - lens[1];
   out[0]     = cp + pos;
   out[1]     = out[0] + lens[0];
   out[2]     = out[1] + lens[1];
   out_len[0] = lens[0];
   out_len[1] = lens[1];
   out_len[2] = lens[2];
   return 1;
}

static int rwebm_audio_decode_vorbis(rwebm_t *m, const rwebm_track *t,
      int track_idx, rwebm_pcm_acc *a, unsigned *rate)
{
   const uint8_t *hdr[3];
   size_t hdr_len[3];
   rvorbis *v;
   rvorbis_info info;
   int error = 0;
   if (!rwebm_xiph_split(t->codec_private, t->codec_private_size, hdr, hdr_len)
         || hdr_len[0] > INT_MAX || hdr_len[2] > INT_MAX) return 0;
   v = rvorbis_open_packets(hdr[0], (int)hdr_len[0], hdr[2], (int)hdr_len[2], &error, NULL);
   if (!v) return 0;
   info = rvorbis_get_info(v);
   if (info.channels < 1 || info.channels > 2 || !info.sample_rate)
   { rvorbis_close(v); return 0; }
   a->channels = (unsigned)info.channels;
   *rate = info.sample_rate;
   for (;;)
   {
      rwebm_packet pkt;
      size_t take;
      int got, result = rwebm_read_packet_track(m, track_idx, &pkt);
      if (result == RWEBM_READ_YIELD) continue;
      if (result != 1) break;
      /* Encoded input is borrowed only for this call. The native decoder
       * owns its overlap/pending PCM; read it directly into the accumulator. */
      got = rvorbis_packet_decode(v, pkt.data, pkt.size, a->elem == sizeof(int16_t));
      if (got < 0) break;
      if (!got) continue;
      take = (size_t)got;
      if (a->max_frames && take > a->max_frames - a->frames)
         take = a->max_frames - a->frames;
      if (!rwebm_pcm_reserve(a, take)) break;
      if (a->elem == sizeof(float))
         got = rvorbis_packet_read_float(v, (int)a->channels,
               (float*)RWEBM_ACC_AT(a, a->frames), (int)(take * a->channels));
      else
         got = rvorbis_packet_read_s16(v, (int)a->channels,
               (int16_t*)RWEBM_ACC_AT(a, a->frames), (int)(take * a->channels));
      if (got <= 0) break;
      a->frames += (size_t)got;
      if (a->max_frames && a->frames >= a->max_frames) break;
   }
   rvorbis_close(v);
   return a->frames > 0;
}
#endif /* HAVE_RVORBIS */

/* ==================================================================== */
/* Public entry points                                                  */
/* ==================================================================== */

static int rwebm_audio_decode_any(const void *buf, size_t len,
      size_t avail, int64_t max_ms, size_t elem, size_t prefix, void **pcm,
      size_t *frames, unsigned *rate, unsigned *channels,
      int *need_more)
{
   rwebm_t      *m;
   rwebm_pcm_acc a;
   int           i, ok = 0, track_idx = -1;
   const rwebm_track *t = NULL;

   *pcm = NULL;
   *frames = 0;
   *rate = 0;
   *channels = 0;
   if (need_more)
      *need_more = 0;

   /* Open against the resident prefix (avail == len is the whole
    * buffer).  The segment headers must be resident (need_more
    * reports otherwise); the packet walk stops at the first block
    * past the wall, which the codec loops treat as end-of-input. */
   if (!(m = rwebm_open_memory_avail((const uint8_t*)buf, len, avail,
         need_more)))
      return 0;

   for (i = 0; i < rwebm_num_tracks(m); i++)
   {
      const rwebm_track *c = rwebm_get_track(m, i);
      if (!c || c->type != RWEBM_TRACK_AUDIO)
         continue;
      if (c->codec == RWEBM_CODEC_OPUS || c->codec == RWEBM_CODEC_VORBIS)
      {
         t         = c;
         track_idx = i;
         break;
      }
   }
   if (!t)
      goto out;

   memset(&a, 0, sizeof(a));
   a.elem = elem; a.prefix = prefix;
   if (max_ms > 0)
   {
      unsigned r = (t->codec == RWEBM_CODEC_OPUS)
            ? 48000 : (t->sample_rate ? t->sample_rate : 48000);
      a.max_frames = (size_t)((uint64_t)max_ms * r / 1000);
   }

   switch (t->codec)
   {
#ifdef HAVE_ROPUS
      case RWEBM_CODEC_OPUS:
         ok = rwebm_audio_decode_opus(m, t, track_idx, &a, rate);
         break;
#endif
#ifdef HAVE_RVORBIS
      case RWEBM_CODEC_VORBIS:
         ok = rwebm_audio_decode_vorbis(m, t, track_idx, &a, rate);
         break;
#endif
      default:
         break;
   }

   if (ok)
   {
      *pcm      = a.data;
      *frames   = a.frames;
      *channels = a.channels;
   }
   else
      free(a.data);
out:
   rwebm_close(m);
   return ok;
}

int rwebm_audio_decode(const void *buf, size_t len, int64_t max_ms,
      int16_t **pcm, size_t *frames, unsigned *rate, unsigned *channels)
{
   return rwebm_audio_decode_any(buf, len, len, max_ms, sizeof(int16_t), 0,
         (void**)pcm, frames, rate, channels, NULL);
}

int rwebm_audio_decode_f32(const void *buf, size_t len, int64_t max_ms,
      float **pcm, size_t *frames, unsigned *rate, unsigned *channels)
{
   return rwebm_audio_decode_any(buf, len, len, max_ms, sizeof(float), 0,
         (void**)pcm, frames, rate, channels, NULL);
}

static int rwebm_audio_finish_wav(void *data, size_t frames,
      unsigned rate, unsigned channels, void **wav, size_t *wav_size)
{
   size_t   data_size, total;
   uint8_t *w = (uint8_t*)data;
   uint32_t v32;
   uint16_t v16;

   if (!channels || frames > (UINT32_MAX - 36u) / (channels * sizeof(float))
         || frames > ((size_t)-1 - 44) / (channels * sizeof(float)))
   { free(data); return 0; }
   data_size = frames * channels * sizeof(float);
   total = 44 + data_size;

#define RWEBM_W32(off, val) \
   do { v32 = (uint32_t)(val); memcpy(w + (off), &v32, 4); } while (0)
#define RWEBM_W16(off, val) \
   do { v16 = (uint16_t)(val); memcpy(w + (off), &v16, 2); } while (0)

   /* RIFF/WAVE, IEEE-float 32 (format tag 3). WAV is little-endian by definition; on
    * big-endian hosts both the header fields and the samples are
    * byte-swapped into place. */
   memcpy(w, "RIFF", 4);
   RWEBM_W32(4, 36 + data_size);
   memcpy(w + 8, "WAVEfmt ", 8);
   RWEBM_W32(16, 16);
   RWEBM_W16(20, 3);
   RWEBM_W16(22, channels);
   RWEBM_W32(24, rate);
   RWEBM_W32(28, (uint32_t)rate * channels * 4);
   RWEBM_W16(32, channels * 4);
   RWEBM_W16(34, 32);
   memcpy(w + 36, "data", 4);
   RWEBM_W32(40, data_size);
#if defined(MSB_FIRST)
   {
      size_t k, n = frames * channels;
      const float *pcm = (const float*)(w + 44);
      /* header fields were stored via memcpy of native words: redo them
       * little-endian, then swap the samples */
      static const int off32[] = { 4, 16, 24, 28, 40 };
      static const int off16[] = { 20, 22, 32, 34 };
      size_t oi;
      for (oi = 0; oi < sizeof(off32)/sizeof(off32[0]); oi++)
      {
         uint8_t *q = w + off32[oi], tmp;
         tmp = q[0]; q[0] = q[3]; q[3] = tmp;
         tmp = q[1]; q[1] = q[2]; q[2] = tmp;
      }
      for (oi = 0; oi < sizeof(off16)/sizeof(off16[0]); oi++)
      {
         uint8_t *q = w + off16[oi], tmp;
         tmp = q[0]; q[0] = q[1]; q[1] = tmp;
      }
      for (k = 0; k < n; k++)
      {
         uint32_t s;
         memcpy(&s, &pcm[k], 4);
         w[44 + 4*k]     = (uint8_t)(s & 0xFF);
         w[44 + 4*k + 1] = (uint8_t)((s >> 8) & 0xFF);
         w[44 + 4*k + 2] = (uint8_t)((s >> 16) & 0xFF);
         w[44 + 4*k + 3] = (uint8_t)(s >> 24);
      }
   }
#endif
#undef RWEBM_W32
#undef RWEBM_W16

   *wav      = w;
   *wav_size = total;
   return 1;
}

int rwebm_audio_decode_wav_avail(const void *buf, size_t len, size_t avail,
      int64_t max_ms, void **wav, size_t *wav_size, int *need_more)
{
   void    *storage = NULL;
   size_t   frames = 0;
   unsigned rate = 0, channels = 0;

   *wav      = NULL;
   *wav_size = 0;

   if (!rwebm_audio_decode_any(buf, len, avail, max_ms, sizeof(float), 44,
         &storage, &frames, &rate, &channels, need_more))
      return 0;
   return rwebm_audio_finish_wav(storage, frames, rate, channels,
         wav, wav_size);
}

int rwebm_audio_decode_wav(const void *buf, size_t len, int64_t max_ms,
      void **wav, size_t *wav_size)
{
   return rwebm_audio_decode_wav_avail(buf, len, len, max_ms,
         wav, wav_size, NULL);
}
