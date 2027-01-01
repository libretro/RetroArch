/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------
 * The following license statement only applies to this file (rh265_bd.inc).
 * ---------------------------------------------------------------------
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
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Bit-depth template for rh265: every function whose inner loops touch
 * picture samples, instantiated once per supported depth from rh265.c
 * with RH265_BD (8 through 16) and RH265_PEL (uint8_t or uint16_t) defined.
 * Picture planes are stored as bytes in rh265_dec and cast to
 * RH265_PEL here; all strides count samples, not bytes.  Everything
 * depth-dependent is expressed in RH265_BD so the 8-bit instantiation
 * compiles to exactly the pre-template code. */

/* The interpolation domain keeps at least two fractional bits. */
#define RH265_MC_FRAC (RH265_BD <= 12 ? 14 - RH265_BD : 2)
#define RH265_PIX_MAX ((1 << RH265_BD) - 1)
#define RH265_HALF    (1 << (RH265_BD - 1))
/* A prediction before its rounding, in 16 bits where they hold it: a
 * filter in both directions can reach 33150, so it is kept less a bias */
#if RH265_BD <= 12
#define RH265_IM      int16_t
#define RH265_IMF(u)  ((u).s)
#define RH265_IMO     8192
#else
#define RH265_IM      int
#define RH265_IMF(u)  ((u).i)
#define RH265_IMO     0
#endif
#if defined(RH265_VEC) && RH265_BD <= 12
#define RH265_BDVEC   1
#define RH265_WIDE    (RH265_BD > 8)
#endif

static RH265_INLINE RH265_PEL RH265_FN(clip_pel)(int v)
{
   return (RH265_PEL)(v < 0 ? 0 : (v > RH265_PIX_MAX ? RH265_PIX_MAX : v));
}

static void RH265_FN(intra_pred)(rh265_dec *d, int x0, int y0, int log2_size,
      int c_idx, int mode)
{
   const rh265_sps *sps = d->sps;
   int size = 1 << log2_size;
   int shift = c_idx && d->sps->chroma_format_idc != 3;
   int vshift = shift && sps->chroma_format_idc != 2;
   int px = x0 >> shift, py = y0 >> vshift;
   int stride = d->strd[c_idx];
   RH265_PEL *dst = (RH265_PEL*)d->pl[c_idx] + py * stride + px;
   int cur = d->cur_zaddr;
   /* linear reference array: ref[0] = p[-1][2N-1] .. ref[2N] = p[-1][-1]
    * .. ref[4N] = p[2N-1][-1] */
   RH265_PEL ref[4 * RH265_MAX_TB + 1];
   uint8_t avail[4 * RH265_MAX_TB + 1];
   RH265_PEL left[2 * RH265_MAX_TB + 1];
   int cip = d->pps->constrained_intra_pred;
   RH265_PEL *top;
   int n4 = 4 * size;
   int i, x, y;
   int any = 0;

   for (i = 0; i <= n4; i++)
   {
      int sx, sy;
      if (i < 2 * size)      { sx = -1; sy = 2 * size - 1 - i; }
      else if (i == 2 * size){ sx = -1; sy = -1; }
      else                   { sx = i - 2 * size - 1; sy = -1; }
      /* sx/sy are -1 for the left/top ring, so scale by multiplication:
       * left-shifting a negative value is undefined behaviour. */
      avail[i] = (uint8_t)rh265_avail(d,
            x0 + sx * (1 << shift), y0 + sy * (1 << vshift), cur);
      /* 8.4.4.2.2: under constrained_intra_pred_flag a sample of a
       * CU that is not intra-coded is not available either; the
       * motion field's pred is 0 for an intra CU */
      if (avail[i] && cip)
      {
         int lx = x0 + sx * (1 << shift), ly = y0 + sy * (1 << vshift);
         if (d->mvf[(ly >> 2) * d->w4 + (lx >> 2)].pred != 0)
            avail[i] = 0;
      }
      if (avail[i])
      {
         ref[i] = ((const RH265_PEL*)d->pl[c_idx])
               [(py + sy) * stride + (px + sx)];
         any = 1;
      }
   }
   if (!any)
      for (i = 0; i <= n4; i++)
         ref[i] = RH265_HALF;
   else
   {
      /* 8.4.4.2.2 substitution: bottom-left up, then left to right */
      if (!avail[0])
      {
         for (i = 1; i <= n4 && !avail[i]; i++) ;
         ref[0] = ref[i];
      }
      for (i = 1; i <= n4; i++)
         if (!avail[i])
            ref[i] = ref[i - 1];
   }

   /* split into left[-1..2N-1] (top-down) and top[-1..2N-1] */
   left[0] = ref[2 * size];                  /* corner at left[-1] slot */
   for (i = 0; i < 2 * size; i++)
      left[1 + i] = ref[2 * size - 1 - i];
   top = &ref[2 * size];                     /* top[-1] = corner .. */

   /* 8.4.4.2.3 reference smoothing (luma only) */
   if ((c_idx == 0 || sps->chroma_format_idc == 3) && mode != 1 && size > 4)
   {
      int min_dist = rh265_min(abs(mode - 26), abs(mode - 10));
      int thres = (size == 8) ? 7 : ((size == 16) ? 1 : 0);
      if (mode == 0 || min_dist > thres)
      {
         int strong = 0;
         if (c_idx == 0 && sps->strong_intra_smoothing && size == 32)
         {
            int c  = top[0];
            if (abs(c + top[64] - 2 * top[32]) < (1 << (RH265_BD - 5)) &&
                abs(c + left[64] - 2 * left[32]) < (1 << (RH265_BD - 5)))
               strong = 1;
         }
         if (strong)
         {
            RH265_PEL tl = top[0], tr = top[64], bl = left[64];
            for (i = 0; i < 63; i++)
            {
               top[1 + i]  = (RH265_PEL)(((63 - i) * tl + (i + 1) * tr + 32) >> 6);
               left[1 + i] = (RH265_PEL)(((63 - i) * tl + (i + 1) * bl + 32) >> 6);
            }
         }
         else
         {
            RH265_PEL ftop[2 * RH265_MAX_TB + 1];
            RH265_PEL fleft[2 * RH265_MAX_TB + 1];
            ftop[0] = fleft[0] =
               (RH265_PEL)((left[1] + 2 * top[0] + top[1] + 2) >> 2);
            for (i = 1; i < 2 * size; i++)
            {
               ftop[i]  = (RH265_PEL)((top[i - 1] + 2 * top[i] + top[i + 1] + 2) >> 2);
               fleft[i] = (RH265_PEL)((left[i - 1] + 2 * left[i] + left[i + 1] + 2) >> 2);
            }
            ftop[2 * size]  = top[2 * size];
            fleft[2 * size] = left[2 * size];
            memcpy(top, ftop, (size_t)(2 * size + 1) * sizeof(RH265_PEL));
            memcpy(left, fleft, (size_t)(2 * size + 1) * sizeof(RH265_PEL));
         }
      }
   }

   if (mode == 0)
   {
      /* 8.4.4.2.4 planar */
      for (y = 0; y < size; y++)
         for (x = 0; x < size; x++)
            dst[y * stride + x] = (RH265_PEL)(
               ((size - 1 - x) * left[1 + y] + (x + 1) * top[1 + size] +
                (size - 1 - y) * top[1 + x] + (y + 1) * left[1 + size] +
                size) >> (log2_size + 1));
   }
   else if (mode == 1)
   {
      /* 8.4.4.2.5 DC */
      int dc = size;
      for (i = 0; i < size; i++)
         dc += top[1 + i] + left[1 + i];
      dc >>= (log2_size + 1);
      for (y = 0; y < size; y++)
         for (x = 0; x < size; x++)
            dst[y * stride + x] = (RH265_PEL)dc;
      if (c_idx == 0 && size < 32)
      {
         dst[0] = (RH265_PEL)((left[1] + 2 * dc + top[1] + 2) >> 2);
         for (x = 1; x < size; x++)
            dst[x] = (RH265_PEL)((top[1 + x] + 3 * dc + 2) >> 2);
         for (y = 1; y < size; y++)
            dst[y * stride] = (RH265_PEL)((left[1 + y] + 3 * dc + 2) >> 2);
      }
   }
   else
   {
      /* 8.4.4.2.6 angular; rr[] carries the spec's ref[] array, where
       * ref[0] is the corner and ref[x] = p[x-1][-1] (vertical modes) or
       * p[-1][x-1] (horizontal modes); the local top[]/left[] arrays are
       * laid out the same way, so the main reference copies verbatim */
      int filter_edge = c_idx == 0 && size < 32 &&
            !(d->sps->implicit_rdpcm && d->cu_transquant_bypass);
      int angle = rh265_pred_angle[mode];
      int last = (size * angle) >> 5;
      RH265_PEL mref[4 * RH265_MAX_TB + 2];
      RH265_PEL *rr = mref + RH265_MAX_TB;      /* rr[-N..2N] valid */
      if (mode >= 18)
      {
         memcpy(rr, top, (size_t)(2 * size + 1) * sizeof(RH265_PEL));
         if (angle < 0 && last < -1)
         {
            int inv = rh265_inv_angle[mode];
            for (i = last; i <= -1; i++)
               rr[i] = left[((i * inv + 128) >> 8)];
         }
         for (y = 0; y < size; y++)
         {
            int idx  = ((y + 1) * angle) >> 5;
            int fact = ((y + 1) * angle) & 31;
            if (fact)
               for (x = 0; x < size; x++)
                  dst[y * stride + x] = (RH265_PEL)(
                        ((32 - fact) * rr[x + idx + 1] +
                         fact * rr[x + idx + 2] + 16) >> 5);
            else
               for (x = 0; x < size; x++)
                  dst[y * stride + x] = rr[x + idx + 1];
         }
         if (mode == 26 && filter_edge)
            for (y = 0; y < size; y++)
               dst[y * stride] = RH265_FN(clip_pel)(top[1] +
                     ((left[1 + y] - top[0]) >> 1));
      }
      else
      {
         memcpy(rr, left, (size_t)(2 * size + 1) * sizeof(RH265_PEL));
         if (angle < 0 && last < -1)
         {
            int inv = rh265_inv_angle[mode];
            for (i = last; i <= -1; i++)
               rr[i] = top[((i * inv + 128) >> 8)];
         }
         for (x = 0; x < size; x++)
         {
            int idx  = ((x + 1) * angle) >> 5;
            int fact = ((x + 1) * angle) & 31;
            if (fact)
               for (y = 0; y < size; y++)
                  dst[y * stride + x] = (RH265_PEL)(
                        ((32 - fact) * rr[y + idx + 1] +
                         fact * rr[y + idx + 2] + 16) >> 5);
            else
               for (y = 0; y < size; y++)
                  dst[y * stride + x] = rr[y + idx + 1];
         }
         if (mode == 10 && filter_edge)
            for (x = 0; x < size; x++)
               dst[x] = RH265_FN(clip_pel)(left[1] + ((top[1 + x] - top[0]) >> 1));
      }
   }
}

