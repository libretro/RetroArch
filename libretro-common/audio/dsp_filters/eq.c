/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (eq.c).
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

#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <filters.h>
#include <libretro_dspfilter.h>

#include "fft/fft.c"

/* The filter's response is real, so a stereo frame goes through the
 * transform as one complex value, left real and right imaginary, and the
 * two come out filtered and still apart: one transform each way for both
 * channels, read from and written to interleaved samples as they are. */

/* int16 path: a fixed-point mirror of the float FFT convolution. Samples
 * enter the transform in Q13, twiddles are Q30, and each butterfly stage
 * halves the whole block (tracking a shared exponent) when a value could
 * otherwise overflow, so precision follows the signal for any block size.
 * The overlap-add tail is kept in Q8. */
#define EQ_I16_IN_SHIFT 13
#define EQ_I16_LIMIT    ((int32_t)1 << 29)
#define EQ_I16_SAVE_MAX ((int32_t)1 << 30)

/* The most frames the audio driver passes at a time. The output has room
 * for them from the start, and grows only for a larger call. */
#define EQ_CALL_FRAMES 1024

struct eq_data
{
   fft_t *fft;
   /* Every array below except the output buffer is a view into this one
    * block. */
   uint8_t *arena;
   float *save;
   float *block;
   fft_complex_t *filter;
   fft_complex_t *fftblock;
   int16_t *block_i;
   int32_t *save_i;
   int32_t *work_i;
   int32_t *filter_i;
   int32_t *twiddle_i;
   /* Whole blocks out, float or int16: only one of the two runs in a
    * call, and what the last one handed out has been used by then. */
   void *buffer;
   size_t buffer_cap;
   unsigned block_size;
   unsigned block_ptr;
   unsigned block_ptr_i;
   unsigned fft_log2;
   int filter_exp;
};

struct eq_gain
{
   float freq;
   float gain; /* Linear. */
};

/* Makes room for that many blocks out; the capacity counts bytes. */
static int eq_reserve(struct eq_data *eq, size_t blocks, size_t elem)
{
   void *p;
   size_t need = blocks * eq->block_size * 2 * elem;
   if (need <= eq->buffer_cap)
      return 1;
   /* Nothing in it is kept from call to call. */
   if (!(p = malloc(need)))
      return 0;
   free(eq->buffer);
   eq->buffer     = p;
   eq->buffer_cap = need;
   return 1;
}

static void eq_free(void *data)
{
   struct eq_data *eq = (struct eq_data*)data;
   if (!eq)
      return;

   fft_free(eq->fft);
   free(eq->arena);
   free(eq->buffer);
   free(eq);
}

/* Convolves one full input block, emitting block_size frames to out. */
static void eq_block(struct eq_data *eq, float *out, const float *in)
{
   unsigned i;
   unsigned len = eq->block_size * 2;
   const float *res;

   fft_process_forward_padded(eq->fft, eq->fftblock, (const fft_complex_t*)in);
   res = (const float*)fft_process_inverse_filtered(eq->fft,
         eq->fftblock, eq->filter);

   /* Overlap add method, so add in saved block now. */
   for (i = 0; i < len; i++)
      out[i]      = res[i] + eq->save[i];
   /* Save block for later. */
   memcpy(eq->save, res + len, len * sizeof(float));
}

static void eq_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   float *out;
   struct eq_data *eq    = (struct eq_data*)data;
   const float *in       = input->samples;
   unsigned input_frames = input->frames;
   size_t blocks         = ((size_t)eq->block_ptr + input_frames) / eq->block_size;

   output->samples       = input->samples;
   output->frames        = 0;
   if (!eq_reserve(eq, blocks, sizeof(float)))
   {
      output->frames     = input->frames;
      return;
   }
   out = (float*)eq->buffer;
   if (blocks)
      output->samples    = out;

   while (input_frames)
   {
      const float *block   = in;
      unsigned write_avail = eq->block_size - eq->block_ptr;

      if (input_frames < write_avail)
         write_avail = input_frames;

      /* A block that is whole in the input is read there. */
      if (write_avail < eq->block_size)
      {
         memcpy(eq->block + eq->block_ptr * 2, in,
               write_avail * 2 * sizeof(float));
         block = eq->block;
      }

      in            += write_avail * 2;
      input_frames  -= write_avail;
      eq->block_ptr += write_avail;

      if (eq->block_ptr == eq->block_size)
      {
         eq_block(eq, out, block);
         out            += eq->block_size * 2;
         output->frames += eq->block_size;
         eq->block_ptr   = 0;
      }
   }
}

