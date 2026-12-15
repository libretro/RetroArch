/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_cms.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/* Matrix/TRC colour management to sRGB.  Floating point builds the
 * tables, once per image; pixels go through integer tables only:
 * code -> linear light (Q14) per channel, a Q13 3x3 matrix, linear
 * light -> sRGB code.  Without a matrix the three steps fold into one
 * code -> code table per channel. */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <formats/image_cms.h>

#define CMS_LIN_BITS 14
#define CMS_LIN_ONE  (1 << CMS_LIN_BITS)
#define CMS_M_BITS   13

struct image_cms
{
   int32_t  m[9];                   /* Q13, row-major */
   uint16_t in[3][256];             /* code -> linear Q14 */
   uint8_t  out[CMS_LIN_ONE + 1];   /* linear Q14 -> sRGB code */
   uint8_t  direct[3][256];         /* code -> code, without a matrix */
   uint16_t *in10;                  /* [3][1024], IMAGE_CMS_10BIT */
   uint16_t *out10;                 /* [CMS_LIN_ONE + 1] */
   bool     matrix;
};

/* ---- arithmetic for the tables, without libm ---------------------- */

static double cms_ln(double x)
{
   /* x = m * 2^k, m in [1,2); ln m = 2 atanh((m - 1) / (m + 1)) */
   static const double ln2 = 0.69314718055994530942;
   double z, z2, term, sum;
   int    k = 0, i;
   if (x <= 0.0)
      return -1e300;
   while (x >= 2.0)
   {
      x *= 0.5;
      k++;
   }
   while (x < 1.0)
   {
      x *= 2.0;
      k--;
   }
   z    = (x - 1.0) / (x + 1.0);
   z2   = z * z;
   term = z;
   sum  = 0.0;
   for (i = 1; i < 60; i += 2)
   {
      sum  += term / i;
      term *= z2;
   }
   return 2.0 * sum + k * ln2;
}

static double cms_exp(double y)
{
   static const double ln2 = 0.69314718055994530942;
   double r, term, sum;
   int    k, i;
   if (y < -700.0)
      return 0.0;
   if (y > 700.0)
      y = 700.0;
   k    = (int)(y / ln2);
   r    = y - k * ln2;
   term = 1.0;
   sum  = 1.0;
   for (i = 1; i < 30; i++)
   {
      term *= r / i;
      sum  += term;
   }
   for (; k > 0; k--)
      sum *= 2.0;
   for (; k < 0; k++)
      sum *= 0.5;
   return sum;
}

static double cms_pow(double x, double y)
{
   if (x <= 0.0)
      return 0.0;
   if (y == 1.0)
      return x;
   return cms_exp(y * cms_ln(x));
}

static double cms_srgb_decode(double v)
{
   return (v <= 0.04045) ? v / 12.92 : cms_pow((v + 0.055) / 1.055, 2.4);
}

static double cms_srgb_encode(double l)
{
   if (l <= 0.0)
      return 0.0;
   if (l >= 1.0)
      return 1.0;
   return (l <= 0.0031308) ? l * 12.92
                           : 1.055 * cms_pow(l, 1.0 / 2.4) - 0.055;
}

static double cms_curve_eval(const struct image_cms_curve *c, double x)
{
   double y;
   switch (c->type)
   {
      case IMAGE_CMS_CURVE_PARA:
         if (x >= c->p[4])
         {
            double t = c->p[1] * x + c->p[2];
            y = (t > 0.0 ? cms_pow(t, c->p[0]) : 0.0) + c->p[5];
         }
         else
            y = c->p[3] * x + c->p[6];
         break;
      case IMAGE_CMS_CURVE_TABLE:
         {
            double   pos = x * (double)(c->n - 1);
            unsigned i   = (unsigned)pos;
            double   f, a, b;
            if (i >= c->n - 1)
               i = c->n - 2;
            f = pos - i;
            a = (double)((c->table[2 * i] << 8) | c->table[2 * i + 1]);
            b = (double)((c->table[2 * i + 2] << 8)
                  | c->table[2 * i + 3]);
            y = (a + (b - a) * f) / 65535.0;
         }
         break;
      default:
         y = cms_srgb_decode(x);
         break;
   }
   if (y < 0.0)
      y = 0.0;
   if (y > 1.0)
      y = 1.0;
   return y;
}