static void RH265_FN(add_residual)(rh265_dec *d, int c_idx,
      int px, int py, const int32_t *coeffs, int size)
{
   int stride = d->strd[c_idx];
   RH265_PEL *dst = (RH265_PEL*)d->pl[c_idx] + py * stride + px;
   int x, y;
   for (y = 0; y < size; y++)
   {
      x = 0;
#ifdef RH265_BDVEC
      for (; x < size; x += 4)
      {
         /* saturated, the sum still clips to the same sample */
         rh265_v16 v = RH265_ADDS(rh265_ld_n(dst, x, RH265_WIDE, 4),
               RH265_NARROW(RH265_LD32(coeffs + x), RH265_SET32(0)));
         v = RH265_MAX(RH265_MIN(v, RH265_SET(RH265_PIX_MAX)), RH265_SET(0));
         rh265_st_n(dst, x, v, RH265_WIDE, 4);
      }
#endif
      for (; x < size; x++)
         dst[x] = RH265_FN(clip_pel)(dst[x] + coeffs[x]);
      dst += stride;
      coeffs += size;
   }
}

static void RH265_FN(mc_fetch)(const RH265_PEL *src, int stride,
      int pw, int ph, int x, int y, RH265_PEL *dst, int w, int h)
{
   int i, j;
   for (j = 0; j < h; j++)
   {
      int sy = y + j;
      const RH265_PEL *row;
      if (sy < 0) sy = 0;
      if (sy > ph - 1) sy = ph - 1;
      row = src + sy * stride;
      for (i = 0; i < w; i++)
      {
         int sx = x + i;
         if (sx < 0) sx = 0;
         if (sx > pw - 1) sx = pw - 1;
         dst[j * w + i] = row[sx];
      }
   }
}

/* Where a block of the reference can be read: in the picture itself if
 * it lies inside, or else in @patch, its edge samples repeated. */
static const RH265_PEL *RH265_FN(mc_src)(const RH265_PEL *src, int stride,
      int pw, int ph, int x, int y, RH265_PEL *patch, int w, int h,
      int *src_stride)
{
   if (x >= 0 && y >= 0 && x + w <= pw && y + h <= ph)
   {
      *src_stride = stride;
      return src + y * stride + x;
   }
   RH265_FN(mc_fetch)(src, stride, pw, ph, x, y, patch, w, h);
   *src_stride = w;
   return patch;
}

/* @w by @h samples filtered from @p, the first of @taps inputs, @step
 * apart, less @bias */
static void RH265_FN(mc_fir)(const RH265_PEL *p, int stride, int step,
      RH265_IM *out, int w, int h, const int8_t *f, int taps, int bias)
{
#ifdef RH265_BDVEC
#if RH265_BD == 8
   if (taps == 8)
      rh265_fir8_b(out, p, stride, step, w, h, f, 6 - RH265_MC_FRAC, bias);
   else
      rh265_fir4_b(out, p, stride, step, w, h, f, 6 - RH265_MC_FRAC, bias);
#else
   if (taps == 8)
      rh265_fir8_w(out, p, stride, step, w, h, f, 6 - RH265_MC_FRAC, bias);
   else
      rh265_fir4_w(out, p, stride, step, w, h, f, 6 - RH265_MC_FRAC, bias);
#endif
#else
   int i, j, k;
   for (j = 0; j < h; j++, p += stride, out += w)
      for (i = 0; i < w; i++)
      {
         int sum = 0;
         for (k = 0; k < taps; k++)
            sum += f[k] * p[i + k * step];
         out[i] = (RH265_IM)((sum >> (6 - RH265_MC_FRAC)) - bias);
      }
#endif
}

/* The same down the columns of a block filtered along its rows */
static void RH265_FN(mc_fir_v)(const RH265_IM *p, RH265_IM *out, int w,
      int h, const int8_t *f, int taps)
{
#ifdef RH265_BDVEC
   if (taps == 8)
      rh265_fir8_w(out, p, w, w, w, h, f, 6, RH265_IMO);
   else
      rh265_fir4_w(out, p, w, w, w, h, f, 6, RH265_IMO);
#else
   int i, j, k;
   for (j = 0; j < h; j++, p += w, out += w)
      for (i = 0; i < w; i++)
      {
         int sum = 0;
         for (k = 0; k < taps; k++)
            sum += f[k] * p[i + k * w];
         out[i] = (RH265_IM)((sum >> 6) - RH265_IMO);
      }
#endif
}

/* Interpolation into the intermediate domain. (x, y) are the integer-pel
 * block origin in the reference, @fx and @fy the filters of its phase,
 * NULL for none: eight taps for luma's quarter samples, four for
 * chroma's eighths. @out is w*h values. */
static void RH265_FN(mc_interp)(rh265_dec *d,
      const RH265_PEL *ref, int stride, int pw, int ph, int x, int y,
      const int8_t *fx, const int8_t *fy, int taps, RH265_IM *out,
      int w, int h)
{
   RH265_PEL *patch = (RH265_PEL*)d->mc_patch;
   int before       = taps / 2 - 1;
   int ss;
   const RH265_PEL *p;
   if (!fx && !fy)
   {
      int i, j;
      p = RH265_FN(mc_src)(ref, stride, pw, ph, x, y, patch, w, h, &ss);
      for (j = 0; j < h; j++, p += ss, out += w)
      {
         i = 0;
#ifdef RH265_BDVEC
         for (; i + 8 <= w; i += 8)
            RH265_ST(out + i, RH265_SUB(RH265_SHL(
                        rh265_ld_n(p, i, RH265_WIDE, 8), RH265_MC_FRAC),
                     RH265_SET(RH265_IMO)));
#endif
         for (; i < w; i++)
            out[i] = (RH265_IM)(((int)p[i] << RH265_MC_FRAC) - RH265_IMO);
      }
      return;
   }
   if (!fy)
   {
      p = RH265_FN(mc_src)(ref, stride, pw, ph, x - before, y, patch,
            w + taps - 1, h, &ss);
      RH265_FN(mc_fir)(p, ss, 1, out, w, h, fx, taps, RH265_IMO);
      return;
   }
   if (!fx)
   {
      p = RH265_FN(mc_src)(ref, stride, pw, ph, x, y - before, patch,
            w, h + taps - 1, &ss);
      RH265_FN(mc_fir)(p, ss, ss, out, w, h, fy, taps, RH265_IMO);
      return;
   }
   /* separable h then v; the horizontal pass output feeds the vertical
    * filter and the result is scaled back by >> 6 (dsp_template hv) */
   p = RH265_FN(mc_src)(ref, stride, pw, ph, x - before, y - before, patch,
         w + taps - 1, h + taps - 1, &ss);
   RH265_FN(mc_fir)(p, ss, 1, RH265_IMF(d->mc_tmp), w, h + taps - 1, fx,
         taps, 0);
   RH265_FN(mc_fir_v)(RH265_IMF(d->mc_tmp), out, w, h, fy, taps);
}

