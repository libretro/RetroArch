/* rh264_deep.inc -- the 8x8 transform at every depth, and the sample
 * kernels of video above 8 bits, on SSE2 or NEON vectors. Included by
 * rh264.c; rh264_bd.inc's 16-bit instantiation calls them. Written once,
 * over the operations below: V16 is eight 16-bit lanes, V32 four of 32.
 * Blocks are four wide or a multiple of eight, and nothing is read or
 * written beside the block (and the samples its filter takes).
 * SPDX-License-Identifier: MIT */
#define RH264_DEEP_VEC 1

#ifdef RH264_SSE2
typedef __m128i rh264_v16;
typedef __m128i rh264_v32;
#define RH264_V_LD8(p)      _mm_loadu_si128((const __m128i*)(p))
#define RH264_V_LD4(p)      _mm_loadl_epi64((const __m128i*)(p))
#define RH264_V_ST8(p, v)   _mm_storeu_si128((__m128i*)(p), v)
#define RH264_V_ST4(p, v)   _mm_storel_epi64((__m128i*)(p), v)
#define RH264_V_LD32(p)     _mm_loadu_si128((const __m128i*)(p))
#define RH264_V_ST32(p, v)  _mm_storeu_si128((__m128i*)(p), v)
#define RH264_V_SET(a)      _mm_set1_epi16((short)(a))
#define RH264_V_SET32(a)    _mm_set1_epi32(a)
#define RH264_V_ADD(a, b)   _mm_add_epi16(a, b)
#define RH264_V_SUB(a, b)   _mm_sub_epi16(a, b)
#define RH264_V_MIN(a, b)   _mm_min_epi16(a, b)
#define RH264_V_MAX(a, b)   _mm_max_epi16(a, b)
#define RH264_V_LT(a, b)    _mm_cmplt_epi16(a, b)
#define RH264_V_AND(a, b)   _mm_and_si128(a, b)
#define RH264_V_SEL(m, a, b) _mm_or_si128(_mm_and_si128(m, a), \
                               _mm_andnot_si128(m, b))
#define RH264_V_SRA(a, n)   _mm_srai_epi16(a, n)
#define RH264_V_SLL(a, n)   _mm_slli_epi16(a, n)
#define RH264_V_AVG(a, b)   _mm_avg_epu16(a, b)
#define RH264_V_ADD32(a, b) _mm_add_epi32(a, b)
#define RH264_V_SUB32(a, b) _mm_sub_epi32(a, b)
#define RH264_V_SRA32(a, n) _mm_srai_epi32(a, n)
#define RH264_V_SLL32(a, n) _mm_slli_epi32(a, n)
/* by a shift that is not a constant */
#define RH264_V_SRAV32(a, n) _mm_sra_epi32(a, _mm_cvtsi32_si128(n))
/* the lanes as 32-bit ones, and back with saturation */
#define RH264_V_LO32(a)     _mm_srai_epi32(_mm_unpacklo_epi16(a, a), 16)
#define RH264_V_HI32(a)     _mm_srai_epi32(_mm_unpackhi_epi16(a, a), 16)
#define RH264_V_PACK(l, h)  _mm_packs_epi32(l, h)
/* l, h += a * x + b * y */
#define RH264_V_MAC2(l, h, a, b, x, y) do { \
   const __m128i k_ = _mm_set1_epi32((int)( \
            ((uint32_t)(uint16_t)(int16_t)(y) << 16) \
            | (uint16_t)(int16_t)(x))); \
   l = _mm_add_epi32(l, _mm_madd_epi16(_mm_unpacklo_epi16(a, b), k_)); \
   h = _mm_add_epi32(h, _mm_madd_epi16(_mm_unpackhi_epi16(a, b), k_)); \
} while (0)

static RH264_INLINE void rh264_v_turn4(rh264_v32 *r)
{
   RH264_SSE2_TR4_32(r[0], r[1], r[2], r[3]);
}