static INLINE int64_t eq_rsh(int64_t v, unsigned s)
{
   int64_t h;
   if (!s)
      return v;
   h = (int64_t)1 << (s - 1);
   return (v >= 0) ? ((v + h) >> s) : -(((-v) + h) >> s);
}

/* eq_rsh(v, 30) for the butterflies' products, and eq_rsh(v, 1) for an
 * int32 value, without a branch: rounding half away from zero is
 * floor((v + h - (v < 0)) / 2^s) (v >> 63 being -1 or 0), and halving is v / 2 rounded down
 * plus one for odd positive v. Both take >> of a negative value as the
 * arithmetic shift it is on every target this builds for (as the lane
 * code elsewhere does); they make the same numbers as eq_rsh. */
static INLINE int32_t eq_rsh30(int64_t v)
{
   return (int32_t)((v + ((int64_t)1 << 29) + (v >> 63)) >> 30);
}

/* The same, spelled differently for the imaginary part, so GCC on
 * AArch64 does not pair the two into a vector, moving both products
 * from general to vector registers and back for one add and shift. */
static INLINE int32_t eq_rsh30_alt(int64_t v)
{
   return (int32_t)((v + ((int64_t)1 << 29) - (v < 0)) >> 30);
}

static INLINE int32_t eq_half32(int32_t v)
{
   return (v >> 1) + (v & 1 & (int32_t)(v >= 0));
}

/* 1 when v is outside (-2^29, 2^29), the range the butterflies keep
 * every value in: |v| >= EQ_I16_LIMIT. */
#define EQ_I16_OVER(v) ((uint32_t)(v) + (uint32_t)(EQ_I16_LIMIT - 1) \
      > (uint32_t)(2 * EQ_I16_LIMIT - 2))

/* In-place radix-2 transform on interleaved Q-format complex values in
 * bit-reversed order; dir is -1 forward and +1 inverse, matching the
 * float butterflies. *exp gains one for every halving. step is 1, or 2
 * when the caller has done the first pass. */
static void eq_fft_i(const struct eq_data *eq, int32_t *x, int dir, int *exp,
      unsigned step)
{
   unsigned i, j;
   unsigned n        = eq->fft->size;
   const int32_t *tw = eq->twiddle_i + 2 * (size_t)n;
   unsigned over     = 0;

   for (i = 0; i < 2 * n; i++)
      over |= EQ_I16_OVER(x[i]);

   for (; step < n; step <<= 1)
   {
      ptrdiff_t wstep = 2 * (ptrdiff_t)((int)n * dir / (int)step);
      /* |a| + |w * b| stays below 2^31 while every value is below 2^29. */
      if (over)
      {
         for (i = 0; i < 2 * n; i++)
            x[i] = eq_half32(x[i]);
         (*exp)++;
      }
      over = 0;
      for (i = 0; i < n; i += step << 1)
      {
         const int32_t *w = tw + wstep;
         int32_t *a       = x + 2 * i;
         int32_t *b       = x + 2 * (i + step);
         /* The first twiddle is (2^30, 0) exactly, so its products
          * round back to b itself. */
         {
            int32_t a0 = a[0], a1 = a[1];
            int32_t b0 = b[0], b1 = b[1];
            b[0]       = a0 - b0;
            b[1]       = a1 - b1;
            a[0]       = a0 + b0;
            a[1]       = a1 + b1;
            over |= EQ_I16_OVER(a[0]) | EQ_I16_OVER(a[1])
                  | EQ_I16_OVER(b[0]) | EQ_I16_OVER(b[1]);
         }
         a += 2;
         b += 2;
         for (j = 1; j < step; j++, w += wstep, a += 2, b += 2)
         {
            int32_t tr = eq_rsh30((int64_t)w[0] * b[0]
                  - (int64_t)w[1] * b[1]);
            int32_t ti = eq_rsh30_alt((int64_t)w[0] * b[1]
                  + (int64_t)w[1] * b[0]);
            int32_t a0 = a[0], a1 = a[1];
            b[0]       = a0 - tr;
            b[1]       = a1 - ti;
            a[0]       = a0 + tr;
            a[1]       = a1 + ti;
            over |= EQ_I16_OVER(a[0]) | EQ_I16_OVER(a[1])
                  | EQ_I16_OVER(b[0]) | EQ_I16_OVER(b[1]);
         }
      }
   }
}

