/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rwav_adpcm.inc).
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

/* Included twice by rwav.c for integer and float output. */
/* ---- block decoding ----
 *
 * A block is decoded from its start - its preamble states the
 * predictor the samples continue from - but only the frames in
 * [first, end) are stored, at @out relative to @first, and nothing
 * past @end is decoded.  So a window landing inside a block needs no
 * scratch to be trimmed afterwards, and one ending early stops there.
 *
 * Each sample depends on the one before it, so the decode is a chain
 * of dependent steps; the state of that chain is kept in locals for a
 * run of samples at a time - eight nibbles of one IMA channel, or a
 * whole block of MS mono or stereo - since state kept in arrays
 * indexed by a runtime channel count goes through memory every sample,
 * which costs several times the arithmetic. */

/* One IMA nibble: the step from the index, ((2*delta + 1) * step) >> 3
 * rather than the shift-and-accumulate form - the two disagree once
 * the step is small enough for the shifts to truncate, step 7 giving 1
 * against 2, and this is the one every reference decoder uses. */
#define RWAV_IMA_STEP(p, x, nib)                                         \
   do {                                                                  \
      (p)  = rwav_clamp16((p) + rwav_ima_diff[(x) * 16 + (nib)]);         \
      (x) += rwav_ima_index[nib];                                        \
      (x)  = ((x) < 0) ? 0 : (((x) > 88) ? 88 : (x));                     \
   } while (0)

/* One channel's run of eight IMA samples from the four bytes at @q,
 * low nibble first.  All eight are decoded, for the state; sample k is
 * stored at o[(k - klo) * stride] for klo <= k < khi. */
static INLINE void RWAV_FN(rwav_ima_run)(const unsigned char *q, int *pred,
      int *index, RWAV_SAMPLE *o, unsigned stride, unsigned klo, unsigned khi)
{
   int      p = *pred;
   int      x = *index;
   unsigned k;
   if (!klo && khi == 8)
      /* the whole run is in the window: no test a sample */
      for (k = 0; k < 8; k++)
      {
         unsigned nib = (q[k >> 1] >> ((k & 1) << 2)) & 0x0f;
         RWAV_IMA_STEP(p, x, nib);
         o[k * stride] = RWAV_VALUE(p);
      }
   else
      for (k = 0; k < 8; k++)
      {
         unsigned nib = (q[k >> 1] >> ((k & 1) << 2)) & 0x0f;
         RWAV_IMA_STEP(p, x, nib);
         if (k >= klo && k < khi)
            o[(k - klo) * stride] = RWAV_VALUE(p);
      }
   *pred  = p;
   *index = x;
}

/* Stereo's two runs at once, whole runs only: two independent chains
 * the core can overlap.  Left at @q, right at @q + 4, stored to @o,
 * @o + 1 every two samples. */
static INLINE void RWAV_FN(rwav_ima_run_pair)(const unsigned char *q, int *pred,
      int *index, RWAV_SAMPLE *o)
{
   int      pl = pred[0],  pr = pred[1];
   int      xl = index[0], xr = index[1];
   unsigned k;
   for (k = 0; k < 8; k++)
   {
      unsigned sh = (k & 1) << 2;
      unsigned nl = (q[k >> 1]     >> sh) & 0x0f;
      unsigned nr = (q[4 + (k >> 1)] >> sh) & 0x0f;
      RWAV_IMA_STEP(pl, xl, nl);
      RWAV_IMA_STEP(pr, xr, nr);
      o[k * 2]     = RWAV_VALUE(pl);
      o[k * 2 + 1] = RWAV_VALUE(pr);
   }
   pred[0]  = pl; pred[1]  = pr;
   index[0] = xl; index[1] = xr;
}

#undef RWAV_IMA_STEP

/* IMA, any channel count: a preamble of four bytes a channel (the
 * first sample, the step index, a reserved byte), then the nibbles in
 * runs of four bytes of one channel, then four of the next. */