static RH264_INLINE void rh264_v_turn8(rh264_v16 *r)
{
   __m128i a[8], b[8];
   int i;
   for (i = 0; i < 4; i++)
   {
      a[2 * i]     = _mm_unpacklo_epi16(r[i], r[i + 4]);
      a[2 * i + 1] = _mm_unpackhi_epi16(r[i], r[i + 4]);
   }
   for (i = 0; i < 4; i++)
   {
      b[2 * i]     = _mm_unpacklo_epi16(a[i], a[i + 4]);
      b[2 * i + 1] = _mm_unpackhi_epi16(a[i], a[i + 4]);
   }
   for (i = 0; i < 4; i++)
   {
      r[2 * i]     = _mm_unpacklo_epi16(b[i], b[i + 4]);
      r[2 * i + 1] = _mm_unpackhi_epi16(b[i], b[i + 4]);
   }
}
#else
typedef int16x8_t rh264_v16;
typedef int32x4_t rh264_v32;
#define RH264_V_LD8(p)      vreinterpretq_s16_u16(vld1q_u16((const uint16_t*)(p)))
#define RH264_V_LD4(p)      vreinterpretq_s16_u16(vcombine_u16( \
                               vld1_u16((const uint16_t*)(p)), vdup_n_u16(0)))
#define RH264_V_ST8(p, v)   vst1q_u16((uint16_t*)(p), vreinterpretq_u16_s16(v))
#define RH264_V_ST4(p, v)   vst1_u16((uint16_t*)(p), \
                               vget_low_u16(vreinterpretq_u16_s16(v)))
#define RH264_V_LD32(p)     vld1q_s32(p)
#define RH264_V_ST32(p, v)  vst1q_s32(p, v)
#define RH264_V_SET(a)      vdupq_n_s16((int16_t)(a))
#define RH264_V_SET32(a)    vdupq_n_s32(a)
#define RH264_V_ADD(a, b)   vaddq_s16(a, b)
#define RH264_V_SUB(a, b)   vsubq_s16(a, b)
#define RH264_V_MIN(a, b)   vminq_s16(a, b)
#define RH264_V_MAX(a, b)   vmaxq_s16(a, b)
#define RH264_V_LT(a, b)    vreinterpretq_s16_u16(vcltq_s16(a, b))
#define RH264_V_AND(a, b)   vandq_s16(a, b)
#define RH264_V_SEL(m, a, b) vbslq_s16(vreinterpretq_u16_s16(m), a, b)
#define RH264_V_SRA(a, n)   vshrq_n_s16(a, n)
#define RH264_V_SLL(a, n)   vshlq_n_s16(a, n)
#define RH264_V_AVG(a, b)   vreinterpretq_s16_u16(vrhaddq_u16( \
                               vreinterpretq_u16_s16(a), vreinterpretq_u16_s16(b)))
#define RH264_V_ADD32(a, b) vaddq_s32(a, b)
#define RH264_V_SUB32(a, b) vsubq_s32(a, b)
#define RH264_V_SRA32(a, n) vshrq_n_s32(a, n)
#define RH264_V_SLL32(a, n) vshlq_n_s32(a, n)
#define RH264_V_SRAV32(a, n) vshlq_s32(a, vdupq_n_s32(-(n)))
#define RH264_V_LO32(a)     vmovl_s16(vget_low_s16(a))
#define RH264_V_HI32(a)     vmovl_s16(vget_high_s16(a))
#define RH264_V_PACK(l, h)  vcombine_s16(vqmovn_s32(l), vqmovn_s32(h))
#define RH264_V_MAC2(l, h, a, b, x, y) do { \
   const int16x8_t a_ = (a), b_ = (b); \
   l = vmlal_n_s16(l, vget_low_s16(a_),  (int16_t)(x)); \
   h = vmlal_n_s16(h, vget_high_s16(a_), (int16_t)(x)); \
   l = vmlal_n_s16(l, vget_low_s16(b_),  (int16_t)(y)); \
   h = vmlal_n_s16(h, vget_high_s16(b_), (int16_t)(y)); \
} while (0)