/* Multiplies the spectrum by the filter and renormalises the products
 * below 2^29, folding the scale into *exp. */
static void eq_spectrum_mul_i(const struct eq_data *eq, int32_t *x, int *exp)
{
   unsigned i, shift = 0;
   unsigned n        = eq->fft->size;
   const int32_t *h  = eq->filter_i;
   uint64_t m        = 0;

   for (i = 0; i < n; i++)
   {
      int64_t re = (int64_t)x[2 * i] * h[2 * i] - (int64_t)x[2 * i + 1] * h[2 * i + 1];
      int64_t im = (int64_t)x[2 * i] * h[2 * i + 1] + (int64_t)x[2 * i + 1] * h[2 * i];
      m |= (uint64_t)(re < 0 ? -re : re) | (uint64_t)(im < 0 ? -im : im);
   }
   while ((m >> shift) >= (uint64_t)EQ_I16_LIMIT)
      shift++;
   for (i = 0; i < n; i++)
   {
      int64_t re = (int64_t)x[2 * i] * h[2 * i] - (int64_t)x[2 * i + 1] * h[2 * i + 1];
      int64_t im = (int64_t)x[2 * i] * h[2 * i + 1] + (int64_t)x[2 * i + 1] * h[2 * i];
      x[2 * i]     = (int32_t)eq_rsh(re, shift);
      x[2 * i + 1] = (int32_t)eq_rsh(im, shift);
   }
   *exp += eq->filter_exp + (int)shift;
}

/* value * 2^shift as a saturated Q8 sample. */
static INLINE int32_t eq_to_q8(int32_t v, int shift)
{
   int64_t r;
   if (shift >= 0)
   {
      if (shift > 32)
         shift = 32;
      r = (int64_t)v * ((int64_t)1 << shift);
   }
   else
      r = eq_rsh(v, (unsigned)(-shift > 62 ? 62 : -shift));
   if (r > EQ_I16_SAVE_MAX)
      return EQ_I16_SAVE_MAX;
   if (r < -EQ_I16_SAVE_MAX)
      return -EQ_I16_SAVE_MAX;
   return (int32_t)r;
}

/* eq_block for int16. */
static void eq_block_i16(struct eq_data *eq, int16_t *out, const int16_t *in)
{
   int shift;
   unsigned i;
   unsigned n                = eq->fft->size;
   unsigned len              = eq->block_size * 2;
   const unsigned *bitinv    = eq->fft->bitinverse_buffer;
   int32_t *x                = eq->work_i;
   int exp                   = -EQ_I16_IN_SHIFT;

   /* The second half of the transform is zero, so the first pass only
    * repeats each value; see fft_process_forward_padded. */
   for (i = 0; i < eq->block_size; i++)
   {
      int32_t *pair = x + 2 * bitinv[i];
      int32_t l     = (int32_t)in[2 * i]     * (1 << EQ_I16_IN_SHIFT);
      int32_t r     = (int32_t)in[2 * i + 1] * (1 << EQ_I16_IN_SHIFT);
      pair[0]       = l;
      pair[1]       = r;
      pair[2]       = l;
      pair[3]       = r;
   }
   eq_fft_i(eq, x, -1, &exp, 2);
   eq_spectrum_mul_i(eq, x, &exp);
   /* The inverse runs in natural order in place, so reorder first. */
   for (i = 0; i < n; i++)
   {
      unsigned k = bitinv[i];
      if (k > i)
      {
         int32_t tr = x[2 * i], ti = x[2 * i + 1];
         x[2 * i]     = x[2 * k];
         x[2 * i + 1] = x[2 * k + 1];
         x[2 * k]     = tr;
         x[2 * k + 1] = ti;
      }
   }
   eq_fft_i(eq, x, 1, &exp, 1);

   /* Times 2^exp / n, in Q8. */
   shift = exp - (int)eq->fft_log2 + 8;
   for (i = 0; i < len; i++)
   {
      int64_t v     = (int64_t)eq_to_q8(x[i], shift) + eq->save_i[i];
      v             = eq_rsh(v, 8);
      out[i]        = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
      eq->save_i[i] = eq_to_q8(x[i + len], shift);
   }
}