/* A whole-sample vector, one reference and no weight: what rounding
 * would bring back is the reference as it is */
static void RH265_FN(mc_copy)(rh265_dec *d, RH265_PEL *dst,
      const RH265_PEL *ref, int stride, int pw, int ph, int x, int y,
      int w, int h)
{
   int j, ss;
   const RH265_PEL *p = RH265_FN(mc_src)(ref, stride, pw, ph, x, y,
         (RH265_PEL*)d->mc_patch, w, h, &ss);
   for (j = 0; j < h; j++)
      memcpy(dst + j * stride, p + j * ss, w * sizeof(RH265_PEL));
}

/* Write one predicted block into the current picture.  val0/val1 are
 * intermediate-domain blocks for the (up to two) hypotheses. */
static void RH265_FN(mc_write)(RH265_PEL *dst, int stride,
      const RH265_IM *val0,
      const RH265_IM *val1, int w, int h, int weighted, int denom,
      int w0, int o0, int w1, int o1)
{
   int i, j;
#ifdef RH265_BDVEC
   /* Whole rows of four and eight; a saturated sum is past the end of
    * the sample range as the true one is. Chroma two or six wide goes on
    * to the loops below for the rest. */
   int done = w & ~3;
   int32_t round32 = 0;
   int shift32 = 0, add32 = 0;
   if (weighted && !val1)
   {
      shift32 = denom + RH265_MC_FRAC;
      round32 = (1 << (shift32 - 1)) + RH265_IMO * w0;
      add32   = o0 * (1 << (RH265_BD - 8));
   }
   else if (weighted)
   {
      shift32 = denom + RH265_MC_FRAC + 1;
      round32 = ((o0 + o1) * (1 << (RH265_BD - 8)) + 1) * (1 << (shift32 - 1))
              + RH265_IMO * (w0 + w1);
   }
   for (j = 0; j < h; j++)
   {
      const RH265_IM *a = val0 + j * w;
      const RH265_IM *b = val1 ? val1 + j * w : NULL;
      int n;
      for (i = 0; i < done; i += n)
      {
         rh265_v16 v, u;
         n = done - i >= 8 ? 8 : 4;
         v = rh265_ld_n(a, i, 1, n);
         u = b ? rh265_ld_n(b, i, 1, n) : RH265_SET(0);
         if (weighted)
         {
            rh265_v32 lo = RH265_SET32(round32), hi = lo;
            RH265_MAC2(lo, hi, v, u, w0, w1);
            v = RH265_NARROW(
                  RH265_ADD32(RH265_SRA32(lo, shift32), RH265_SET32(add32)),
                  RH265_ADD32(RH265_SRA32(hi, shift32), RH265_SET32(add32)));
         }
         else if (b)
            v = RH265_SRA(RH265_ADDS(RH265_ADDS(v, u),
                     RH265_SET(2 * RH265_IMO + (1 << RH265_MC_FRAC))),
                  1 + RH265_MC_FRAC);
         else
            v = RH265_SRA(RH265_ADDS(v, RH265_SET(RH265_IMO
                        + (1 << (RH265_MC_FRAC - 1)))),
                  RH265_MC_FRAC);
         v = RH265_MAX(RH265_MIN(v, RH265_SET(RH265_PIX_MAX)), RH265_SET(0));
         rh265_st_n(dst, j * stride + i, v, RH265_WIDE, n);
      }
   }
   if (done == w)
      return;
#else
   const int done = 0;
#endif
   if (!val1)
   {
      if (!weighted)
      {
         for (j = 0; j < h; j++)
            for (i = done; i < w; i++)
               dst[j * stride + i] = RH265_FN(clip_pel)(
                     (val0[j * w + i] + RH265_IMO + (1 << (RH265_MC_FRAC - 1)))
                     >> RH265_MC_FRAC);
      }
      else
      {
         int shift  = denom + RH265_MC_FRAC;
         int offset = 1 << (shift - 1);
         int oxs    = o0 * (1 << (RH265_BD - 8));
         for (j = 0; j < h; j++)
            for (i = done; i < w; i++)
               dst[j * stride + i] = RH265_FN(clip_pel)(
                     ((((int64_t)val0[j * w + i] + RH265_IMO) * w0 + offset) >> shift) + oxs);
      }
   }
   else
   {
      if (!weighted)
      {
         for (j = 0; j < h; j++)
            for (i = done; i < w; i++)
               dst[j * stride + i] = RH265_FN(clip_pel)(
                     (val0[j * w + i] + val1[j * w + i] + 2 * RH265_IMO
                      + (1 << RH265_MC_FRAC)) >> (1 + RH265_MC_FRAC));
      }
      else
      {
         int log2wd = denom + RH265_MC_FRAC;
         int oxp1   = (o0 + o1) * (1 << (RH265_BD - 8)) + 1;
         for (j = 0; j < h; j++)
            for (i = done; i < w; i++)
               dst[j * stride + i] = RH265_FN(clip_pel)(
                     (((int64_t)val1[j * w + i] + RH265_IMO) * w1
                           + ((int64_t)val0[j * w + i] + RH265_IMO) * w0
                           + oxp1 * (1 << log2wd))
                     >> (log2wd + 1));
      }
   }
}

/* Run motion compensation for one prediction unit into the current
 * picture, in up to two hypotheses per plane. */