static RH264_INLINE void rh264_v_turn4(rh264_v32 *r)
{
   RH264_NEON_TR4_32(r[0], r[1], r[2], r[3]);
}

static RH264_INLINE void rh264_v_turn8(rh264_v16 *r)
{
   int32x4_t t[2][4];
   int i;
   for (i = 0; i < 4; i++)
   {
      const int16x8x2_t a = vtrnq_s16(r[2 * i], r[2 * i + 1]);
      t[0][i] = vreinterpretq_s32_s16(a.val[0]);
      t[1][i] = vreinterpretq_s32_s16(a.val[1]);
   }
   for (i = 0; i < 2; i++)
   {
      rh264_v_turn4(t[i]);
      r[i]     = vreinterpretq_s16_s32(t[i][0]);
      r[i + 2] = vreinterpretq_s16_s32(t[i][1]);
      r[i + 4] = vreinterpretq_s16_s32(t[i][2]);
      r[i + 6] = vreinterpretq_s16_s32(t[i][3]);
   }
}
#endif

static RH264_INLINE rh264_v16 rh264_v_load(const uint16_t *p, int n)
{
   return n == 8 ? RH264_V_LD8(p) : RH264_V_LD4(p);
}

static RH264_INLINE void rh264_v_store(uint16_t *p, rh264_v16 v, int n)
{
   if (n == 8)
      RH264_V_ST8(p, v);
   else
      RH264_V_ST4(p, v);
}

static RH264_INLINE rh264_v16 rh264_v_clip(rh264_v16 v, int max)
{
   return RH264_V_MAX(RH264_V_MIN(v, RH264_V_SET(max)), RH264_V_SET(0));
}

static RH264_INLINE rh264_v16 rh264_v_absdiff(rh264_v16 a, rh264_v16 b)
{
   const rh264_v16 d = RH264_V_SUB(a, b);
   return RH264_V_MAX(d, RH264_V_SUB(RH264_V_SET(0), d));
}

/* @v no further from zero than @by */
static RH264_INLINE rh264_v16 rh264_v_within(rh264_v16 v, rh264_v16 by)
{
   return RH264_V_MAX(RH264_V_MIN(v, by), RH264_V_SUB(RH264_V_SET(0), by));
}

/* ---- 8.5.13.2, the 8x8 inverse transform ---- */

/* One pass over four lanes */
static RH264_INLINE void rh264_v_transform8(rh264_v32 *p)
{
   const rh264_v32 e0 = RH264_V_ADD32(p[0], p[4]);
   const rh264_v32 e1 = RH264_V_SUB32(p[0], p[4]);
   const rh264_v32 e2 = RH264_V_SUB32(p[6], RH264_V_SRA32(p[2], 1));
   const rh264_v32 e3 = RH264_V_ADD32(p[2], RH264_V_SRA32(p[6], 1));
   const rh264_v32 b0 = RH264_V_ADD32(e0, e3), b6 = RH264_V_SUB32(e0, e3);
   const rh264_v32 b2 = RH264_V_SUB32(e1, e2), b4 = RH264_V_ADD32(e1, e2);
   const rh264_v32 a0 = RH264_V_SUB32(RH264_V_SUB32(p[5], p[3]),
         RH264_V_ADD32(p[7], RH264_V_SRA32(p[7], 1)));
   const rh264_v32 a1 = RH264_V_SUB32(RH264_V_ADD32(p[1], p[7]),
         RH264_V_ADD32(p[3], RH264_V_SRA32(p[3], 1)));
   const rh264_v32 a2 = RH264_V_ADD32(RH264_V_SUB32(p[7], p[1]),
         RH264_V_ADD32(p[5], RH264_V_SRA32(p[5], 1)));
   const rh264_v32 a3 = RH264_V_ADD32(RH264_V_ADD32(p[3], p[5]),
         RH264_V_ADD32(p[1], RH264_V_SRA32(p[1], 1)));
   const rh264_v32 b1 = RH264_V_ADD32(a0, RH264_V_SRA32(a3, 2));
   const rh264_v32 b3 = RH264_V_ADD32(a1, RH264_V_SRA32(a2, 2));
   const rh264_v32 b5 = RH264_V_SUB32(a2, RH264_V_SRA32(a1, 2));
   const rh264_v32 b7 = RH264_V_SUB32(a3, RH264_V_SRA32(a0, 2));
   p[0] = RH264_V_ADD32(b0, b7); p[7] = RH264_V_SUB32(b0, b7);
   p[1] = RH264_V_SUB32(b2, b5); p[6] = RH264_V_ADD32(b2, b5);
   p[2] = RH264_V_ADD32(b4, b3); p[5] = RH264_V_SUB32(b4, b3);
   p[3] = RH264_V_ADD32(b6, b1); p[4] = RH264_V_SUB32(b6, b1);
}