static void eq_process_i16(void *data, struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   int16_t *out;
   struct eq_data *eq    = (struct eq_data*)data;
   const int16_t *in     = input->samples;
   unsigned input_frames = input->frames;
   size_t blocks         = ((size_t)eq->block_ptr_i + input_frames) / eq->block_size;

   output->samples       = input->samples;
   output->frames        = 0;
   if (!eq_reserve(eq, blocks, sizeof(int16_t)))
   {
      output->frames = input->frames;
      return;
   }
   out = (int16_t*)eq->buffer;
   if (blocks)
      output->samples = out;

   while (input_frames)
   {
      const int16_t *block = in;
      unsigned write_avail = eq->block_size - eq->block_ptr_i;
      if (input_frames < write_avail)
         write_avail = input_frames;

      if (write_avail < eq->block_size)
      {
         memcpy(eq->block_i + eq->block_ptr_i * 2, in,
               write_avail * 2 * sizeof(int16_t));
         block = eq->block_i;
      }

      in              += write_avail * 2;
      input_frames    -= write_avail;
      eq->block_ptr_i += write_avail;

      if (eq->block_ptr_i == eq->block_size)
      {
         eq_block_i16(eq, out, block);
         out            += eq->block_size * 2;
         output->frames += eq->block_size;
         eq->block_ptr_i = 0;
      }
   }
}

static int gains_cmp(const void *a_, const void *b_)
{
   const struct eq_gain *a = (const struct eq_gain*)a_;
   const struct eq_gain *b = (const struct eq_gain*)b_;
   if (a->freq < b->freq)
      return -1;
   if (a->freq > b->freq)
      return 1;
   return 0;
}

static void generate_response(fft_complex_t *response,
      const struct eq_gain *gains, unsigned num_gains, unsigned samples)
{
   unsigned i;

   float start_freq = 0.0f;
   float start_gain = 1.0f;

   float end_freq   = 1.0f;
   float end_gain   = 1.0f;

   if (num_gains)
   {
      end_freq = gains->freq;
      end_gain = gains->gain;
      num_gains--;
      gains++;
   }

   /* Create a response by linear interpolation between
    * known frequency sample points. */
   for (i = 0; i <= samples; i++)
   {
      float gain;
      float lerp = 0.5f;
      float freq = (float)i / samples;

      while (freq >= end_freq)
      {
         if (num_gains)
         {
            start_freq = end_freq;
            start_gain = end_gain;
            end_freq = gains->freq;
            end_gain = gains->gain;

            gains++;
            num_gains--;
         }
         else
         {
            start_freq = end_freq;
            start_gain = end_gain;
            end_freq = 1.0f;
            end_gain = 1.0f;
            break;
         }
      }

      /* Edge case where i == samples. */
      if (end_freq > start_freq)
         lerp = (freq - start_freq) / (end_freq - start_freq);
      gain = (1.0f - lerp) * start_gain + lerp * end_gain;

      response[i].real               = gain;
      response[i].imag               = 0.0f;
      response[2 * samples - i].real = gain;
      response[2 * samples - i].imag = 0.0f;
   }
}

static void create_filter(struct eq_data *eq, unsigned size_log2,
      struct eq_gain *gains, unsigned num_gains, double beta, const char *filter_path)
{
   int i;
   int half_block_size = eq->block_size >> 1;
   double window_mod   = 1.0 / kaiser_window_function(0.0, beta);
   fft_t *fft          = fft_new(size_log2);
   float *time_filter  = (float*)calloc(eq->block_size * 2 + 1, sizeof(*time_filter));
   (void)filter_path;
   if (!fft || !time_filter)
      goto end;

   /* Make sure bands are in correct order. */
   qsort(gains, num_gains, sizeof(*gains), gains_cmp);

   /* Compute desired filter response. */
   generate_response(eq->filter, gains, num_gains, half_block_size);

   /* Get equivalent time-domain filter. */
   fft_process_inverse(fft, time_filter, eq->filter, 1);