static void RH265_FN(mc_pu)(rh265_dec *d, int x0, int y0, int w, int h,
      const rh265_mvfield *mv)
{
   RH265_IM *val0 = RH265_IMF(d->mc_val0);
   RH265_IM *val1 = RH265_IMF(d->mc_val1);
   const rh265_shdr *sh = &d->sh;
   int weighted = (sh->slice_type == RH265_SLICE_P && d->pps->weighted_pred)
        || (sh->slice_type == RH265_SLICE_B && d->pps->weighted_bipred);
   int denom_l = weighted ? sh->luma_log2_denom : 0;
   int denom_c = weighted ? sh->chroma_log2_denom : 0;
   const rh265_pic *r0 = NULL, *r1 = NULL;
   int i0 = 0, i1 = 0;
   int c;

   if (mv->pred & RH265_PF_L0)
   {
      i0 = mv->ref_idx[0];
      r0 = d->ref_list[0][i0];
   }
   if (mv->pred & RH265_PF_L1)
   {
      i1 = mv->ref_idx[1];
      r1 = d->ref_list[1][i1];
   }
   if ((mv->pred & RH265_PF_L0) && !r0) return;
   if ((mv->pred & RH265_PF_L1) && !r1) return;
   /* The rows the reads reach must be final: the block's last line
    * displaced by the vector, and the eight-tap filter's four lines
    * past it (chroma's four-tap at half resolution reaches no
    * further). */
   if (r0)
      rh265_ref_wait_rows(d, r0, (y0 + h - 1 + (mv->mv[0].y >> 2) + 4)
            >> d->sps->log2_ctb);
   if (r1)
      rh265_ref_wait_rows(d, r1, (y0 + h - 1 + (mv->mv[1].y >> 2) + 4)
            >> d->sps->log2_ctb);

   /* luma */
#define RH265_QPEL(v) ((v) & 3 ? rh265_qpel_filt[(v) & 3] : NULL)
#define RH265_EPEL(v) ((v) & 7 ? rh265_epel_filt[(v) & 7] : NULL)
   if (!weighted && !(r0 && r1) && (r0 || r1)
         && !((mv->mv[r1 ? 1 : 0].x | mv->mv[r1 ? 1 : 0].y) & 3))
   {
      const rh265_pic *r = r1 ? r1 : r0;
      int l              = r1 ? 1 : 0;
      RH265_FN(mc_copy)(d, (RH265_PEL*)d->pl[0] + y0 * d->strd[0] + x0,
            (const RH265_PEL*)r->pl[0], d->strd[0], d->pw[0], d->ph[0],
            x0 + (mv->mv[l].x >> 2), y0 + (mv->mv[l].y >> 2), w, h);
      goto chroma;
   }
   if (r0)
      RH265_FN(mc_interp)(d, (const RH265_PEL*)r0->pl[0], d->strd[0], d->pw[0], d->ph[0],
            x0 + (mv->mv[0].x >> 2), y0 + (mv->mv[0].y >> 2),
            RH265_QPEL(mv->mv[0].x), RH265_QPEL(mv->mv[0].y), 8, val0, w, h);
   if (r1)
      RH265_FN(mc_interp)(d, (const RH265_PEL*)r1->pl[0], d->strd[0], d->pw[0], d->ph[0],
            x0 + (mv->mv[1].x >> 2), y0 + (mv->mv[1].y >> 2),
            RH265_QPEL(mv->mv[1].x), RH265_QPEL(mv->mv[1].y), 8,
            r0 ? val1 : val0, w, h);
   if (mv->pred == RH265_PF_BI)
      RH265_FN(mc_write)((RH265_PEL*)d->pl[0]
            + y0 * d->strd[0] + x0, d->strd[0],
            val0, val1, w, h, weighted, denom_l,
            sh->luma_w[0][i0], sh->luma_o[0][i0],
            sh->luma_w[1][i1], sh->luma_o[1][i1]);
   else
   {
      int l = (mv->pred == RH265_PF_L1);
      int ri = l ? i1 : i0;
      RH265_FN(mc_write)((RH265_PEL*)d->pl[0]
            + y0 * d->strd[0] + x0, d->strd[0],
            val0, NULL, w, h, weighted, denom_l,
            sh->luma_w[l][ri], sh->luma_o[l][ri], 0, 0);
   }

chroma:
   if (!d->sps->chroma_format_idc) return;
   for (c = 1; c < 3; c++)
   {
      int hshift = d->sps->chroma_format_idc != 3;
      int vshift = d->sps->chroma_format_idc == 1;
      int xc = x0 >> hshift, yc = y0 >> vshift, wc = w >> hshift, hc = h >> vshift;
      if (!wc || !hc)
         continue;
      if (r0)
         RH265_FN(mc_interp)(d, (const RH265_PEL*)r0->pl[c], d->strd[c], d->pw[c], d->ph[c],
               xc + (mv->mv[0].x >> (2 + hshift)), yc + (mv->mv[0].y >> (2 + vshift)),
               RH265_EPEL(mv->mv[0].x * (2 - hshift)),
               RH265_EPEL(mv->mv[0].y * (2 - vshift)), 4, val0, wc, hc);
      if (r1)
         RH265_FN(mc_interp)(d, (const RH265_PEL*)r1->pl[c], d->strd[c], d->pw[c], d->ph[c],
               xc + (mv->mv[1].x >> (2 + hshift)), yc + (mv->mv[1].y >> (2 + vshift)),
               RH265_EPEL(mv->mv[1].x * (2 - hshift)),
               RH265_EPEL(mv->mv[1].y * (2 - vshift)), 4,
               r0 ? val1 : val0, wc, hc);
      if (mv->pred == RH265_PF_BI)
         RH265_FN(mc_write)((RH265_PEL*)d->pl[c]
               + yc * d->strd[c] + xc, d->strd[c],
               val0, val1, wc, hc, weighted, denom_c,
               sh->chroma_w[0][i0][c - 1], sh->chroma_o[0][i0][c - 1],
               sh->chroma_w[1][i1][c - 1], sh->chroma_o[1][i1][c - 1]);
      else
      {
         int l = (mv->pred == RH265_PF_L1);
         int ri = l ? i1 : i0;
         RH265_FN(mc_write)((RH265_PEL*)d->pl[c]
               + yc * d->strd[c] + xc, d->strd[c],
               val0, NULL, wc, hc, weighted, denom_c,
               sh->chroma_w[l][ri][c - 1], sh->chroma_o[l][ri][c - 1],
               0, 0);
      }
   }
}
#undef RH265_QPEL
#undef RH265_EPEL

#ifdef RH265_BDVEC
/* |a| */
#define RH265_ABS(a)       RH265_MAX(a, RH265_SUB(RH265_SET(0), a))
/* @v no further than @by from @a */
#define RH265_NEAR(v, a, by) \
   RH265_MAX(RH265_MIN(v, RH265_ADDS(a, by)), RH265_SUB(a, by))
#define RH265_SEL(m, a, b) RH265_OR(RH265_AND(m, a), RH265_ANDNOT(m, b))

/* @a in the first four lanes, @b in the others */
static RH265_INLINE rh265_v16 RH265_FN(lanes2)(int a, int b)
{
   int16_t v[8];
   v[0] = v[1] = v[2] = v[3] = (int16_t)a;
   v[4] = v[5] = v[6] = v[7] = (int16_t)b;
   return RH265_LD(v);
}

static RH265_INLINE rh265_v16 RH265_FN(to_pel)(rh265_v16 v)
{
   return RH265_MAX(RH265_MIN(v, RH265_SET(RH265_PIX_MAX)), RH265_SET(0));
}

/* The eight luma lines of an edge, in two segments of four that each
 * have a @tc, 0 for a segment to leave alone (8.7.2.5.3, .6 and .7).
 * @pix is the first line's first sample past the edge, @xs the step
 * across it and @ys the one along it: one of them is 1. @kp and @kq
 * keep the samples of the side before the edge and of the one past it. */