static void cms_mul33(double *o, const double *a, const double *b)
{
   int r, c;
   for (r = 0; r < 3; r++)
      for (c = 0; c < 3; c++)
         o[r * 3 + c] = a[r * 3 + 0] * b[0 * 3 + c]
                      + a[r * 3 + 1] * b[1 * 3 + c]
                      + a[r * 3 + 2] * b[2 * 3 + c];
}

static bool cms_inv33(double *o, const double *m)
{
   double det = m[0] * (m[4] * m[8] - m[5] * m[7])
              - m[1] * (m[3] * m[8] - m[5] * m[6])
              + m[2] * (m[3] * m[7] - m[4] * m[6]);
   if (det > -1e-12 && det < 1e-12)
      return false;
   det  = 1.0 / det;
   o[0] =  (m[4] * m[8] - m[5] * m[7]) * det;
   o[1] = -(m[1] * m[8] - m[2] * m[7]) * det;
   o[2] =  (m[1] * m[5] - m[2] * m[4]) * det;
   o[3] = -(m[3] * m[8] - m[5] * m[6]) * det;
   o[4] =  (m[0] * m[8] - m[2] * m[6]) * det;
   o[5] = -(m[0] * m[5] - m[2] * m[3]) * det;
   o[6] =  (m[3] * m[7] - m[4] * m[6]) * det;
   o[7] = -(m[0] * m[7] - m[1] * m[6]) * det;
   o[8] =  (m[0] * m[4] - m[1] * m[3]) * det;
   return true;
}

/* Primaries (columns, any scale) and their white to D50 by Bradford */
static bool cms_to_d50(double *out, const double *prim, const double *w)
{
   static const double brad[9] = {
       0.8951,  0.2664, -0.1614,
      -0.7502,  1.7135,  0.0367,
       0.0389, -0.0685,  1.0296 };
   static const double d50[3] = { 0.9642, 1.0, 0.8249 };
   double ibrad[9], ws[3], ds[3], diag[9], t[9], a[9];
   int    i;
   if (!cms_inv33(ibrad, brad) || w[1] <= 0.0)
      return false;
   for (i = 0; i < 3; i++)
   {
      ws[i] = brad[i * 3] * w[0] + brad[i * 3 + 1] * w[1]
            + brad[i * 3 + 2] * w[2];
      ds[i] = brad[i * 3] * d50[0] + brad[i * 3 + 1] * d50[1]
            + brad[i * 3 + 2] * d50[2];
      if (ws[i] > -1e-12 && ws[i] < 1e-12)
         return false;
   }
   memset(diag, 0, sizeof(diag));
   for (i = 0; i < 3; i++)
      diag[i * 4] = ds[i] / ws[i];
   cms_mul33(t, diag, brad);
   cms_mul33(a, ibrad, t);
   cms_mul33(out, a, prim);
   return true;
}

/* ---- spaces -------------------------------------------------------- */

void image_cms_space_srgb(struct image_cms_space *s)
{
   memset(s, 0, sizeof(*s));
}

void image_cms_space_set_gamma(struct image_cms_space *s, double exponent)
{
   int c;
   bool srgb = exponent > 2.2 * 0.99 && exponent < 2.2 * 1.01;
   for (c = 0; c < 3; c++)
   {
      memset(&s->curve[c], 0, sizeof(s->curve[c]));
      if (srgb || exponent <= 0.0)
         continue;
      s->curve[c].type = IMAGE_CMS_CURVE_PARA;
      s->curve[c].p[0] = exponent;
      s->curve[c].p[1] = 1.0;
   }
}