   /* ifftshift() to create the correct linear phase filter.
    * The filter response was designed with zero phase, which
    * won't work unless we compensate
    * for the repeating property of the FFT here
    * by flipping left and right blocks. */
   for (i = 0; i < half_block_size; i++)
   {
      float tmp = time_filter[i + half_block_size];
      time_filter[i + half_block_size] = time_filter[i];
      time_filter[i] = tmp;
   }

   /* Apply a window to smooth out the frequency response. */
   for (i = 0; i < (int)eq->block_size; i++)
   {
      /* Kaiser window. */
      double phase    = (double)i / eq->block_size;
      phase           = 2.0 * (phase - 0.5);
      time_filter[i] *= window_mod * kaiser_window_function(phase, beta);
   }

#ifdef DEBUG
   /* Debugging. */
   if (filter_path)
   {
      FILE *file = fopen(filter_path, "w");
      if (file)
      {
         for (i = 0; i < (int)eq->block_size - 1; i++)
            fprintf(file, "%.8f\n", time_filter[i + 1]);
         fclose(file);
      }
   }
#endif

   /* Padded FFT to create our FFT filter.
    * Make our even-length filter odd by discarding the first coefficient.
    * For some interesting reason, this allows us to design an odd-length linear phase filter.
    */
   fft_process_forward(eq->fft, eq->filter, time_filter + 1, 1);

end:
   fft_free(fft);
   free(time_filter);
}