static void RH265_FN(luma_edge)(RH265_PEL *pix, int xs, int ys,
      int beta, const int *tc, int kp, int kq)
{
   rh265_v16 r[8];
   rh265_v16 p3, p2, p1, p0, q0, q1, q2, q3, dp, dq, vtc;
   rh265_v16 n[6];
   int16_t vdp[8], vdq[8], flat[8], step[8];
   int strong[2], weak[2], ep[2], eq[2];
   int i;

   if (xs == 1)
   {
      for (i = 0; i < 8; i++)
         r[i] = rh265_ld_n(pix - 4, i * (ptrdiff_t)ys, RH265_WIDE, 8);
      rh265_tr8(r);
   }
   else
      for (i = 0; i < 8; i++)
         r[i] = rh265_ld_n(pix, (i - 4) * (ptrdiff_t)xs, RH265_WIDE, 8);
   p3 = r[0]; p2 = r[1]; p1 = r[2]; p0 = r[3];
   q0 = r[4]; q1 = r[5]; q2 = r[6]; q3 = r[7];

   dp = RH265_SUB(RH265_ADDS(p2, p0), RH265_ADDS(p1, p1));
   dq = RH265_SUB(RH265_ADDS(q2, q0), RH265_ADDS(q1, q1));
   RH265_ST(vdp, RH265_ABS(dp));
   RH265_ST(vdq, RH265_ABS(dq));
   dp = RH265_SUB(p3, p0);
   dq = RH265_SUB(q3, q0);
   RH265_ST(flat, RH265_ADDS(RH265_ABS(dp), RH265_ABS(dq)));
   dp = RH265_SUB(p0, q0);
   RH265_ST(step, RH265_ABS(dp));
   for (i = 0; i < 2; i++)
   {
      const int a = 4 * i, b = a + 3;
      const int da = vdp[a] + vdq[a], db = vdp[b] + vdq[b];
      const int on = tc[i] && da + db < beta;
      strong[i] = on
            && flat[a] < (beta >> 3) && flat[b] < (beta >> 3)
            && step[a] < ((tc[i] * 5 + 1) >> 1)
            && step[b] < ((tc[i] * 5 + 1) >> 1)
            && (da << 1) < (beta >> 2) && (db << 1) < (beta >> 2);
      weak[i]   = on && !strong[i];
      ep[i]     = vdp[a] + vdp[b] < ((beta + (beta >> 1)) >> 3);
      eq[i]     = vdq[a] + vdq[b] < ((beta + (beta >> 1)) >> 3);
   }
   if (!(strong[0] | strong[1] | weak[0] | weak[1]))
      return;

   vtc  = RH265_FN(lanes2)(tc[0], tc[1]);
   for (i = 0; i < 6; i++)
      n[i] = r[i + 1];
   if (weak[0] | weak[1])
   {
      const rh265_v16 half = RH265_SRA(vtc, 1), one = RH265_SET(1);
      rh265_v16 on = RH265_FN(lanes2)(-weak[0], -weak[1]);
      rh265_v16 t, v, x;
      /* (9 * (q0 - p0) - 3 * (q1 - p1) + 8) >> 4, as three times t */
      t  = RH265_SUB(q0, p0);
      t  = RH265_SUB(RH265_ADDS(t, RH265_ADDS(t, t)), RH265_SUB(q1, p1));
#if RH265_BD > 10
      /* which 16 bits do not hold: the multiples of 16 on their own */
      v  = RH265_SRA(t, 4);
      t  = RH265_AND(t, RH265_SET(15));
      v  = RH265_ADDS(v, RH265_ADDS(v, v));
      t  = RH265_ADDS(t, RH265_ADDS(t, t));
      v  = RH265_ADDS(v, RH265_SRA(RH265_ADDS(t, RH265_SET(8)), 4));
#else
      v  = RH265_ADDS(t, RH265_ADDS(t, t));
      v  = RH265_SRA(RH265_ADDS(v, RH265_SET(8)), 4);
#endif
      on = RH265_AND(on, RH265_GT(
               RH265_FN(lanes2)(10 * tc[0], 10 * tc[1]), RH265_ABS(v)));
      v  = RH265_AND(on, RH265_NEAR(v, RH265_SET(0), vtc));
      n[2] = RH265_FN(to_pel)(RH265_ADDS(p0, v));
      n[3] = RH265_FN(to_pel)(RH265_SUB(q0, v));
      if (ep[0] | ep[1])
      {
         x = RH265_SRA(RH265_ADDS(RH265_ADDS(p2, p0), one), 1);
         x = RH265_SRA(RH265_ADDS(RH265_SUB(x, p1), v), 1);
         x = RH265_AND(RH265_NEAR(x, RH265_SET(0), half),
               RH265_AND(on, RH265_FN(lanes2)(-ep[0], -ep[1])));
         n[1] = RH265_FN(to_pel)(RH265_ADDS(p1, x));
      }
      if (eq[0] | eq[1])
      {
         x = RH265_SRA(RH265_ADDS(RH265_ADDS(q2, q0), one), 1);
         x = RH265_SRA(RH265_SUB(RH265_SUB(x, q1), v), 1);
         x = RH265_AND(RH265_NEAR(x, RH265_SET(0), half),
               RH265_AND(on, RH265_FN(lanes2)(-eq[0], -eq[1])));
         n[4] = RH265_FN(to_pel)(RH265_ADDS(q1, x));
      }
   }
   if (strong[0] | strong[1])
   {
      const rh265_v16 on  = RH265_FN(lanes2)(-strong[0], -strong[1]);
      const rh265_v16 tc2 = RH265_ADDS(vtc, vtc);
      const rh265_v16 mid = RH265_ADDS(RH265_ADDS(p0, q0), RH265_SET(2));
      /* the sums of four and, twice over, what the sums of eight share */
      const rh265_v16 sp  = RH265_ADDS(mid, RH265_ADDS(p2, p1));
      const rh265_v16 sq  = RH265_ADDS(mid, RH265_ADDS(q2, q1));
      rh265_v16 x;
      x    = RH265_SRA(RH265_ADDS(RH265_ADDS(sp, mid), RH265_ADDS(p1, q1)), 3);
      x    = RH265_NEAR(x, p0, tc2);
      n[2] = RH265_SEL(on, x, n[2]);
      x    = RH265_SRA(RH265_ADDS(RH265_ADDS(sq, mid), RH265_ADDS(q1, p1)), 3);
      x    = RH265_NEAR(x, q0, tc2);
      n[3] = RH265_SEL(on, x, n[3]);
      x    = RH265_NEAR(RH265_SRA(sp, 2), p1, tc2);
      n[1] = RH265_SEL(on, x, n[1]);
      x    = RH265_NEAR(RH265_SRA(sq, 2), q1, tc2);
      n[4] = RH265_SEL(on, x, n[4]);
      x    = RH265_ADDS(RH265_ADDS(p3, p2), RH265_ADDS(RH265_SET(1), sp));
      x    = RH265_ADDS(x, RH265_ADDS(RH265_SET(1), RH265_ADDS(p3, p2)));
      x    = RH265_NEAR(RH265_SRA(x, 3), p2, tc2);
      n[0] = RH265_SEL(on, x, n[0]);
      x    = RH265_ADDS(RH265_ADDS(q3, q2), RH265_ADDS(RH265_SET(1), sq));
      x    = RH265_ADDS(x, RH265_ADDS(RH265_SET(1), RH265_ADDS(q3, q2)));
      x    = RH265_NEAR(RH265_SRA(x, 3), q2, tc2);
      n[5] = RH265_SEL(on, x, n[5]);
   }

   if (!kp)
   {
      r[1] = n[0]; r[2] = n[1]; r[3] = n[2];
   }
   if (!kq)
   {
      r[4] = n[3]; r[5] = n[4]; r[6] = n[5];
   }
   if (xs == 1)
   {
      rh265_tr8(r);
      for (i = 0; i < 8; i++)
         rh265_st_n(pix - 4, i * (ptrdiff_t)ys, r[i], RH265_WIDE, 8);
   }
   else
      for (i = kp ? 4 : 1; i < (kq ? 4 : 7); i++)
         rh265_st_n(pix, (i - 4) * (ptrdiff_t)xs, r[i], RH265_WIDE, 8);
}

/* Two segments of four chroma lines, @pix[0] and @pix[1], of one plane or
 * of both (8.7.2.5.8) */
static void RH265_FN(chroma_edge)(RH265_PEL *const *pix, int xs, int ys,
      const int *tc, int kp, int kq)
{
   rh265_v16 r[8], p0, q0, v;
   int i;
   if (xs == 1)
   {
      /* a line of each segment to a vector */
      for (i = 0; i < 4; i++)
         r[i] = RH265_LOW2(
               rh265_ld_n(pix[0] - 2, i * (ptrdiff_t)ys, RH265_WIDE, 4),
               rh265_ld_n(pix[1] - 2, i * (ptrdiff_t)ys, RH265_WIDE, 4));
      rh265_tr4x2(r);
   }
   else
      for (i = 0; i < 4; i++)
         r[i] = RH265_LOW2(
               rh265_ld_n(pix[0], (i - 2) * (ptrdiff_t)xs, RH265_WIDE, 4),
               rh265_ld_n(pix[1], (i - 2) * (ptrdiff_t)xs, RH265_WIDE, 4));
   p0 = r[1];
   q0 = r[2];
   v  = RH265_SUB(q0, p0);
   v  = RH265_ADDS(v, v);
   v  = RH265_ADDS(RH265_ADDS(v, v), RH265_SUB(r[0], r[3]));
   v  = RH265_SRA(RH265_ADDS(v, RH265_SET(4)), 3);
   v  = RH265_NEAR(v, RH265_SET(0), RH265_FN(lanes2)(tc[0], tc[1]));
   if (!kp)
      r[1] = RH265_FN(to_pel)(RH265_ADDS(p0, v));
   if (!kq)
      r[2] = RH265_FN(to_pel)(RH265_SUB(q0, v));
   if (xs == 1)
   {
      rh265_tr4x2(r);
      for (i = 0; i < 4; i++)
      {
         rh265_st_n(pix[0] - 2, i * (ptrdiff_t)ys, r[i], RH265_WIDE, 4);
         rh265_st_n(pix[1] - 2, i * (ptrdiff_t)ys, RH265_HIGH(r[i]), RH265_WIDE, 4);
      }
   }
   else
      for (i = 1; i < 3; i++)
      {
         rh265_st_n(pix[0], (i - 2) * (ptrdiff_t)xs, r[i], RH265_WIDE, 4);
         rh265_st_n(pix[1], (i - 2) * (ptrdiff_t)xs, RH265_HIGH(r[i]), RH265_WIDE, 4);
      }
}
#undef RH265_ABS
#undef RH265_NEAR
#undef RH265_SEL
#else
static void RH265_FN(filter_luma_edge)(RH265_PEL *pix, int xs, int ys,
      int beta, int tc)
{
   int dp0, dq0, dp3, dq3, d0, d3;
   RH265_PEL *l0 = pix, *l3 = pix + 3 * ys;
   int j;
   if (!tc)
      return;
   dp0 = abs(l0[-3*xs] - 2*l0[-2*xs] + l0[-1*xs]);
   dq0 = abs(l0[ 2*xs] - 2*l0[ 1*xs] + l0[ 0]);
   dp3 = abs(l3[-3*xs] - 2*l3[-2*xs] + l3[-1*xs]);
   dq3 = abs(l3[ 2*xs] - 2*l3[ 1*xs] + l3[ 0]);
   d0 = dp0 + dq0;
   d3 = dp3 + dq3;
   if (d0 + d3 >= beta)
      return;
   if (abs(l0[-4*xs]-l0[-1*xs]) + abs(l0[3*xs]-l0[0]) < (beta >> 3) &&
       abs(l0[-1*xs]-l0[0]) < ((tc * 5 + 1) >> 1) &&
       abs(l3[-4*xs]-l3[-1*xs]) + abs(l3[3*xs]-l3[0]) < (beta >> 3) &&
       abs(l3[-1*xs]-l3[0]) < ((tc * 5 + 1) >> 1) &&
       (d0 << 1) < (beta >> 2) && (d3 << 1) < (beta >> 2))
   {
      /* strong */
      int tc2 = tc << 1;
      for (j = 0; j < 4; j++)
      {
         RH265_PEL *e = pix + j * ys;
         int p3 = e[-4*xs], p2 = e[-3*xs], p1 = e[-2*xs], p0 = e[-1*xs];
         int q0 = e[0], q1 = e[1*xs], q2 = e[2*xs], q3 = e[3*xs];
         e[-1*xs] = (RH265_PEL)rh265_clip3(p0-tc2, p0+tc2,
               (p2 + 2*p1 + 2*p0 + 2*q0 + q1 + 4) >> 3);
         e[-2*xs] = (RH265_PEL)rh265_clip3(p1-tc2, p1+tc2,
               (p2 + p1 + p0 + q0 + 2) >> 2);
         e[-3*xs] = (RH265_PEL)rh265_clip3(p2-tc2, p2+tc2,
               (2*p3 + 3*p2 + p1 + p0 + q0 + 4) >> 3);
         e[0]     = (RH265_PEL)rh265_clip3(q0-tc2, q0+tc2,
               (q2 + 2*q1 + 2*q0 + 2*p0 + p1 + 4) >> 3);
         e[1*xs]  = (RH265_PEL)rh265_clip3(q1-tc2, q1+tc2,
               (q2 + q1 + q0 + p0 + 2) >> 2);
         e[2*xs]  = (RH265_PEL)rh265_clip3(q2-tc2, q2+tc2,
               (2*q3 + 3*q2 + q1 + q0 + p0 + 4) >> 3);
      }
   }
   else
   {
      /* weak */
      int dEp = (dp0 + dp3 < ((beta + (beta >> 1)) >> 3));
      int dEq = (dq0 + dq3 < ((beta + (beta >> 1)) >> 3));
      for (j = 0; j < 4; j++)
      {
         RH265_PEL *e = pix + j * ys;
         int p2 = e[-3*xs], p1 = e[-2*xs], p0 = e[-1*xs];
         int q0 = e[0], q1 = e[1*xs], q2 = e[2*xs];
         int delta = (9 * (q0 - p0) - 3 * (q1 - p1) + 8) >> 4;
         if (abs(delta) < tc * 10)
         {
            delta = rh265_clip3(-tc, tc, delta);
            e[-1*xs] = RH265_FN(clip_pel)(p0 + delta);
            e[0]     = RH265_FN(clip_pel)(q0 - delta);
            if (dEp)
            {
               int d = rh265_clip3(-(tc >> 1), tc >> 1,
                     (((p2 + p0 + 1) >> 1) - p1 + delta) >> 1);
               e[-2*xs] = RH265_FN(clip_pel)(p1 + d);
            }
            if (dEq)
            {
               int d = rh265_clip3(-(tc >> 1), tc >> 1,
                     (((q2 + q0 + 1) >> 1) - q1 - delta) >> 1);
               e[1*xs] = RH265_FN(clip_pel)(q1 + d);
            }
         }
      }
   }
}

