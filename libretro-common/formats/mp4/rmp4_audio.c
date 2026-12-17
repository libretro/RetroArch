/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rmp4_audio.c).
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

/* Decodes the first supported audio track of an MP4 file to interleaved
 * s16/f32 PCM, for the animated-thumbnail preview audio feature.  Mirrors
 * rwebm_audio.c with the demuxer swapped.
 *
 * Opus ('Opus' sample entry) goes straight through ropus: the demuxer
 * repacks the dOps box into an OpusHead, packets decode independently,
 * and pre-skip is dropped from the start of the stream.
 *
 * AAC ('mp4a' with the MPEG-4 or MPEG-2 AAC object types) goes through
 * raac packet by packet, and the track's edit-list media_time - the
 * encoder delay - is dropped from the start of the stream.
 *
 * Vorbis uses the Xiph-laced identification and setup headers from
 * the track and borrows each demuxed packet for one decode call. */

/*
 * What it implements: preview decoding of the first supported MP4 audio
 * track to interleaved s16/f32, with codec-specific startup trimming.
 *
 * What it does not implement: mixing all tracks or general timeline
 * editing; codec availability follows build flags.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rmp4.h>
#include <formats/rmp4_audio.h>

#ifdef HAVE_ROPUS
#include <formats/ropus.h>
#endif
#ifdef HAVE_RAAC
#include <formats/raac.h>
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
   size_t   prefix;     /* WAVE header space, zero for plain PCM */
   size_t   frames;     /* per-channel                                  */
   size_t   cap_frames; /* allocation size                              */
   size_t   max_frames; /* hard cap from max_ms (0 = none)              */
   unsigned channels;
   size_t   elem;       /* sizeof(int16_t) or sizeof(float): selects
                         * the s16 or the float codec pipeline          */
} rmp4_pcm_acc;

static int rmp4_pcm_reserve(rmp4_pcm_acc *a, size_t add_frames)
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
#define RMP4_ACC_AT(a, fr) \
   ((uint8_t*)(a)->data + (a)->prefix + (fr) * (a)->channels * (a)->elem)

/* ==================================================================== */
/* Opus                                                                 */
/* ==================================================================== */

#ifdef HAVE_ROPUS
/* Maximum frames one Opus packet can produce: 120 ms at 48 kHz. */
/* The reserve above and the room passed to the decoder are the
 * same number; take it from ropus rather than restating it. */
#define RMP4_OPUS_MAX_FRAMES ROPUS_MAX_FRAME