static void rh264_v_itransform8x8(const int32_t *d, int32_t *r)
{
   /* halves of four rows, then of four columns */
   rh264_v32 a[2][8], b[2][8];
   int h, i;
   for (h = 0; h < 2; h++)
   {
      for (i = 0; i < 4; i++)
      {
         a[h][i]     = RH264_V_LD32(d + (h * 4 + i) * 8);
         a[h][i + 4] = RH264_V_LD32(d + (h * 4 + i) * 8 + 4);
      }
      rh264_v_turn4(a[h]);
      rh264_v_turn4(a[h] + 4);
      rh264_v_transform8(a[h]);
      rh264_v_turn4(a[h]);
      rh264_v_turn4(a[h] + 4);
   }
   for (i = 0; i < 4; i++)
   {
      b[0][i]     = a[0][i];
      b[0][i + 4] = a[1][i];
      b[1][i]     = a[0][i + 4];
      b[1][i + 4] = a[1][i + 4];
   }
   for (h = 0; h < 2; h++)
   {
      rh264_v_transform8(b[h]);
      for (i = 0; i < 8; i++)
         RH264_V_ST32(r + i * 8 + h * 4, b[h][i]);
   }
}

/* ---- residuals ---- */
static void rh264_deep_add(uint16_t *dst, int stride, const int32_t *r,
      int n, int max)
{
   const rh264_v32 half = RH264_V_SET32(32);
   int y;
   for (y = 0; y < n; y++, r += n, dst += stride)
   {
      const rh264_v16 p = rh264_v_load(dst, n);
      const rh264_v32 l = RH264_V_ADD32(RH264_V_LO32(p), RH264_V_SRA32(
               RH264_V_ADD32(RH264_V_LD32(r), half), 6));
      rh264_v32 h = l;
      if (n == 8)
         h = RH264_V_ADD32(RH264_V_HI32(p), RH264_V_SRA32(
                  RH264_V_ADD32(RH264_V_LD32(r + 4), half), 6));
      rh264_v_store(dst, rh264_v_clip(RH264_V_PACK(l, h), max), n);
   }
}

/* ---- deblocking, 8.7.2: up to 12 bits, whose sums fit 16 ---- */
#define RH264_DEEP_DEBLOCK_MAX 12

/* The samples of an edge's @n lines, 4 or 8, @side of them either way;
 * one of @s, the step across it, and @ls, the one along it, is 1 */
static RH264_INLINE void rh264_deep_edge_load(const uint16_t *e, int s,
      int ls, int n, int side, rh264_v16 *v)
{
   int i;
   if (ls == 1)
   {
      for (i = 0; i < 2 * side; i++)
         v[i] = rh264_v_load(e + (i - side) * (ptrdiff_t)s, n);
      return;
   }
   for (i = 0; i < 8; i++)
      v[i] = i < n ? rh264_v_load(e + i * (ptrdiff_t)ls - side, 2 * side)
            : RH264_V_SET(0);
   rh264_v_turn8(v);
}