bool image_cms_space_set_primaries(struct image_cms_space *s,
      const double xy[8])
{
   double prim[9], ip[9], w[3], sc[3], m[9];
   int    c, r;
   for (c = 0; c < 4; c++)
      if (xy[c * 2 + 1] <= 0.0)
         return false;
   for (c = 0; c < 3; c++)
   {
      double x = xy[2 + c * 2], y = xy[3 + c * 2];
      prim[0 * 3 + c] = x / y;
      prim[1 * 3 + c] = 1.0;
      prim[2 * 3 + c] = (1.0 - x - y) / y;
   }
   w[0] = xy[0] / xy[1];
   w[1] = 1.0;
   w[2] = (1.0 - xy[0] - xy[1]) / xy[1];
   if (!cms_inv33(ip, prim))
      return false;
   for (r = 0; r < 3; r++)
      sc[r] = ip[r * 3] * w[0] + ip[r * 3 + 1] * w[1] + ip[r * 3 + 2] * w[2];
   for (r = 0; r < 3; r++)
      for (c = 0; c < 3; c++)
         prim[r * 3 + c] *= sc[c];
   if (!cms_to_d50(m, prim, w))
      return false;
   memcpy(s->to_xyz, m, sizeof(m));
   s->has_matrix = true;
   return true;
}

bool image_cms_space_set_endpoints(struct image_cms_space *s,
      const double xyz[9])
{
   double prim[9], w[3], m[9];
   int    r, c;
   for (c = 0; c < 3; c++)
      for (r = 0; r < 3; r++)
         prim[r * 3 + c] = xyz[c * 3 + r];
   for (r = 0; r < 3; r++)
      w[r] = prim[r * 3] + prim[r * 3 + 1] + prim[r * 3 + 2];
   /* Adapted, white lands on D50 at Y 1 whatever the scale */
   if (!cms_inv33(m, prim) || !cms_to_d50(m, prim, w))
      return false;
   memcpy(s->to_xyz, m, sizeof(m));
   s->has_matrix = true;
   return true;
}

/* ---- ICC ----------------------------------------------------------- */

#define CMS_SIG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) \
      | ((uint32_t)(c) << 8) | (uint32_t)(d))

static uint32_t cms_be32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | p[3];
}

static double cms_s15f16(const uint8_t *p)
{
   uint32_t v = cms_be32(p);
   return (v & 0x80000000u) ? -(double)(~v + 1u) / 65536.0
                            : (double)v / 65536.0;
}

/* The profile's length as far as it can be trusted */
static size_t cms_icc_len(const uint8_t *icc, size_t len)
{
   size_t n;
   if (!icc || len < 132)
      return 0;
   n = cms_be32(icc);
   return (n >= 132 && n <= len) ? n : 0;
}

static bool cms_icc_tag(const uint8_t *icc, size_t len, uint32_t sig,
      const uint8_t **data, size_t *size)
{
   uint32_t count = cms_be32(icc + 128), i;
   if (count > 1024 || 132 + (size_t)count * 12 > len)
      return false;
   for (i = 0; i < count; i++)
   {
      const uint8_t *t   = icc + 132 + i * 12;
      uint32_t       off = cms_be32(t + 4);
      uint32_t       sz  = cms_be32(t + 8);
      if (cms_be32(t) != sig)
         continue;
      if (off > len || sz > len - off || sz < 8)
         return false;
      *data = icc + off;
      *size = sz;
      return true;
   }
   return false;
}

static bool cms_icc_xyz(const uint8_t *icc, size_t len, uint32_t sig,
      double *col)
{
   const uint8_t *d;
   size_t         n;
   if (     !cms_icc_tag(icc, len, sig, &d, &n) || n < 20
         || cms_be32(d) != CMS_SIG('X', 'Y', 'Z', ' '))
      return false;
   col[0] = cms_s15f16(d + 8);
   col[1] = cms_s15f16(d + 12);
   col[2] = cms_s15f16(d + 16);
   return true;
}

static bool cms_icc_curve(const uint8_t *icc, size_t len, uint32_t sig,
      struct image_cms_curve *c)
{
   static const unsigned para_n[5] = { 1, 3, 4, 5, 7 };
   const uint8_t *d;
   size_t         n;
   uint32_t       type;
   double         p[7];
   unsigned       i, fn;