static unsigned RWAV_FN(rwav_ima_block)(const rwav_t *wav, const unsigned char *b,
      size_t blen, unsigned first, unsigned end, RWAV_SAMPLE *out)
{
   int      pred[16], idx[16];
   unsigned ch   = wav->numchannels;
   size_t   step = 4 * (size_t)ch;
   size_t   off  = step;
   unsigned c, i;
   if (ch > 16 || blen < step)
      return 0;
   for (c = 0; c < ch; c++)
   {
      pred[c] = (short)rwav_u16(b + c * 4);
      idx[c]  = (b[c * 4 + 2] > 88) ? 88 : b[c * 4 + 2];
      if (!first)
         out[c] = RWAV_VALUE(pred[c]);
   }
   for (i = 1; i < end && off + step <= blen; i += 8, off += step)
   {
      /* the part of this run inside the window, as nibble indices */
      unsigned klo = (first > i) ? first - i : 0;
      unsigned khi = (end - i < 8) ? end - i : 8;
      RWAV_SAMPLE *o   = (klo < khi) ? out + (size_t)(i + klo - first) * ch
                                 : out;
      if (ch == 2 && !klo && khi == 8)
         RWAV_FN(rwav_ima_run_pair)(b + off, pred, idx, o);
      else
         for (c = 0; c < ch; c++)
            RWAV_FN(rwav_ima_run)(b + off + c * 4, &pred[c], &idx[c], o + c, ch,
                  klo, khi);
   }
   return end - first;
}

/* One MS ADPCM sample from a nibble, on a channel's state in locals. */
#define RWAV_MS_STEP(p, nib, s1, s2, co1, co2, delta)                     \
   do {                                                                  \
      int rwav__n = (int)(nib);                                          \
      (p)     = rwav_clamp16(rwav_ms_predict((s1), (co1), (s2), (co2))    \
              + ((rwav__n ^ 8) - 8) * (delta));                          \
      (s2)    = (s1);                                                    \
      (s1)    = (p);                                                     \
      (delta) = rwav_ms_adapt_delta(rwav__n, (delta));                   \
   } while (0)

/* MS mono: two samples a byte, high nibble first. */
static unsigned RWAV_FN(rwav_ms_block_mono)(const rwav_t *wav, const unsigned char *b,
      size_t blen, unsigned first, unsigned end, RWAV_SAMPLE *out)
{
   int      co1, co2, delta, s1, s2, p;
   size_t   off = 7;
   unsigned i;
   if (blen < 7 || !rwav_ms_preamble(wav, b, 1, 0,
            &co1, &co2, &delta, &s1, &s2))
      return 0;
   if (first == 0)
      out[0] = RWAV_VALUE(s2);
   if (first <= 1 && end > 1)
      out[1 - first] = RWAV_VALUE(s1);
   for (i = 2; i < end && off < blen; off++)
   {
      unsigned byte = b[off];
      RWAV_MS_STEP(p, byte >> 4, s1, s2, co1, co2, delta);
      if (i >= first)
         out[i - first] = RWAV_VALUE(p);
      if (++i >= end)
         break;
      RWAV_MS_STEP(p, byte & 0x0f, s1, s2, co1, co2, delta);
      if (i >= first)
         out[i - first] = RWAV_VALUE(p);
      i++;
   }
   return end - first;
}

/* MS stereo: a byte a frame, the left channel in the high nibble. */
static unsigned RWAV_FN(rwav_ms_block_stereo)(const rwav_t *wav,
      const unsigned char *b, size_t blen, unsigned first, unsigned end,
      RWAV_SAMPLE *out)
{
   int      l1, l2, ld, lc1, lc2, r1, r2, rd, rc1, rc2, pl, pr;
   size_t   off = 14;
   unsigned i;
   if (     blen < 14
         || !rwav_ms_preamble(wav, b, 2, 0, &lc1, &lc2, &ld, &l1, &l2)
         || !rwav_ms_preamble(wav, b, 2, 1, &rc1, &rc2, &rd, &r1, &r2))
      return 0;
   if (first == 0)
   {
      out[0] = RWAV_VALUE(l2);
      out[1] = RWAV_VALUE(r2);
   }
   if (first <= 1 && end > 1)
   {
      out[(1 - first) * 2]     = RWAV_VALUE(l1);
      out[(1 - first) * 2 + 1] = RWAV_VALUE(r1);
   }
   for (i = 2; i < end && off < blen; i++, off++)
   {
      unsigned byte = b[off];
      RWAV_MS_STEP(pl, byte >> 4,   l1, l2, lc1, lc2, ld);
      RWAV_MS_STEP(pr, byte & 0x0f, r1, r2, rc1, rc2, rd);
      if (i >= first)
      {
         out[(i - first) * 2]     = RWAV_VALUE(pl);
         out[(i - first) * 2 + 1] = RWAV_VALUE(pr);
      }
   }
   return end - first;
}