static void rh264_deep_luma_edge(uint16_t *e, int s, int ls, int n,
      int strong, int a, int be, int t0, int t1, int max)
{
   rh264_v16 v[8], p0, p1, p2, p3, q0, q1, q2, q3, d0, on, ap, aq, pq;
   const rh264_v16 vbe = RH264_V_SET(be);
   int i;
   rh264_deep_edge_load(e, s, ls, n, 4, v);
   p3 = v[0]; p2 = v[1]; p1 = v[2]; p0 = v[3];
   q0 = v[4]; q1 = v[5]; q2 = v[6]; q3 = v[7];
   d0 = rh264_v_absdiff(p0, q0);
   on = RH264_V_AND(RH264_V_LT(d0, RH264_V_SET(a)), RH264_V_AND(
            RH264_V_LT(rh264_v_absdiff(p1, p0), vbe),
            RH264_V_LT(rh264_v_absdiff(q1, q0), vbe)));
   ap = RH264_V_AND(on, RH264_V_LT(rh264_v_absdiff(p2, p0), vbe));
   aq = RH264_V_AND(on, RH264_V_LT(rh264_v_absdiff(q2, q0), vbe));
   pq = RH264_V_ADD(p0, q0);
   if (!strong)
   {
      int16_t lanes[8];
      rh264_v16 tc0, tc, d, mid;
      for (i = 0; i < 8; i++)
         lanes[i] = (int16_t)(i < 4 ? t0 : t1);
      tc0  = RH264_V_LD8(lanes);
      /* a lane that holds is -1 */
      tc   = RH264_V_SUB(RH264_V_SUB(tc0, ap), aq);
      d    = RH264_V_ADD(RH264_V_SLL(RH264_V_SUB(q0, p0), 2),
            RH264_V_SUB(p1, q1));
      d    = RH264_V_SRA(RH264_V_ADD(d, RH264_V_SET(4)), 3);
      d    = RH264_V_AND(on, rh264_v_within(d, tc));
      v[3] = rh264_v_clip(RH264_V_ADD(p0, d), max);
      v[4] = rh264_v_clip(RH264_V_SUB(q0, d), max);
      mid  = RH264_V_SRA(RH264_V_ADD(pq, RH264_V_SET(1)), 1);
      d    = RH264_V_SUB(RH264_V_ADD(p2, mid), RH264_V_SLL(p1, 1));
      v[2] = RH264_V_ADD(p1, RH264_V_AND(ap,
               rh264_v_within(RH264_V_SRA(d, 1), tc0)));
      d    = RH264_V_SUB(RH264_V_ADD(q2, mid), RH264_V_SLL(q1, 1));
      v[5] = RH264_V_ADD(q1, RH264_V_AND(aq,
               rh264_v_within(RH264_V_SRA(d, 1), tc0)));
   }
   else
   {
      const rh264_v16 two   = RH264_V_SET(2), four = RH264_V_SET(4);
      const rh264_v16 close = RH264_V_LT(d0, RH264_V_SET((a >> 2) + 2));
      const rh264_v16 sp    = RH264_V_ADD(RH264_V_ADD(p1, pq), two);
      const rh264_v16 sq    = RH264_V_ADD(RH264_V_ADD(q1, pq), two);
      /* p0 from three samples, and where it is flat, from five */
      rh264_v16 three, five;
      ap   = RH264_V_AND(ap, close);
      aq   = RH264_V_AND(aq, close);
      three  = RH264_V_SRA(RH264_V_ADD(RH264_V_ADD(RH264_V_SLL(p1, 1), two),
               RH264_V_ADD(p0, q1)), 2);
      five = RH264_V_SRA(RH264_V_ADD(RH264_V_SLL(sp, 1),
               RH264_V_ADD(p2, q1)), 3);
      v[3] = RH264_V_SEL(on, RH264_V_SEL(ap, five, three), p0);
      v[2] = RH264_V_SEL(ap, RH264_V_SRA(RH264_V_ADD(p2, sp), 2), p1);
      five = RH264_V_ADD(RH264_V_SLL(RH264_V_ADD(p3, p2), 1),
            RH264_V_ADD(p2, RH264_V_ADD(RH264_V_ADD(p1, pq), four)));
      v[1] = RH264_V_SEL(ap, RH264_V_SRA(five, 3), p2);
      three  = RH264_V_SRA(RH264_V_ADD(RH264_V_ADD(RH264_V_SLL(q1, 1), two),
               RH264_V_ADD(q0, p1)), 2);
      five = RH264_V_SRA(RH264_V_ADD(RH264_V_SLL(sq, 1),
               RH264_V_ADD(q2, p1)), 3);
      v[4] = RH264_V_SEL(on, RH264_V_SEL(aq, five, three), q0);
      v[5] = RH264_V_SEL(aq, RH264_V_SRA(RH264_V_ADD(q2, sq), 2), q1);
      five = RH264_V_ADD(RH264_V_SLL(RH264_V_ADD(q3, q2), 1),
            RH264_V_ADD(q2, RH264_V_ADD(RH264_V_ADD(q1, pq), four)));
      v[6] = RH264_V_SEL(aq, RH264_V_SRA(five, 3), q2);
   }
   if (ls == 1)
   {
      for (i = 1; i < 7; i++)
         rh264_v_store(e + (i - 4) * (ptrdiff_t)s, v[i], n);
      return;
   }
   rh264_v_turn8(v);
   for (i = 0; i < n; i++)
      RH264_V_ST8(e + i * (ptrdiff_t)ls - 4, v[i]);
}