   if (!cms_icc_tag(icc, len, sig, &d, &n) || n < 12)
      return false;
   type = cms_be32(d);
   memset(c, 0, sizeof(*c));
   if (type == CMS_SIG('c', 'u', 'r', 'v'))
   {
      uint32_t count = cms_be32(d + 8);
      if (count > (n - 12) / 2)
         return false;
      c->type = IMAGE_CMS_CURVE_PARA;
      c->p[1] = 1.0;
      if (count == 0)
         c->p[0] = 1.0;
      else if (count == 1)
      {
         c->p[0] = (double)((d[12] << 8) | d[13]) / 256.0;
         if (c->p[0] <= 0.0)
            return false;
      }
      else
      {
         c->type  = IMAGE_CMS_CURVE_TABLE;
         c->table = d + 12;
         c->n     = count;
      }
      return true;
   }
   if (type != CMS_SIG('p', 'a', 'r', 'a'))
      return false;
   fn = (unsigned)((d[8] << 8) | d[9]);
   if (fn > 4 || n < 12 + 4 * (size_t)para_n[fn])
      return false;
   memset(p, 0, sizeof(p));
   for (i = 0; i < para_n[fn]; i++)
      p[i] = cms_s15f16(d + 12 + 4 * i);
   if (p[0] <= 0.0 || p[0] > 16.0)
      return false;
   /* Every form as x >= d ? (a x + b)^g + e : c x + f */
   c->type = IMAGE_CMS_CURVE_PARA;
   c->p[0] = p[0];
   switch (fn)
   {
      case 0:
         c->p[1] = 1.0;
         break;
      case 1:
      case 2:
         if (p[1] == 0.0)
            return false;
         c->p[1] = p[1];
         c->p[2] = p[2];
         c->p[4] = -p[2] / p[1];
         if (fn == 2)
         {
            c->p[5] = p[3];
            c->p[6] = p[3];
         }
         break;
      default:
         c->p[1] = p[1];
         c->p[2] = p[2];
         c->p[3] = p[3];
         c->p[4] = p[4];
         if (fn == 4)
         {
            c->p[5] = p[5];
            c->p[6] = p[6];
         }
         break;
   }
   return true;
}

bool image_cms_icc_is_gray(const uint8_t *icc, size_t len)
{
   len = cms_icc_len(icc, len);
   return len && cms_be32(icc + 16) == CMS_SIG('G', 'R', 'A', 'Y');
}

bool image_cms_space_from_icc(struct image_cms_space *s,
      const uint8_t *icc, size_t len)
{
   struct image_cms_space t;
   uint32_t cs;
   len = cms_icc_len(icc, len);
   if (!len || cms_be32(icc + 20) != CMS_SIG('X', 'Y', 'Z', ' '))
      return false;
   memset(&t, 0, sizeof(t));
   cs = cms_be32(icc + 16);
   if (cs == CMS_SIG('G', 'R', 'A', 'Y'))
   {
      if (!cms_icc_curve(icc, len, CMS_SIG('k', 'T', 'R', 'C'), &t.curve[0]))
         return false;
      t.curve[1] = t.curve[0];
      t.curve[2] = t.curve[0];
   }
   else if (cs == CMS_SIG('R', 'G', 'B', ' '))
   {
      double col[3];
      int    c, r;
      static const uint32_t xyz[3] = {
         CMS_SIG('r', 'X', 'Y', 'Z'), CMS_SIG('g', 'X', 'Y', 'Z'),
         CMS_SIG('b', 'X', 'Y', 'Z') };
      static const uint32_t trc[3] = {
         CMS_SIG('r', 'T', 'R', 'C'), CMS_SIG('g', 'T', 'R', 'C'),
         CMS_SIG('b', 'T', 'R', 'C') };
      for (c = 0; c < 3; c++)
      {
         if (     !cms_icc_xyz(icc, len, xyz[c], col)
               || !cms_icc_curve(icc, len, trc[c], &t.curve[c]))
            return false;
         for (r = 0; r < 3; r++)
            t.to_xyz[r * 3 + c] = col[r];
      }
      t.has_matrix = true;
   }
   else
      return false;
   *s = t;
   return true;
}