/* MS, any other channel count: the nibbles are one stream, high nibble
 * first, a frame's channels in turn - so with an odd count a frame
 * starts mid-byte. */
static unsigned RWAV_FN(rwav_ms_block)(const rwav_t *wav, const unsigned char *b,
      size_t blen, unsigned first, unsigned end, RWAV_SAMPLE *out)
{
   int      co1[16], co2[16], delta[16], s1[16], s2[16];
   unsigned ch   = wav->numchannels;
   size_t   need = 7 * (size_t)ch;
   size_t   n    = 0;   /* nibbles read since the preamble */
   unsigned c, i;
   if (ch > 16 || blen < need)
      return 0;
   for (c = 0; c < ch; c++)
   {
      if (!rwav_ms_preamble(wav, b, ch, c,
               &co1[c], &co2[c], &delta[c], &s1[c], &s2[c]))
         return 0;
      if (first == 0)
         out[c] = RWAV_VALUE(s2[c]);
      if (first <= 1 && end > 1)
         out[(1 - first) * ch + c] = RWAV_VALUE(s1[c]);
   }
   for (i = 2; i < end; i++)
   {
      for (c = 0; c < ch; c++, n++)
      {
         size_t o = need + (n >> 1);
         int    p;
         if (o >= blen)
            return end - first;
         RWAV_MS_STEP(p, (n & 1) ? (b[o] & 0x0f) : (b[o] >> 4),
               s1[c], s2[c], co1[c], co2[c], delta[c]);
         if (i >= first)
            out[(size_t)(i - first) * ch + c] = RWAV_VALUE(p);
      }
   }
   return end - first;
}

#undef RWAV_MS_STEP

/* Decode frames [first, first + count) of one block into @out.
 * Returns the frames stored, 0 on a malformed block. */
static unsigned RWAV_FN(rwav_decode_block)(const rwav_t *wav, const unsigned char *b,
      size_t blen, unsigned first, unsigned count, RWAV_SAMPLE *out)
{
   unsigned spb = wav->samplesperblock;
   unsigned end = (count < spb - first) ? first + count : spb;
   if (first >= spb)
      return 0;
   if (wav->format == RWAV_FORMAT_IMA_ADPCM)
      return RWAV_FN(rwav_ima_block)(wav, b, blen, first, end, out);
   if (spb < 2)
      return 0;
   if (wav->numchannels == 1)
      return RWAV_FN(rwav_ms_block_mono)(wav, b, blen, first, end, out);
   if (wav->numchannels == 2)
      return RWAV_FN(rwav_ms_block_stereo)(wav, b, blen, first, end, out);
   return RWAV_FN(rwav_ms_block)(wav, b, blen, first, end, out);
}

static size_t RWAV_FN(rwav_adpcm)(const rwav_t *wav, const unsigned char *d,
      size_t frame, size_t frames, RWAV_SAMPLE *out)
{
   size_t done = 0;
   unsigned ch = wav->numchannels;
   /* Start at the block holding 'frame' and step forward within
    * it: a block restates its own predictor, so nothing before it
    * has to be decoded. */
   unsigned spb = wav->samplesperblock;
   while (done < frames)
   {
      size_t   f      = frame + done;
      size_t   bidx   = f / spb;
      unsigned within = (unsigned)(f % spb);
      size_t   boff   = bidx * wav->blockalign;
      unsigned got, take;
      if (boff + wav->blockalign > wav->subchunk2size)
         break;
      take = (frames - done > (size_t)spb)
         ? spb : (unsigned)(frames - done);
      got  = RWAV_FN(rwav_decode_block)(wav, d + boff, wav->blockalign,
            within, take, out + done * ch);
      if (!got)
         break;
      done += got;
   }
   return done;
}