/* @bS and @tc have a lane each, for one of 1 to 4 and its tc0; a lane
 * with no strength keeps its samples */
static void rh264_deep_chroma_edge(uint16_t *e, int s, int ls, int n,
      const int16_t *bS, const int16_t *tc, int a, int be, int max)
{
   rh264_v16 v[8], p0, p1, q0, q1, on, strong, d, x;
   const rh264_v16 vbe = RH264_V_SET(be), vbs = RH264_V_LD8(bS);
   int i;
   rh264_deep_edge_load(e, s, ls, n, 2, v);
   p1 = v[0]; p0 = v[1]; q0 = v[2]; q1 = v[3];
   on = RH264_V_AND(RH264_V_LT(rh264_v_absdiff(p0, q0), RH264_V_SET(a)),
         RH264_V_AND(RH264_V_LT(rh264_v_absdiff(p1, p0), vbe),
            RH264_V_LT(rh264_v_absdiff(q1, q0), vbe)));
   on = RH264_V_AND(on, RH264_V_LT(RH264_V_SET(0), vbs));
   strong = RH264_V_AND(on, RH264_V_LT(RH264_V_SET(3), vbs));
   d  = RH264_V_ADD(RH264_V_SLL(RH264_V_SUB(q0, p0), 2), RH264_V_SUB(p1, q1));
   d  = RH264_V_SRA(RH264_V_ADD(d, RH264_V_SET(4)), 3);
   d  = RH264_V_AND(on, rh264_v_within(d,
            RH264_V_ADD(RH264_V_LD8(tc), RH264_V_SET(1))));
   x  = RH264_V_SRA(RH264_V_ADD(RH264_V_ADD(RH264_V_SLL(p1, 1),
               RH264_V_SET(2)), RH264_V_ADD(p0, q1)), 2);
   v[1] = RH264_V_SEL(strong, x, rh264_v_clip(RH264_V_ADD(p0, d), max));
   x  = RH264_V_SRA(RH264_V_ADD(RH264_V_ADD(RH264_V_SLL(q1, 1),
               RH264_V_SET(2)), RH264_V_ADD(q0, p1)), 2);
   v[2] = RH264_V_SEL(strong, x, rh264_v_clip(RH264_V_SUB(q0, d), max));
   if (ls == 1)
   {
      rh264_v_store(e - s, v[1], n);
      rh264_v_store(e, v[2], n);
      return;
   }
   rh264_v_turn8(v);
   for (i = 0; i < n; i++)
      RH264_V_ST4(e + i * (ptrdiff_t)ls - 2, v[i]);
}

