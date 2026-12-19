/* QDesign Music 2 mono intra packets, 128 samples per transform hop.
 * Spectral contributions are scheduled into future hops at parse time,
 * so no allocation or variable-size tone list is needed during playback. */
#ifndef RQDM2_H
#define RQDM2_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rqdm2_tables.h"

typedef struct
{
   float r, i;
} qd_complex;
typedef struct
{
   qd_complex bins[33][128], tmp[256];
   float overlap[128], history[16][32];
   float cosine[512], matrix[32][16], noise[3840];
   int16_t pcm[2048];
   uint32_t next;
} rqdm2;
typedef struct
{
   const uint8_t *data;
   int pos, end;
} qd_bits;

static int qd_get(qd_bits *b, int n)
{
   int a = 0, i;
   for (i = 0; i < n; i++, b->pos++)
      if (b->pos < b->end)
         a |= ((b->data[b->pos / 8] >> (b->pos % 8)) & 1) << i;
   return a;
}

static int qd_code(qd_bits *b, int table)
{
   int k = qd_root[table];
   do
   {
      k = qd_tree[k + qd_get(b, 1)];
      if (!k)
      {
         b->pos = b->end + 32;
         return 0;
      }
   } while (k > 0);
   if (k == -1)
      return qd_get(b, 1 + qd_get(b, 3));
   return -2 - k;
}

static rqdm2 *qd_open(void)
{
   rqdm2 *q = (rqdm2 *)calloc(1, sizeof(*q));
   unsigned seed = 0;
   int i, j;
   if (!q)
      return NULL;
   for (i = 0; i < 512; i++)
      q->cosine[i] = (float)cos(i * 3.141592653589793 / 256);
   for (i = 0; i < 32; i++)
      for (j = 0; j < 16; j++)
         q->matrix[i][j] = q->cosine[((16 + i * 2) * (2 * j + 1) * 4) & 511];
   for (i = 0; i < 3840; i++)
   {
      seed = seed * 214013u + 2531011u;
      q->noise[i] = (((int)(seed >> 16) & 32767) - 16384) * (1.3f / 16384);
   }
   return q;
}

/* A skip to a packet needs two previous packets for the longest
 * (31-hop) envelope and the final transform overlap. */
static void qd_reset(rqdm2 *q, uint32_t packet)
{
   memset(q->bins, 0, sizeof(q->bins));
   memset(q->history, 0, sizeof(q->history));
   memset(q->overlap, 0, sizeof(q->overlap));
   q->next = packet > 2 ? packet - 2 : 0;
}

static void qd_add(qd_complex *z, float a, float b, float w)
{
   z->r += a * w;
   z->i += b * w;
}

static void qd_tone(rqdm2 *q, int bits, int start, int freq, int amp, int phase)
{
   /* Group spacing also sets the half duration in hops. The first
    * tone starts two hops after the packet boundary. */
   int step = 1 << bits, bin = freq >> bits, i;
   float gain = qd_scale[amp & 63];
   if (bin >= 128 || (bits && bin == 127))
      return;
   for (i = 1; i < 2 * step; i++)
   {
      qd_complex *z = &q->bins[start + 1 + i][bin];
      int angle = phase * 64;
      float a, b, scale = gain;
      if (bits)
      {
         angle += (i * (2 * freq + 1) * (128 / step) - 256 * bin - 128);
         scale *= 0.5f - 0.5f * q->cosine[(i * 256 / step) & 511];
      }
      a = scale * q->cosine[angle & 511];
      b = scale * q->cosine[(angle - 128) & 511];
      if (bits <= 1 || bin >= 60)
      {
         qd_add(z, a, b, 1);
         if (bin < 127)
            qd_add(z + 1, a, b, -1);
      }
      else
      {
         const float *f = qd_shape + 5 * ((4 - bits) * 16 + freq % step);
         qd_add(z + (bin ? -1 : 1), a, bin ? b : -b, f[3] - f[0]);
         qd_add(z + (bin >= 2 ? -2 : 2 - 2 * bin), a, bin >= 2 ? b : -b, -f[4]);
         qd_add(z, a, b, 1 - f[2] - f[3]);
         qd_add(z + 1, a, b, f[1] + f[4] - 1);
         qd_add(z + 2, a, b, f[0] - f[1]);
         qd_add(z + 3, a, b, f[2]);
      }
   }
}

static int qd_group(rqdm2 *q, qd_bits *b, int bits)
{
   int freq = 1, start = 0;
   while (start < 16 && b->pos < b->end)
   {
      int idx = qd_code(b, bits), n = idx / 4, delta, amp, phase;
      if (n > 16)
         return 0;
      delta = ((4 + idx % 4) << n) - 4 + qd_get(b, n);
      if (delta < 2)
      {
         start += (delta ? 8 : 1) << bits;
         freq = 1;
         continue;
      }
      freq += delta - 2;
      if (freq >= 2048)
         break;
      amp = qd_code(b, 5);
      phase = qd_get(b, 3);
      if (b->pos > b->end + 7)
         return 0;
      qd_tone(q, bits, start, freq++, amp, phase);
   }
   return 1;
}