/* filter one 4-line chroma edge segment (8.7.2.5.8) */
static void RH265_FN(filter_chroma_edge)(RH265_PEL *pix,
      int xs, int ys, int tc)
{
   int j;
   if (!tc)
      return;
   for (j = 0; j < 4; j++)
   {
      RH265_PEL *e = pix + j * ys;
      int p1 = e[-2*xs], p0 = e[-1*xs], q0 = e[0], q1 = e[1*xs];
      int delta = rh265_clip3(-tc, tc,
            (((q0 - p0) * 4 + p1 - q1 + 4) >> 3));
      e[-1*xs] = RH265_FN(clip_pel)(p0 + delta);
      e[0]     = RH265_FN(clip_pel)(q0 - delta);
   }
}

/* An edge with a transquant-bypass CU on one side or both (8.7.2.5.7:
 * nDp / nDq are 0 for such a CU): the filter runs as for any edge, and
 * the samples of the bypass side are put back. @pix is the first
 * sample on the q side of the first line, @xs the step across the
 * edge, @ys the step along it; @n samples either side over 4 lines. */
static void RH265_FN(edge_keep_save)(const RH265_PEL *pix, int xs, int ys,
      int n, int keep_p, int keep_q, RH265_PEL *save)
{
   int j, k;
   for (j = 0; j < 4; j++)
   {
      const RH265_PEL *l = pix + j * ys;
      for (k = 0; k < n; k++)
      {
         save[(j * 2) * n + k]     = keep_p ? l[-(k + 1) * xs] : 0;
         save[(j * 2 + 1) * n + k] = keep_q ? l[k * xs] : 0;
      }
   }
}

static void RH265_FN(edge_keep_restore)(RH265_PEL *pix, int xs, int ys,
      int n, int keep_p, int keep_q, const RH265_PEL *save)
{
   int j, k;
   for (j = 0; j < 4; j++)
   {
      RH265_PEL *l = pix + j * ys;
      for (k = 0; k < n; k++)
      {
         if (keep_p) l[-(k + 1) * xs] = save[(j * 2) * n + k];
         if (keep_q) l[k * xs]        = save[(j * 2 + 1) * n + k];
      }
   }
}

/* The same two segments, by turns */
static void RH265_FN(luma_edge)(RH265_PEL *pix, int xs, int ys,
      int beta, const int *tc, int kp, int kq)
{
   RH265_PEL keep[4 * 2 * 3] = {0};
   int i;
   for (i = 0; i < 2; i++, pix += 4 * ys)
   {
      if (kp || kq)
         RH265_FN(edge_keep_save)(pix, xs, ys, 3, kp, kq, keep);
      RH265_FN(filter_luma_edge)(pix, xs, ys, beta, tc[i]);
      if (kp || kq)
         RH265_FN(edge_keep_restore)(pix, xs, ys, 3, kp, kq, keep);
   }
}

static void RH265_FN(chroma_edge)(RH265_PEL *const *pix, int xs, int ys,
      const int *tc, int kp, int kq)
{
   RH265_PEL keep[4 * 2] = {0};
   int i;
   for (i = 0; i < 2; i++)
   {
      if (kp || kq)
         RH265_FN(edge_keep_save)(pix[i], xs, ys, 1, kp, kq, keep);
      RH265_FN(filter_chroma_edge)(pix[i], xs, ys, tc[i]);
      if (kp || kq)
         RH265_FN(edge_keep_restore)(pix[i], xs, ys, 1, kp, kq, keep);
   }
}
#endif

static int RH265_FN(deblock_chroma_tc)(rh265_dec *d, int qp_y, int c_idx,
      int tc_off)
{
   int off = (c_idx == 1) ? d->pps->cb_qp_offset : d->pps->cr_qp_offset;
   /* deblocking's qPi floor is 0 at every depth (8.7.2.5.5), unlike
    * dequantisation's -QpBdOffset (8.6.1): pass bd 8 to keep the
    * clip3 floor at 0 */
   int qp = rh265_chroma_qp(qp_y, off, 8, d->sps->chroma_format_idc);
   /* bS is always 2 for intra: intra tc offset 2*(bS-1) = 2 */
   return rh265_tctable[rh265_clip3(0, 53, qp + 2
         + tc_off)] << (RH265_BD - 8);
}

/* The edge along the left (@down) or the top of the 8x8 luma block at
 * (@x, @y), and the chroma edge under it if there is one. A block has one
 * QP, one coding mode and one slice, so its two segments differ only in
 * their strengths, @bs0 and @bs1. */