/* ---- motion compensation, 8.4.2.2 ---- */

/* The six taps over samples @step apart, the third of them at @p */
static RH264_INLINE void rh264_deep_taps(const uint16_t *p, int step, int n,
      rh264_v32 *lo, rh264_v32 *hi)
{
   const rh264_v16 a = rh264_v_load(p - 2 * (ptrdiff_t)step, n);
   const rh264_v16 b = rh264_v_load(p - step, n);
   const rh264_v16 c = rh264_v_load(p, n);
   const rh264_v16 d = rh264_v_load(p + step, n);
   const rh264_v16 e = rh264_v_load(p + 2 * (ptrdiff_t)step, n);
   const rh264_v16 f = rh264_v_load(p + 3 * (ptrdiff_t)step, n);
   rh264_v32 l = RH264_V_SET32(0), h = l;
   RH264_V_MAC2(l, h, a, b, 1, -5);
   RH264_V_MAC2(l, h, c, d, 20, 20);
   RH264_V_MAC2(l, h, e, f, -5, 1);
   *lo = l;
   *hi = h;
}

static RH264_INLINE rh264_v16 rh264_deep_half(rh264_v32 l, rh264_v32 h, int max)
{
   const rh264_v32 r = RH264_V_SET32(16);
   return rh264_v_clip(RH264_V_PACK(RH264_V_SRA32(RH264_V_ADD32(l, r), 5),
            RH264_V_SRA32(RH264_V_ADD32(h, r), 5)), max);
}

/* and over their results, in rows of @w at @t */
static RH264_INLINE rh264_v32 rh264_deep_centre(const int32_t *t, int w)
{
   const rh264_v32 af = RH264_V_ADD32(RH264_V_LD32(t), RH264_V_LD32(t + 5 * w));
   const rh264_v32 be = RH264_V_ADD32(RH264_V_LD32(t + w),
         RH264_V_LD32(t + 4 * w));
   const rh264_v32 cd = RH264_V_ADD32(RH264_V_LD32(t + 2 * w),
         RH264_V_LD32(t + 3 * w));
   /* 20 cd - 5 be, as five times what is in x */
   const rh264_v32 x  = RH264_V_SUB32(RH264_V_SLL32(cd, 2), be);
   return RH264_V_SRA32(RH264_V_ADD32(RH264_V_ADD32(af, RH264_V_SET32(512)),
            RH264_V_ADD32(x, RH264_V_SLL32(x, 2))), 10);
}

/* A block of @w by @h at quarter sample (@fx, @fy), not both 0, from @p.
 * @t has room for h + 5 rows of w. */