static int rmp4_audio_decode_opus(rmp4_t *m, const rmp4_track *t,
      int track_idx, rmp4_pcm_acc *a, unsigned *rate)
{
   ropus_t *o = ropus_open(t->codec_private, t->codec_private_size);
   size_t   skip;
   rmp4_packet pkt;

   if (!o)
      return 0;

   a->channels = ropus_channels(o);
   *rate       = 48000;
   skip        = ropus_preskip(o);

   while (rmp4_read_packet(m, &pkt) == 1)
   {
      int produced;
      if (pkt.track != track_idx)
         continue;
      if (!rmp4_pcm_reserve(a, RMP4_OPUS_MAX_FRAMES))
         break;
      /* the two pipelines are genuinely different decoders (s16 is
       * the fixed-point build, f32 the float build), not conversions
       * of one another */
      if (a->elem == sizeof(float))
         produced = ropus_decode_f32(o, pkt.data, pkt.size,
               (float*)RMP4_ACC_AT(a, a->frames),
               (size_t)RMP4_OPUS_MAX_FRAMES * a->channels);
      else
         produced = ropus_decode_s16(o, pkt.data, pkt.size,
               (int16_t*)RMP4_ACC_AT(a, a->frames),
               (size_t)RMP4_OPUS_MAX_FRAMES * a->channels);
      if (produced < 0)
         break;                    /* malformed packet: keep what we have */
      if (skip)
      {
         size_t s = ((size_t)produced < skip) ? (size_t)produced : skip;
         if (s)
            memmove(RMP4_ACC_AT(a, a->frames),
                  RMP4_ACC_AT(a, a->frames + s),
                  ((size_t)produced - s) * a->channels * a->elem);
         produced -= (int)s;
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
/* AAC                                                                  */
/* ==================================================================== */

#ifdef HAVE_RAAC
static int rmp4_audio_decode_aac(rmp4_t *m, const rmp4_track *t,
      int track_idx, rmp4_pcm_acc *a, unsigned *rate)
{
   raac_t *d = raac_open(t->codec_private, t->codec_private_size);
   size_t  skip;
   rmp4_packet pkt;

   if (!d)
      return 0;

   a->channels = raac_channels(d);
   *rate       = raac_sample_rate(d);
   /* the track's edit list trims the encoder delay in media-timescale
    * units, i.e. core-rate samples; the trim is consumed in output
    * frames, which double under SBR, so convert by the rate ratio */
   skip        = (size_t)t->media_skip;
   if (t->sample_rate && *rate != t->sample_rate)
      skip = (size_t)((t->media_skip * *rate
            + t->sample_rate / 2) / t->sample_rate);

   while (rmp4_read_packet(m, &pkt) == 1)
   {
      int produced;
      if (pkt.track != track_idx)
         continue;
      if (!rmp4_pcm_reserve(a, raac_frame_len(d)))
         break;
      if (a->elem == sizeof(float))
         produced = raac_decode_f32(d, pkt.data, pkt.size,
               (float*)RMP4_ACC_AT(a, a->frames));
      else
         produced = raac_decode_s16(d, pkt.data, pkt.size,
               (int16_t*)RMP4_ACC_AT(a, a->frames));
      if (produced < 0)
         break;                    /* malformed packet: keep what we have */
      if (skip)
      {
         size_t s = ((size_t)produced < skip) ? (size_t)produced : skip;
         if (s)
            memmove(RMP4_ACC_AT(a, a->frames),
                  RMP4_ACC_AT(a, a->frames + s),
                  ((size_t)produced - s) * a->channels * a->elem);
         produced -= (int)s;
         skip     -= s;
      }
      a->frames += (size_t)produced;
      if (a->max_frames && a->frames >= a->max_frames)
      {
         a->frames = a->max_frames;
         break;
      }
   }
   raac_close(d);
   return a->frames > 0;
}
#endif /* HAVE_RAAC */

/* ==================================================================== */
/* Vorbis                                                               */
/* ==================================================================== */

#ifdef HAVE_RVORBIS
/* Split a Xiph-laced DecoderSpecificInfo into its three Vorbis headers
 * (the same layout WebM's CodecPrivate uses). */
static int rmp4_xiph_split(const uint8_t *cp, size_t cps,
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

static int rmp4_audio_decode_vorbis(rmp4_t *m, const rmp4_track *t,
      int track_idx, rmp4_pcm_acc *a, unsigned *rate)
{
   const uint8_t *hdr[3];
   size_t         hdr_len[3];
   rmp4_packet    pkt;
   rvorbis_info   info;
   rvorbis       *v;
   int            error = 0;

   if (!rmp4_xiph_split(t->codec_private, t->codec_private_size,
         hdr, hdr_len) || hdr_len[0] > INT_MAX || hdr_len[2] > INT_MAX)
      return 0;
   v = rvorbis_open_packets(hdr[0], (int)hdr_len[0],
         hdr[2], (int)hdr_len[2], &error, NULL);
   if (!v)
      return 0;
   info = rvorbis_get_info(v);
   if (info.channels < 1 || info.channels > 2 || !info.sample_rate)
   {
      rvorbis_close(v);
      return 0;
   }
   a->channels = (unsigned)info.channels;
   *rate       = info.sample_rate;

   /* The decoder owns the overlap between packets. Drain each packet
    * into its final destination before advancing the demuxer. */
   while ((!a->max_frames || a->frames < a->max_frames)
         && rmp4_read_packet(m, &pkt) == 1)
   {
      size_t take;
      int got;
      if (pkt.track != track_idx)
         continue;
      got = rvorbis_packet_decode(v, pkt.data, pkt.size,
            a->elem == sizeof(int16_t));
      if (got < 0)
         break;
      if (!got)
         continue;
      take = (size_t)got;
      if (a->max_frames && take > a->max_frames - a->frames)
         take = a->max_frames - a->frames;
      if (!rmp4_pcm_reserve(a, take))
         break;
      if (a->elem == sizeof(float))
         got = rvorbis_packet_read_float(v, (int)a->channels,
               (float*)RMP4_ACC_AT(a, a->frames),
               (int)(take * a->channels));
      else
         got = rvorbis_packet_read_s16(v, (int)a->channels,
               (int16_t*)RMP4_ACC_AT(a, a->frames),
               (int)(take * a->channels));
      if (got <= 0)
         break;
      a->frames += (size_t)got;
   }
   rvorbis_close(v);
   return a->frames > 0;
}
#endif /* HAVE_RVORBIS */

/* ==================================================================== */
/* Public entry points                                                  */
/* ==================================================================== */

static int rmp4_audio_decode_any(const void *buf, size_t len,
      size_t avail, int64_t max_ms, size_t elem, size_t prefix,
      void **pcm,
      size_t *frames, unsigned *rate, unsigned *channels,
      int *need_more)
{
   rmp4_t      *m;
   rmp4_pcm_acc a;
   int          i, ok = 0, track_idx = -1;
   const rmp4_track *t = NULL;

   *pcm = NULL;
   *frames = 0;
   *rate = 0;
   *channels = 0;
   if (need_more)
      *need_more = 0;

   /* Open against the resident prefix.  With avail == len this is the
    * whole-buffer open; with a shorter avail the moov must still be
    * resident (need_more reports otherwise), and rmp4_read_packet
    * below returns a non-1 value at the first sample past the wall,
    * which every codec loop already treats as "stop and keep what was
    * decoded". */
   /* Prefix semantics suffice here: the audio preview grows its
    * window by probing, so the precise need-range stays unused. */
   if (!(m = rmp4_open_memory_avail((const uint8_t*)buf, len, avail,
         need_more, NULL, NULL)))
      return 0;

   for (i = 0; i < rmp4_num_tracks(m); i++)
   {
      const rmp4_track *c = rmp4_get_track(m, i);
      if (!c || c->type != RMP4_TRACK_AUDIO)
         continue;
      if (c->codec == RMP4_CODEC_OPUS || c->codec == RMP4_CODEC_VORBIS
            || c->codec == RMP4_CODEC_AAC)
      {
         t         = c;
         track_idx = i;
         break;
      }
   }
   if (!t)
      goto out;

   memset(&a, 0, sizeof(a));
   a.elem = elem;
   a.prefix = prefix;
   if (max_ms > 0)
   {
      unsigned r = (t->codec == RMP4_CODEC_OPUS)
            ? 48000 : (t->sample_rate ? t->sample_rate : 48000);
      a.max_frames = (size_t)((uint64_t)max_ms * r / 1000);
   }

   switch (t->codec)
   {
#ifdef HAVE_ROPUS
      case RMP4_CODEC_OPUS:
         ok = rmp4_audio_decode_opus(m, t, track_idx, &a, rate);
         break;
#endif
#ifdef HAVE_RVORBIS
      case RMP4_CODEC_VORBIS:
         ok = rmp4_audio_decode_vorbis(m, t, track_idx, &a, rate);
         break;
#endif
#ifdef HAVE_RAAC
      case RMP4_CODEC_AAC:
         ok = rmp4_audio_decode_aac(m, t, track_idx, &a, rate);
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
   rmp4_close(m);
   return ok;
}

int rmp4_audio_decode(const void *buf, size_t len, int64_t max_ms,
      int16_t **pcm, size_t *frames, unsigned *rate, unsigned *channels)
{
   return rmp4_audio_decode_any(buf, len, len, max_ms, sizeof(int16_t),
         0, (void**)pcm, frames, rate, channels, NULL);
}

int rmp4_audio_decode_f32(const void *buf, size_t len, int64_t max_ms,
      float **pcm, size_t *frames, unsigned *rate, unsigned *channels)
{
   return rmp4_audio_decode_any(buf, len, len, max_ms, sizeof(float),
         0, (void**)pcm, frames, rate, channels, NULL);
}

/* The accumulator already owns the samples at offset 44. Fill the
 * header in place and hand the allocation to the caller. */
static int rmp4_audio_finish_wav(void *data, size_t frames,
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

#define RMP4_W32(off, val) \
   do { v32 = (uint32_t)(val); memcpy(w + (off), &v32, 4); } while (0)
#define RMP4_W16(off, val) \
   do { v16 = (uint16_t)(val); memcpy(w + (off), &v16, 2); } while (0)

   /* RIFF/WAVE, IEEE-float 32 (format tag 3). WAV is little-endian by definition; on
    * big-endian hosts both the header fields and the samples are
    * byte-swapped into place. */
   memcpy(w, "RIFF", 4);
   RMP4_W32(4, 36 + data_size);
   memcpy(w + 8, "WAVEfmt ", 8);
   RMP4_W32(16, 16);
   RMP4_W16(20, 3);
   RMP4_W16(22, channels);
   RMP4_W32(24, rate);
   RMP4_W32(28, (uint32_t)rate * channels * 4);
   RMP4_W16(32, channels * 4);
   RMP4_W16(34, 32);
   memcpy(w + 36, "data", 4);
   RMP4_W32(40, data_size);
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
#undef RMP4_W32
#undef RMP4_W16

   *wav      = w;
   *wav_size = total;
   return 1;
}

int rmp4_audio_decode_wav_avail(const void *buf, size_t len, size_t avail,
      int64_t max_ms, void **wav, size_t *wav_size, int *need_more)
{
   void    *storage = NULL;
   size_t   frames = 0;
   unsigned rate = 0, channels = 0;

   *wav      = NULL;
   *wav_size = 0;

   if (!rmp4_audio_decode_any(buf, len, avail, max_ms, sizeof(float), 44,
         &storage, &frames, &rate, &channels, need_more))
      return 0;
   return rmp4_audio_finish_wav(storage, frames, rate, channels,
         wav, wav_size);
}

int rmp4_audio_decode_wav(const void *buf, size_t len, int64_t max_ms,
      void **wav, size_t *wav_size)
{
   return rmp4_audio_decode_wav_avail(buf, len, len, max_ms,
         wav, wav_size, NULL);
}