static void RH265_FN(deblock_edge)(rh265_dec *d, int x, int y, int down,
      int bs0, int bs1)
{
   const rh265_sps *sps = d->sps;
   int px = x - down, py = y - !down;     /* in the block before the edge */
   int q  = (y >> 3) * d->w8 + (x >> 3), p = (py >> 3) * d->w8 + (px >> 3);
   int log2 = sps->log2_ctb;
   int qc = (y >> log2) * sps->ctb_w + (x >> log2);
   /* the offsets are those of the slice past the edge */
   int offsets = d->ctb_deblock[qc];
   int beta_off = 2 * (offsets >> 4) - 12, tc_off = 2 * (offsets & 15) - 12;
   int qp, kp, kq, tc[2], c;
   RH265_PEL *pix;

   if (offsets == RH265_NO_DEBLOCK)
      return;
   /* 8.7.2: both slice and tile permissions restrict
    * filtering; untiled single-slice pictures skip lookups. */
   if (     (d->slice_seq || d->pps->tiles_enabled)
         && !rh265_filter_avail(d,
               (py >> log2) * sps->ctb_w + (px >> log2), qc))
      return;
   qp  = (d->qpy[p] + d->qpy[q] + 1) >> 1;
   kp  = kq = 0;
   if (d->pps->transquant_bypass_enabled || sps->pcm_filter_disabled)
   {
      kp = d->bypm[p];
      kq = d->bypm[q];
      if (kp && kq)
         return;
   }
   c     = qp + tc_off;
   tc[0] = bs0 ? rh265_tctable[rh265_clip3(0, 53, c + 2 * (bs0 - 1))]
         << (RH265_BD - 8) : 0;
   tc[1] = bs1 ? rh265_tctable[rh265_clip3(0, 53, c + 2 * (bs1 - 1))]
         << (RH265_BD - 8) : 0;
   if (tc[0] | tc[1])
   {
      int beta = rh265_betatable[rh265_clip3(0, 51,
            qp + beta_off)] << (RH265_BD - 8);
      pix = (RH265_PEL*)d->pl[0] + y * d->strd[0] + x;
      if (beta)
         RH265_FN(luma_edge)(pix, down ? 1 : d->strd[0],
               down ? d->strd[0] : 1, beta, tc, kp, kq);
   }

   if (sps->chroma_format_idc && (bs0 == 2 || bs1 == 2))
   {
      int hshift = sps->chroma_format_idc != 3;
      int vshift = sps->chroma_format_idc == 1;
      /* across the edge and along it */
      int across = down ? hshift : vshift, along = down ? vshift : hshift;
      int i, tcc[2];
      if ((down ? x : y) & ((8 << across) - 1))
         return;
      tcc[0] = RH265_FN(deblock_chroma_tc)(d, qp, 1, tc_off);
      tcc[1] = RH265_FN(deblock_chroma_tc)(d, qp, 2, tc_off);
      if (!(tcc[0] | tcc[1]))
         return;
      /* where chroma has half the lines, four of them make a segment
       * under the whole block, with the strength at its start */
      for (i = 0; i < (along ? 1 : 2); i++)
         if ((i ? bs1 : bs0) == 2)
         {
            RH265_PEL *seg[2];
            int at  = (y >> vshift) * d->strd[1] + (x >> hshift)
                  + 4 * i * (down ? d->strd[1] : 1);
            seg[0]  = (RH265_PEL*)d->pl[1] + at;
            seg[1]  = (RH265_PEL*)d->pl[2] + at;
            RH265_FN(chroma_edge)(seg, down ? 1 : d->strd[1],
                  down ? d->strd[1] : 1, tcc, kp, kq);
         }
   }
}

/* Deblock the luma lines [y_lo, y_hi) - y_lo a multiple of 8 - and
 * the chroma under them: the vertical edges of those lines, then the
 * horizontal edges at and below y_lo, the one at y_lo included. Done
 * band by band from the top this is the picture's filter to the
 * sample: a horizontal edge reads only lines whose vertical edges the
 * band, or the one above it, has already filtered, and a band's
 * horizontal edges reach no line the band below still has to filter
 * vertically. The edges of one direction are 8 samples apart and reach
 * 4 to either side, so they go in any order. */
static void RH265_FN(deblock_rows)(rh265_dec *d, int y_lo, int y_hi)
{
   int w = d->sps->width;
   int x, y;

   /* the only slice's, or else each CTB has its own */
   if (d->sh.deblocking_filter_disabled && !d->slice_seq)
      return;
   if (y_hi > d->sps->height)
      y_hi = d->sps->height;

   for (y = y_lo; y < y_hi; y += 8)
   {
      const uint8_t *bs = d->vedge + (y >> 2) * d->w4;
      for (x = 8; x < w; x += 8)
      {
         int bs0 = bs[x >> 2], bs1 = bs[(x >> 2) + d->w4];
         if (bs0 | bs1)
            RH265_FN(deblock_edge)(d, x, y, 1, bs0, bs1);
      }
   }
   for (y = (y_lo < 8) ? 8 : y_lo; y < y_hi; y += 8)
   {
      const uint8_t *bs = d->hedge + (y >> 2) * d->w4;
      for (x = 0; x < w; x += 8)
      {
         int bs0 = bs[x >> 2], bs1 = bs[(x >> 2) + 1];
         if (bs0 | bs1)
            RH265_FN(deblock_edge)(d, x, y, 0, bs0, bs1);
      }
   }
}

static void RH265_FN(deblock_frame)(rh265_dec *d)
{
   RH265_FN(deblock_rows)(d, 0, d->sps->height);
}

/* Edge offset for the samples @x to @xe of a CTB's row @y, looking at
 * each whether its neighbours are to be had: they may be outside the
 * picture, or in a slice or tile that filters do not cross */
static void RH265_FN(sao_edge_checked)(rh265_dec *d, const RH265_PEL *s,
      int src_stride, RH265_PEL *dst, int c_idx, int rx, int ry, int shift,
      int vshift, int x0, int y0, int dx, int dy, const int16_t *off,
      int byp, int y, int x, int xe)
{
   for (; x < xe; x++)
   {
      int px = x0 + x, py = y0 + y;
      int a, b, cval, edge;
      if (byp && d->bypm[((py << vshift) >> 3) * d->w8 + ((px << shift) >> 3)])
         continue;               /* a transquant-bypass CU's sample */
      if (px + dx < 0 || px + dx >= d->pw[c_idx] ||
          py + dy < 0 || py + dy >= d->ph[c_idx] ||
          px - dx < 0 || px - dx >= d->pw[c_idx] ||
          py - dy < 0 || py - dy >= d->ph[c_idx])
         continue;
      if (d->slice_seq || d->pps->tiles_enabled)
      {
         /* 8.7.3: a forbidden slice/tile neighbour leaves the
          * edge-offset sample unchanged. */
         int cc = ry * d->sps->ctb_w + rx;
         int lshift = shift;
         int na = (((py + dy) << vshift) >> d->sps->log2_ctb)
                * d->sps->ctb_w
                + (((px + dx) << lshift) >> d->sps->log2_ctb);
         int nb = (((py - dy) << vshift) >> d->sps->log2_ctb)
                * d->sps->ctb_w
                + (((px - dx) << lshift) >> d->sps->log2_ctb);
         if (!rh265_filter_avail(d, na, cc) ||
             !rh265_filter_avail(d, nb, cc))
            continue;
      }
      cval = s[x];
      a = s[x + dy * src_stride + dx];
      b = s[x - dy * src_stride - dx];
      edge = 2 + ((cval > a) - (cval < a)) + ((cval > b) - (cval < b));
      if (edge == 2)
         continue;
      if (edge < 2)
         edge++;             /* 0->1, 1->2 */
      /* offsets: index 1..4 -> off[0..3], 3 and 4 negated */
      dst[x] = RH265_FN(clip_pel)(cval + off[edge - 1]);
   }
}

/* The same where they all are: @n samples of a row */
static void RH265_FN(sao_edge_row)(RH265_PEL *dst, const RH265_PEL *s,
      int next, const int16_t *off, int n)
{
   int x = 0;
#ifdef RH265_BDVEC
   const rh265_v16 o0 = RH265_SET(off[0]), o1 = RH265_SET(off[1]);
   const rh265_v16 o2 = RH265_SET(off[2]), o3 = RH265_SET(off[3]);
   for (; x + 8 <= n; x += 8)
   {
      rh265_v16 c = rh265_ld_n(s, x, RH265_WIDE, 8);
      rh265_v16 a = rh265_ld_n(s, x + next, RH265_WIDE, 8);
      rh265_v16 b = rh265_ld_n(s, x - next, RH265_WIDE, 8);
      /* how many neighbours are below less how many are above: a
       * comparison that holds is -1 */
      rh265_v16 e = RH265_SUB(
            RH265_ADDS(RH265_GT(a, c), RH265_GT(b, c)),
            RH265_ADDS(RH265_GT(c, a), RH265_GT(c, b)));
      rh265_v16 v = RH265_OR(
            RH265_OR(RH265_AND(RH265_EQ(e, RH265_SET(-2)), o0),
                     RH265_AND(RH265_EQ(e, RH265_SET(-1)), o1)),
            RH265_OR(RH265_AND(RH265_EQ(e, RH265_SET(1)),  o2),
                     RH265_AND(RH265_EQ(e, RH265_SET(2)),  o3)));
      c = RH265_ADDS(c, v);
      c = RH265_MAX(RH265_MIN(c, RH265_SET(RH265_PIX_MAX)), RH265_SET(0));
      rh265_st_n(dst, x, c, RH265_WIDE, 8);
   }
#endif
   for (; x < n; x++)
   {
      int c = s[x], a = s[x + next], b = s[x - next];
      int e = ((c > a) - (c < a)) + ((c > b) - (c < b));
      if (e)
         dst[x] = RH265_FN(clip_pel)(c + off[e < 0 ? e + 2 : e + 1]);
   }
}

/* @src holds the deblocked, pre-SAO samples from picture row @src_y0
 * down, at @src_stride: a band of one CTB row with a line above and
 * below, not a copy of the picture. */