/* ---- the transform ------------------------------------------------- */

static void cms_srgb_from_d50(double *out)
{
   static const double srgb_xy[8] = {
      0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06 };
   struct image_cms_space s;
   image_cms_space_srgb(&s);
   image_cms_space_set_primaries(&s, srgb_xy);
   cms_inv33(out, s.to_xyz);
}

static int cms_round(double v)
{
   return (int)(v + 0.5);
}

image_cms_t *image_cms_new(const struct image_cms_space *s, unsigned flags)
{
   double   m[9], lin[3][256];
   bool     matrix = false;
   unsigned c, v;
   int      i;
   image_cms_t *cms;

   if (!s)
      return NULL;
   if (s->has_matrix)
   {
      double inv[9];
      cms_srgb_from_d50(inv);
      cms_mul33(m, inv, s->to_xyz);
      for (i = 0; i < 9; i++)
      {
         double want = (i % 4 == 0) ? 1.0 : 0.0;
         /* Beyond what Q13 holds against Q14 light in 32 bits */
         if (m[i] > 3.9 || m[i] < -3.9)
            return NULL;
         if (m[i] - want > 1.0 / 1024 || want - m[i] > 1.0 / 1024)
            matrix = true;
      }
   }

   /* Without a matrix: no transform if every code maps to itself */
   for (c = 0; c < 3; c++)
      for (v = 0; v < 256; v++)
         lin[c][v] = cms_curve_eval(&s->curve[c], v / 255.0);
   if (!matrix)
   {
      bool same = true;
      for (c = 0; c < 3 && same; c++)
         for (v = 0; v < 256; v++)
            if (cms_round(cms_srgb_encode(lin[c][v]) * 255.0) != (int)v)
            {
               same = false;
               break;
            }
      if (same)
         return NULL;
   }

   if (!(cms = (image_cms_t*)calloc(1, sizeof(*cms))))
      return NULL;
   cms->matrix = matrix;
   for (i = 0; i < 9; i++)
   {
      double q = m[i] * (1 << CMS_M_BITS);
      cms->m[i] = (int32_t)(q < 0.0 ? q - 0.5 : q + 0.5);
   }
   if (!matrix)
      for (i = 0; i < 9; i++)
         cms->m[i] = (i % 4 == 0) ? (1 << CMS_M_BITS) : 0;
   for (c = 0; c < 3; c++)
      for (v = 0; v < 256; v++)
      {
         cms->in[c][v]     = (uint16_t)cms_round(lin[c][v] * CMS_LIN_ONE);
         cms->direct[c][v] = (uint8_t)cms_round(
               cms_srgb_encode(lin[c][v]) * 255.0);
      }
   for (i = 0; i <= CMS_LIN_ONE; i++)
      cms->out[i] = (uint8_t)cms_round(
            cms_srgb_encode((double)i / CMS_LIN_ONE) * 255.0);

   if (flags & IMAGE_CMS_10BIT)
   {
      cms->in10  = (uint16_t*)malloc(3 * 1024 * sizeof(uint16_t));
      cms->out10 = (uint16_t*)malloc((CMS_LIN_ONE + 1) * sizeof(uint16_t));
      if (!cms->in10 || !cms->out10)
      {
         image_cms_free(cms);
         return NULL;
      }
      for (c = 0; c < 3; c++)
         for (v = 0; v < 1024; v++)
            cms->in10[c * 1024 + v] = (uint16_t)cms_round(
                  cms_curve_eval(&s->curve[c], v / 1023.0) * CMS_LIN_ONE);
      for (i = 0; i <= CMS_LIN_ONE; i++)
         cms->out10[i] = (uint16_t)cms_round(
               cms_srgb_encode((double)i / CMS_LIN_ONE) * 1023.0);
   }
   return cms;
}