static void rh264_deep_mc_luma(uint16_t *dst, int dstride, const uint16_t *p,
      int stride, int w, int h, int fx, int fy, int max, int32_t *t)
{
   const int n      = w < 8 ? 4 : 8;
   const int centre = (fx == 2 && fy) || (fy == 2 && fx);
   int x, y;
   if (centre)
      for (y = 0; y < h + 5; y++)
         for (x = 0; x < w; x += n)
         {
            rh264_v32 l, r;
            rh264_deep_taps(p + (y - 2) * (ptrdiff_t)stride + x, 1, n, &l, &r);
            RH264_V_ST32(t + y * w + x, l);
            if (n == 8)
               RH264_V_ST32(t + y * w + x + 4, r);
         }
   for (y = 0; y < h; y++, p += stride, dst += dstride)
      for (x = 0; x < w; x += n)
      {
         rh264_v32 l, r;
         rh264_v16 v;
         if (centre)
         {
            const int32_t *c = t + y * w + x;
            l = rh264_deep_centre(c, w);
            r = n == 8 ? rh264_deep_centre(c + 4, w) : l;
            v = rh264_v_clip(RH264_V_PACK(l, r), max);
            if (fx == 2 && fy != 2)
            {
               /* and the half sample of the nearer row */
               c += (fy == 3 ? 3 : 2) * w;
               l  = RH264_V_LD32(c);
               r  = n == 8 ? RH264_V_LD32(c + 4) : l;
               v  = RH264_V_AVG(v, rh264_deep_half(l, r, max));
            }
            else if (fx != 2)
            {
               rh264_deep_taps(p + x + (fx == 3), stride, n, &l, &r);
               v  = RH264_V_AVG(v, rh264_deep_half(l, r, max));
            }
         }
         else if (!fy)
         {
            rh264_deep_taps(p + x, 1, n, &l, &r);
            v = rh264_deep_half(l, r, max);
            if (fx != 2)
               v = RH264_V_AVG(v, rh264_v_load(p + x + (fx == 3), n));
         }
         else
         {
            rh264_deep_taps(p + x + (fx == 3), stride, n, &l, &r);
            v = rh264_deep_half(l, r, max);
            if (fx)
            {
               rh264_deep_taps(p + x + (fy == 3 ? stride : 0), 1, n, &l, &r);
               v = RH264_V_AVG(v, rh264_deep_half(l, r, max));
            }
            else if (fy != 2)
               v = RH264_V_AVG(v,
                     rh264_v_load(p + x + (fy == 3 ? stride : 0), n));
         }
         rh264_v_store(dst + x, v, n);
      }
}

/* Eighths of a sample, of a block 4 or 8 wide */
static void rh264_deep_mc_chroma(uint16_t *dst, int dstride,
      const uint16_t *p, int stride, int w, int h, int fx, int fy)
{
   int y;
   for (y = 0; y < h; y++, p += stride, dst += dstride)
   {
      rh264_v32 l = RH264_V_SET32(32), r = l;
      RH264_V_MAC2(l, r, rh264_v_load(p, w), rh264_v_load(p + 1, w),
            (8 - fx) * (8 - fy), fx * (8 - fy));
      if (fy)
         RH264_V_MAC2(l, r, rh264_v_load(p + stride, w),
               rh264_v_load(p + stride + 1, w), (8 - fx) * fy, fx * fy);
      rh264_v_store(dst, RH264_V_PACK(RH264_V_SRA32(l, 6),
               RH264_V_SRA32(r, 6)), w);
   }
}

/* ((s0 * w0 + s1 * w1 + bias) >> sh) + o over the first samples of a row
 * of @w; returns how many, all but the last one to three */
static int rh264_deep_weigh(uint16_t *d, const uint16_t *s0,
      const uint16_t *s1, int w, int w0, int w1, int bias, int sh, int o,
      int max)
{
   int x = 0;
   while (w - x >= 4)
   {
      const int n = w - x >= 8 ? 8 : 4;
      rh264_v32 l = RH264_V_SET32(bias), r = l;
      RH264_V_MAC2(l, r, rh264_v_load(s0 + x, n), rh264_v_load(s1 + x, n),
            w0, w1);
      l = RH264_V_ADD32(RH264_V_SRAV32(l, sh), RH264_V_SET32(o));
      r = RH264_V_ADD32(RH264_V_SRAV32(r, sh), RH264_V_SET32(o));
      rh264_v_store(d + x, rh264_v_clip(RH264_V_PACK(l, r), max), n);
      x += n;
   }
   return x;
}