static void RH265_FN(sao_ctb)(rh265_dec *d, const RH265_PEL *src,
      int src_stride, int src_y0,
      int c_idx, int rx, int ry)
{
   const rh265_sao_params *sao = &d->sao[ry * d->sps->ctb_w + rx];
   int shift = c_idx && d->sps->chroma_format_idc != 3;
   int vshift = shift && d->sps->chroma_format_idc != 2;
   int ctb = 1 << (d->sps->log2_ctb - shift);
   int x0 = rx << (d->sps->log2_ctb - shift);
   int y0 = ry << (d->sps->log2_ctb - vshift);
   int w = rh265_min(ctb, d->pw[c_idx] - x0);
   int h = rh265_min(1 << (d->sps->log2_ctb - vshift), d->ph[c_idx] - y0);
   RH265_PEL *dst = (RH265_PEL*)d->pl[c_idx]
         + y0 * d->strd[c_idx] + x0;
   const RH265_PEL *s = src + (y0 - src_y0) * src_stride + x0;
   int x, y;
   int byp = d->pps->transquant_bypass_enabled || d->sps->pcm_filter_disabled;

   if (sao->type_idx[c_idx] == 1)
   {
      /* band offset */
      int16_t band[32];
      int k;
      memset(band, 0, sizeof(band));
      for (k = 0; k < 4; k++)
         band[(sao->band_pos[c_idx] + k) & 31] = (int16_t)(sao->off[c_idx][k] * (1 << d->pps->sao_offset_scale[c_idx != 0]));
      for (y = 0; y < h; y++)
      {
         x = 0;
#ifdef RH265_BDVEC
         if (!byp)
         {
            const rh265_v16 pos = RH265_SET(sao->band_pos[c_idx]);
            for (; x + 8 <= w; x += 8)
            {
               rh265_v16 v = rh265_ld_n(s, y * src_stride + x, RH265_WIDE, 8);
               rh265_v16 b = RH265_AND(RH265_SUB(
                        RH265_SRA(v, RH265_BD - 5), pos), RH265_SET(31));
               rh265_v16 o = RH265_SET(0);
               for (k = 0; k < 4; k++)
                  o = RH265_OR(o, RH265_AND(RH265_EQ(b, RH265_SET(k)),
                           RH265_SET(band[(sao->band_pos[c_idx] + k) & 31])));
               v = RH265_ADDS(v, o);
               v = RH265_MAX(RH265_MIN(v, RH265_SET(RH265_PIX_MAX)), RH265_SET(0));
               rh265_st_n(dst, y * d->strd[c_idx] + x, v, RH265_WIDE, 8);
            }
         }
#endif
         for (; x < w; x++)
         {
            if (byp && d->bypm[(((y0 + y) << vshift) >> 3) * d->w8
                     + (((x0 + x) << shift) >> 3)])
               continue;               /* a transquant-bypass CU's sample */
            dst[y * d->strd[c_idx] + x] = RH265_FN(clip_pel)(
                  s[y * src_stride + x] + band[s[y * src_stride + x] >> (RH265_BD - 5)]);
         }
      }
   }
   else if (sao->type_idx[c_idx] == 2)
   {
      /* edge offset; samples whose neighbours leave the picture keep
       * their value (loop-filter-across-slices is moot with one slice) */
      int dx = rh265_sao_eo_dx[sao->eo_class[c_idx]];
      int dy = rh265_sao_eo_dy[sao->eo_class[c_idx]];
      /* Neighbours inside the CTB are always to be had, and where no
       * slice or tile ends, so are those inside the picture: only the
       * samples at the border are looked at one by one. */
      int strict = d->slice_seq || d->pps->tiles_enabled;
      int lo = dx && (strict || !x0) ? 1 : 0;
      int hi = dx && (strict || x0 + w >= d->pw[c_idx]) ? w - 1 : w;
      int16_t off[4];
      for (x = 0; x < 4; x++)
         off[x] = (int16_t)(sao->off[c_idx][x] * (1 << d->pps->sao_offset_scale[c_idx != 0]));
      if (hi < lo)
         hi = lo;
      for (y = 0; y < h; y++)
      {
         int from = lo, to = hi;
         const RH265_PEL *row = s + y * src_stride;
         RH265_PEL *out       = dst + y * d->strd[c_idx];
         if (byp || (dy && (strict ? !y || y == h - 1
                     : !(y0 + y) || y0 + y == d->ph[c_idx] - 1)))
            from = to = w;
         RH265_FN(sao_edge_checked)(d, row, src_stride, out, c_idx, rx, ry,
               shift, vshift, x0, y0, dx, dy, off, byp, y, 0, from);
         RH265_FN(sao_edge_row)(out + from, row + from, dy * src_stride + dx,
               off, to - from);
         RH265_FN(sao_edge_checked)(d, row, src_stride, out, c_idx, rx, ry,
               shift, vshift, x0, y0, dx, dy, off, byp, y, to, w);
      }
   }
}

/* SAO over CTB row @ry. Rows go in order from the top, each after the
 * deblocking of the row below it has run, since the row's last line
 * reads the line under it as deblocked. The band buffers are sized
 * on the first row. */
static int RH265_FN(sao_row)(rh265_dec *d, int ry)
{
   const rh265_sps *sps = d->sps;
   int c_idx, rx;
   /* SAO reads the deblocked samples around each one and writes in
    * place, so the CTB row being filtered - and the line above, which
    * the previous row's pass has already changed, and the line below,
    * which the next row's has not - is read from a band copied ahead
    * of the pass: one CTB row and two lines, kept with the decoder,
    * rather than the whole picture copied and freed per picture. The
    * line above comes from the previous band, where it is still
    * pre-SAO; the rest from the picture. */
   for (c_idx = 0; c_idx < (sps->chroma_format_idc ? 3 : 1); c_idx++)
   {
      int shift  = c_idx && sps->chroma_format_idc == 1;
      int ctb    = 1 << (sps->log2_ctb - shift);
      size_t row = (size_t)d->strd[c_idx] * sizeof(RH265_PEL);
      size_t cap = row * (size_t)(ctb + 2);
      if (d->sao_band_cap[c_idx] < cap)
      {
         void *b = realloc(d->sao_band[c_idx], cap);
         if (!b)
            return -1;
         d->sao_band[c_idx]     = b;
         d->sao_band_cap[c_idx] = cap;
      }
   }
   {
      for (c_idx = 0; c_idx < (sps->chroma_format_idc ? 3 : 1); c_idx++)
      {
         int shift  = c_idx && sps->chroma_format_idc == 1;
         int ctb    = 1 << (sps->log2_ctb - shift);
         int y0     = ry << (sps->log2_ctb - shift);
         int h      = rh265_min(ctb, d->ph[c_idx] - y0);
         int below  = (y0 + h < d->ph[c_idx]) ? 1 : 0;
         size_t row = (size_t)d->strd[c_idx] * sizeof(RH265_PEL);
         uint8_t *band = (uint8_t*)d->sao_band[c_idx];
         const uint8_t *pic = d->pl[c_idx];
         if (ry > 0)
         {
            /* the line above: the previous band's last CTB line,
             * still as deblocked */
            int hp = rh265_min(ctb, d->ph[c_idx] - (y0 - ctb));
            memmove(band, band + (size_t)hp * row, row);
         }
         memcpy(band + row, pic + (size_t)y0 * row, row * (size_t)(h + below));
      }
      for (rx = 0; rx < sps->ctb_w; rx++)
         for (c_idx = 0; c_idx < (sps->chroma_format_idc ? 3 : 1); c_idx++)
         {
            int shift = c_idx && sps->chroma_format_idc == 1;
            int y0    = ry << (sps->log2_ctb - shift);
            RH265_FN(sao_ctb)(d, (const RH265_PEL*)d->sao_band[c_idx],
                  d->strd[c_idx], y0 - 1, c_idx, rx, ry);
         }
   }
   return 0;
}

static int RH265_FN(sao_frame)(rh265_dec *d)
{
   const rh265_sps *sps = d->sps;
   int rx, ry;
   int need = 0;
   for (ry = 0; ry < sps->ctb_h && !need; ry++)
      for (rx = 0; rx < sps->ctb_w && !need; rx++)
      {
         const rh265_sao_params *p = &d->sao[ry * sps->ctb_w + rx];
         if (p->type_idx[0] || p->type_idx[1] || p->type_idx[2])
            need = 1;
      }
   if (!need)
      return 0;
   for (ry = 0; ry < sps->ctb_h; ry++)
      if (RH265_FN(sao_row)(d, ry) < 0)
         return -1;
   return 0;
}
static const rh265_bd_fns RH265_FN(kernels) = {
   RH265_FN(intra_pred), RH265_FN(add_residual), RH265_FN(mc_pu),
   RH265_FN(deblock_frame), RH265_FN(sao_frame),
   RH265_FN(deblock_rows), RH265_FN(sao_row)
};

#undef RH265_MC_FRAC
#undef RH265_PIX_MAX
#undef RH265_HALF
#undef RH265_IM
#undef RH265_IMF
#undef RH265_IMO
#undef RH265_BDVEC
#undef RH265_WIDE