void image_cms_free(image_cms_t *cms)
{
   if (!cms)
      return;
   free(cms->in10);
   free(cms->out10);
   free(cms);
}

/* Linear Q14 sum of a matrix row, clamped to the table */
static unsigned cms_dot(const int32_t *m, unsigned r, unsigned g,
      unsigned b)
{
   int32_t v = m[0] * (int32_t)r + m[1] * (int32_t)g + m[2] * (int32_t)b;
   if (v <= 0)
      return 0;
   v = (v + (1 << (CMS_M_BITS - 1))) >> CMS_M_BITS;
   return (v > CMS_LIN_ONE) ? CMS_LIN_ONE : (unsigned)v;
}

void image_cms_row(const image_cms_t *cms, uint32_t *px, size_t n,
      bool rgba)
{
   unsigned rs = rgba ? 0 : 16, bs = rgba ? 16 : 0;
   size_t   i;
   if (!cms->matrix)
   {
      const uint8_t *dr = cms->direct[0], *dg = cms->direct[1],
                    *db = cms->direct[2];
      for (i = 0; i < n; i++)
      {
         uint32_t p = px[i];
         px[i] = (p & 0xFF000000u)
               | ((uint32_t)dr[(p >> rs) & 0xFF] << rs)
               | ((uint32_t)dg[(p >> 8) & 0xFF] << 8)
               | ((uint32_t)db[(p >> bs) & 0xFF] << bs);
      }
      return;
   }
   for (i = 0; i < n; i++)
   {
      uint32_t p = px[i];
      unsigned r = cms->in[0][(p >> rs) & 0xFF];
      unsigned g = cms->in[1][(p >> 8) & 0xFF];
      unsigned b = cms->in[2][(p >> bs) & 0xFF];
      px[i] = (p & 0xFF000000u)
            | ((uint32_t)cms->out[cms_dot(cms->m,     r, g, b)] << rs)
            | ((uint32_t)cms->out[cms_dot(cms->m + 3, r, g, b)] << 8)
            | ((uint32_t)cms->out[cms_dot(cms->m + 6, r, g, b)] << bs);
   }
}

void image_cms_row_rgba8(const image_cms_t *cms, uint32_t *dst,
      const uint8_t *src, size_t n)
{
   size_t i;
   if (!cms->matrix)
   {
      for (i = 0; i < n; i++, src += 4)
         dst[i] = ((uint32_t)src[3] << 24)
                | ((uint32_t)cms->direct[2][src[2]] << 16)
                | ((uint32_t)cms->direct[1][src[1]] << 8)
                |  (uint32_t)cms->direct[0][src[0]];
      return;
   }
   for (i = 0; i < n; i++, src += 4)
   {
      unsigned r = cms->in[0][src[0]];
      unsigned g = cms->in[1][src[1]];
      unsigned b = cms->in[2][src[2]];
      dst[i] = ((uint32_t)src[3] << 24)
             | ((uint32_t)cms->out[cms_dot(cms->m + 6, r, g, b)] << 16)
             | ((uint32_t)cms->out[cms_dot(cms->m + 3, r, g, b)] << 8)
             |  (uint32_t)cms->out[cms_dot(cms->m,     r, g, b)];
   }
}

void image_cms_row_2101010(const image_cms_t *cms, uint32_t *px,
      size_t n)
{
   const uint16_t *ir = cms->in10, *ig = cms->in10 + 1024,
                  *ib = cms->in10 + 2048;
   size_t i;
   if (!ir)
      return;
   for (i = 0; i < n; i++)
   {
      uint32_t p = px[i];
      unsigned r = ir[(p >> 20) & 0x3FF];
      unsigned g = ig[(p >> 10) & 0x3FF];
      unsigned b = ib[p & 0x3FF];
      px[i] = (p & 0xC0000000u)
            | ((uint32_t)cms->out10[cms_dot(cms->m,     r, g, b)] << 20)
            | ((uint32_t)cms->out10[cms_dot(cms->m + 3, r, g, b)] << 10)
            |  (uint32_t)cms->out10[cms_dot(cms->m + 6, r, g, b)];
   }
}