/* Type 9 describes eight interpolated noise levels per frequency band. */
static int qd_grid(qd_bits *b, int levels[7][8])
{
   int row;
   for (row = 0; row < 7 && b->end - b->pos >= 15; row++)
   {
      int last = qd_code(b, 6), k = 1;
      levels[row][0] = last;
      while (k < 8)
      {
         int len = 1 + qd_code(b, 7), code = qd_code(b, 8), i;
         int diff = code & 1 ? (code + 1) / 2 : -code / 2;
         if (k + len > 8 || b->pos > b->end + 7)
            return 0;
         for (i = 1; i <= len; i++)
            levels[row][k++] = last + i * diff / len;
         last += diff;
      }
   }
   return 1;
}

/* Polyphase synthesis, retaining every second output at half rate. */
static void qd_noise(rqdm2 *q, int levels[7][8], float *dst, int t)
{
   static const float atten[6] = {0, 0, .3f, .4f, .5f, .7f};
   float band[16];
   int i, j;
   for (i = 0; i < 16; i++)
   {
      int gain = 0;
      unsigned index = (q->next % 15 * 2048 + i * 128 + t) % 3840;
      for (j = 0; j < 7; j++)
         gain += levels[j][t / 16] * qd_weight[16 * j + i];
      band[i] = gain < 0 ? 0
                         : q->noise[index] * qd_scale[(gain / 256) & 63] *
                                 (i < 6 ? atten[i] : 1);
   }
   for (i = 0; i < 32; i++)
   {
      float sum = 0;
      for (j = 0; j < 16; j++)
         sum += band[j] * q->matrix[i][j];
      q->history[t & 15][i] = sum;
   }
   for (i = 0; i < 16; i++)
   {
      float sum = 0;
      for (j = 0; j < 16; j++)
         sum += q->history[(t + 16 - j) & 15][i + 16 * (j & 1)] *
                qd_window[16 * j + i];
      dst[i] += sum * .5f;
   }
}

/* Unnormalised inverse transform of a conjugate-symmetric spectrum. */
static void qd_transform(rqdm2 *q, int hop, float *dst)
{
   int i, j, k, n;
   qd_complex *a = q->tmp;
   for (i = 0, j = 0; i < 256; i++)
   {
      int mask = 128;
      a[j] = q->bins[hop][i < 128 ? i : (256 - i) & 127];
      if (i == 128)
         a[j].r = 0;
      if (i >= 128)
         a[j].i = -a[j].i;
      if (!i || i == 128)
         a[j].i = 0;
      while (mask && (j & mask))
      {
         j ^= mask;
         mask >>= 1;
      }
      j |= mask;
   }
   for (n = 1; n < 256; n *= 2)
      for (k = 0; k < n; k++)
      {
         int phase = k * 256 / n;
         float c = q->cosine[phase], s = q->cosine[(phase - 128) & 511];
         for (i = k; i < 256; i += 2 * n)
         {
            float r = c * a[i + n].r - s * a[i + n].i;
            float im = s * a[i + n].r + c * a[i + n].i;
            a[i + n].r = a[i].r - r;
            a[i + n].i = a[i].i - im;
            a[i].r += r;
            a[i].i += im;
         }
      }
   for (i = 0; i < 128; i++)
   {
      dst[i] = q->overlap[i] + a[i].r * .5f;
      q->overlap[i] = a[i + 128].r * .5f;
   }
}

static int qd_decode(rqdm2 *q, const uint8_t *p, size_t size)
{
   int levels[7][8] = {{0}};
   size_t pos = 0;
   int i, j, have = 0, noise = 0;
   if (!q || !p || size < 2 || size > 65535 || (p[0] & 127) < 2 || (p[0] & 127) > 3)
      return 0;
   pos = p[0] & 128 ? 3 : 2;
   if (size < pos || (pos == 3 ? p[1] * 256u + p[2] : p[1]) != size - pos)
      return 0;
   if ((p[0] & 127) == 2)
   {
      unsigned sum = 0;
      if (size - pos < 2)
         return 0;
      for (i = 0; i < (int)size; i++)
         sum += p[i];
      if ((sum - p[pos] * 257u - p[pos + 1] * 2u) & 65535)
         return 0;
      pos += 2;
   }
   while (pos + 1 < size && p[pos])
   {
      unsigned id = p[pos++], len = p[pos++];
      qd_bits b;
      if (id & 128)
      {
         if (pos >= size)
            return 0;
         len = len * 256 + p[pos++];
         id &= 127;
      }
      if (len > size - pos)
         return 0;
      b.data = p + pos;
      b.pos = 0;
      b.end = len * 8;
      pos += len;
      if (id == 9)
      {
         if (!qd_grid(&b, levels))
            return 0;
         noise = 1;
      }
      else if (id >= 18 && id <= 22)
      {
         if (!qd_group(q, &b, id - 18))
            return 0;
         have = 1;
      }
      else
         return 0;
   }
   if (!have)
      return 0;
   for (i = 0; i < 16; i++)
   {
      float out[128];
      qd_transform(q, i, out);
      if (noise)
         for (j = 0; j < 8; j++)
            qd_noise(q, levels, out + 16 * j, i * 8 + j);
      for (j = 0; j < 128; j++)
      {
         float v = out[j];
         if (fabs(v) > 27600)
         {
            double a = fabs(v) - 27600;
            float limit = a >= 8116 ? 32767 : (float)(27600 + 5167 * sin(a / 5167));
            v = v < 0 ? -limit : limit;
         }
         q->pcm[i * 128 + j] = (int16_t)v;
      }
   }
   memmove(q->bins, q->bins + 16, 17 * sizeof(q->bins[0]));
   memset(q->bins + 17, 0, 16 * sizeof(q->bins[0]));
   q->next++;
   return 1;
}
#endif