/* Region spacing inside the arena, in bytes. */
#define EQ_ARENA_ALIGN 64
#define EQ_ARENA_NEXT(cur, bytes) \
   ((((cur) + (bytes) + EQ_ARENA_ALIGN - 1) / EQ_ARENA_ALIGN) * EQ_ARENA_ALIGN)

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float eq_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static void *eq_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   int size_log2;
   size_t save_len, block_len, fftblock_len, filter_len;
   size_t block_i_len, save_i_len, work_i_len, filter_i_len, twiddle_i_len;
   float beta;
   float *frequencies, *gain;
   unsigned num_freq, num_gain, i, size;
   struct eq_gain *gains      = NULL;
   char *filter_path          = NULL;
   float default_freq[2];
   const float default_gain[] = { 0.0f, 0.0f };
   struct eq_data *eq         = (struct eq_data*)calloc(1, sizeof(*eq));
   if (!eq)
      return NULL;
   /* 0 is what the rate is when the audio device never opened. */
   if (!info || info->input_rate < 1)
   {
      free(eq);
      return NULL;
   }

   default_freq[0] = 0.0f;
   default_freq[1] = info->input_rate;

   config->get_float(userdata, "window_beta", &beta, 4.0f);
   beta = eq_clampf(beta, 0.0f, 32.0f);

   config->get_int(userdata, "block_size_log2", &size_log2, 8);
   /* The shift, the arena, the FFT order and the block divisor all come
    * from this one value. */
   if (size_log2 < 4)
      size_log2 = 4;
   else if (size_log2 > 16)
      size_log2 = 16;
   size = 1 << size_log2;

   config->get_float_array(userdata, "frequencies", &frequencies, &num_freq, default_freq, 2);
   config->get_float_array(userdata, "gains", &gain, &num_gain, default_gain, 2);

   if (!config->get_string(userdata, "impulse_response_output", &filter_path, ""))
   {
      config->free(filter_path);
      filter_path = NULL;
   }

   num_gain = num_freq = MIN(num_gain, num_freq);

   if (!(gains = (struct eq_gain*)calloc(num_gain, sizeof(*gains))))
      goto error;

   for (i = 0; i < num_gain; i++)
   {
      gains[i].freq = eq_clampf(frequencies[i], 0.0f, (float)info->input_rate)
                    / (0.5f * info->input_rate);
      gains[i].gain = pow(10.0, eq_clampf(gain[i], -120.0f, 60.0f) / 20.0);
   }
   config->free(frequencies);
   config->free(gain);

   eq->block_size = size;

   /* The overlap-save state, the input block and the two FFT-domain
    * blocks come out of one zeroed arena, each region starting on a
    * 64-byte boundary. */
   save_len       = EQ_ARENA_NEXT(0,        size * 2 * sizeof(*eq->save));
   block_len      = EQ_ARENA_NEXT(save_len, size * 2 * sizeof(*eq->block));
   fftblock_len   = EQ_ARENA_NEXT(block_len, 2 * size * sizeof(*eq->fftblock));
   filter_len     = EQ_ARENA_NEXT(fftblock_len, 2 * size * sizeof(*eq->filter));
   /* int16 path: input block, Q8 overlap tail, transform scratch, filter
    * spectrum and the twiddle table for phases -n..n of the 2*size FFT. */
   block_i_len    = EQ_ARENA_NEXT(filter_len,   size * 2 * sizeof(int16_t));
   save_i_len     = EQ_ARENA_NEXT(block_i_len,  size * 2 * sizeof(int32_t));
   work_i_len     = EQ_ARENA_NEXT(save_i_len,   2 * size * 2 * sizeof(int32_t));
   filter_i_len   = EQ_ARENA_NEXT(work_i_len,   2 * size * 2 * sizeof(int32_t));
   twiddle_i_len  = EQ_ARENA_NEXT(filter_i_len, (4 * (size_t)size + 1) * 2 * sizeof(int32_t));
   if ((eq->arena = (uint8_t*)calloc(1, twiddle_i_len)))
   {
      eq->save      = (float*)(eq->arena);
      eq->block     = (float*)(eq->arena + save_len);
      eq->fftblock  = (fft_complex_t*)(eq->arena + block_len);
      eq->filter    = (fft_complex_t*)(eq->arena + fftblock_len);
      eq->block_i   = (int16_t*)(eq->arena + filter_len);
      eq->save_i    = (int32_t*)(eq->arena + block_i_len);
      eq->work_i    = (int32_t*)(eq->arena + save_i_len);
      eq->filter_i  = (int32_t*)(eq->arena + work_i_len);
      eq->twiddle_i = (int32_t*)(eq->arena + filter_i_len);
   }

   /* Use an FFT which is twice the block size with zero-padding
    * to make circular convolution => proper convolution.
    */
   eq->fft        = fft_new(size_log2 + 1);

   if (     !eq->fft || !eq->arena
         || !eq_reserve(eq, (size - 1 + EQ_CALL_FRAMES) / size, sizeof(float)))
      goto error;

   create_filter(eq, size_log2, gains, num_gain, beta, filter_path);
   config->free(filter_path);
   filter_path = NULL;

   /* int16 path: Q30 twiddles and a Q-scaled copy of the filter spectrum,
    * scaled so its largest component sits just under 2^30. */
   eq->fft_log2 = (unsigned)size_log2 + 1;
   {
      int k, e;
      int n      = (int)(2 * size);
      double big = 0.0;
      for (k = -n; k <= n; k++)
      {
         eq->twiddle_i[2 * (k + n)]     = (int32_t)floor(
               cos(M_PI * k / n) * 1073741824.0 + 0.5);
         eq->twiddle_i[2 * (k + n) + 1] = (int32_t)floor(
               sin(M_PI * k / n) * 1073741824.0 + 0.5);
      }
      for (k = 0; k < n; k++)
      {
         if (fabs(eq->filter[k].real) > big)
            big = fabs(eq->filter[k].real);
         if (fabs(eq->filter[k].imag) > big)
            big = fabs(eq->filter[k].imag);
      }
      frexp(big > 0.0 ? big : 1.0, &e);
      eq->filter_exp = e - 30;
      for (k = 0; k < n; k++)
      {
         eq->filter_i[2 * k]     = (int32_t)floor(
               ldexp(eq->filter[k].real, -eq->filter_exp) + 0.5);
         eq->filter_i[2 * k + 1] = (int32_t)floor(
               ldexp(eq->filter[k].imag, -eq->filter_exp) + 0.5);
         /* The float path's inverse leaves the division by its size to
          * the filter. */
         eq->filter[k].real /= n;
         eq->filter[k].imag /= n;
      }
   }

   free(gains);
   return eq;

error:
   free(gains);
   eq_free(eq);
   return NULL;
}

static const struct dspfilter_implementation eq_plug = {
   eq_init,
   eq_process,
   eq_free,

   DSPFILTER_API_VERSION,
   "Linear-Phase FFT Equalizer",
   "eq",

   eq_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation eq_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &eq_plug;
}

#undef dspfilter_get_implementation
