/* rvp9_txfm.inc -- the inverse DCTs and ADSTs of rvp9, after
 * vpx_dsp/inv_txfm.c, to the rounding of every step.
 *
 * Included by rvp9.c once for each width of lane:
 *   TX_BITS 16: steps wrap at 16 bits, which is 8-bit video's rule, and
 *               deeper video's too while no step can leave them
 *   TX_BITS 32: any coefficients below 1 << 19
 * with RVP9_TX_SSE2 or RVP9_TX_NEON a vector of them at a time and
 * otherwise one. A transform works on an array of TX_V in place: a lane
 * of it is a row, or a column, of the block.
 * SPDX-License-Identifier: MIT */

#if TX_BITS == 16
#define TX_FN(name) rvp9_##name##_w16
#define TX_T        int16_t
#else
#define TX_FN(name) rvp9_##name##_w32
#define TX_T        int32_t
#endif

/* TX_ADD, TX_SUB and TX_NEG wrap. In the rest, every output is a sum of
 * products with 14-bit fractions, rounded once:
 *   TX_ROT   p = a * x1 + b * y1            q = a * x2 + b * y2
 *   TX_HALF  with  s = a * x1 + b * y1      t = a * x2 + b * y2
 *                  u = c * x3 + d * y3      v = c * x4 + d * y4
 *            p = s + u   q = t + v   r = s - u   w = t - v
 *   TX_SUM4  p = a * x + b * y + c * z + d * w */

#if defined(RVP9_TX_SSE2)
#define TX_V          __m128i
#define TX_ZERO       _mm_setzero_si128()
#define TX_K(x, y)    _mm_set1_epi32((int)(((uint32_t)(uint16_t)(int16_t)(y) << 16) \
                         | (uint16_t)(int16_t)(x)))
#define TX_M(v, k)    _mm_madd_epi16(v, k)
#define TX_A(a, b)    _mm_add_epi32(a, b)
#define TX_S(a, b)    _mm_sub_epi32(a, b)
#define TX_RND        _mm_set1_epi32(1 << 13)
#if TX_BITS == 16
#define TX_LANES      8
#define TX_ADD(a, b)  _mm_add_epi16(a, b)
#define TX_SUB(a, b)  _mm_sub_epi16(a, b)
/* two vectors for two inputs, the low lanes' and the high ones' */
#define TX_PAIR(l, h, a, b) \
   const __m128i l = _mm_unpacklo_epi16(a, b), h = _mm_unpackhi_epi16(a, b)
/* (sum + rounding) >> 14, and its low 16 bits */
#define TX_R1(v)      _mm_srai_epi32(_mm_slli_epi32(TX_A(v, TX_RND), 2), 16)
#define TX_DONE(l, h) _mm_packs_epi32(TX_R1(l), TX_R1(h))
#else
#define TX_LANES      4
#define TX_ADD(a, b)  _mm_add_epi32(a, b)
#define TX_SUB(a, b)  _mm_sub_epi32(a, b)
/* or the inputs' low 15 bits and the bits above, whose products have no
 * fraction to round */
#define TX_PAIR(l, h, a, b) \
   const __m128i l = _mm_or_si128(_mm_and_si128(a, _mm_set1_epi32(0x7fff)), \
         _mm_slli_epi32(_mm_and_si128(b, _mm_set1_epi32(0x7fff)), 16)); \
   const __m128i h = _mm_or_si128( \
         _mm_and_si128(_mm_srai_epi32(a, 15), _mm_set1_epi32(0xffff)), \
         _mm_slli_epi32(_mm_srai_epi32(b, 15), 16))
#define TX_DONE(l, h) TX_A(_mm_srai_epi32(TX_A(l, TX_RND), 14), \
                         _mm_slli_epi32(h, 1))
#endif
#define TX_ROT(p, q, a, b, x1, y1, x2, y2) do { \
   TX_PAIR(l_, h_, a, b); \
   const __m128i k1_ = TX_K(x1, y1), k2_ = TX_K(x2, y2); \
   const __m128i pl_ = TX_M(l_, k1_), ph_ = TX_M(h_, k1_); \
   const __m128i ql_ = TX_M(l_, k2_), qh_ = TX_M(h_, k2_); \
   p = TX_DONE(pl_, ph_); \
   q = TX_DONE(ql_, qh_); \
} while (0)
#define TX_HALF(p, q, r, w, a, b, x1, y1, x2, y2, c, d, x3, y3, x4, y4) do { \
   TX_PAIR(l_, h_, a, b); \
   TX_PAIR(m_, i_, c, d); \
   const __m128i k1_ = TX_K(x1, y1), k2_ = TX_K(x2, y2); \
   const __m128i k3_ = TX_K(x3, y3), k4_ = TX_K(x4, y4); \
   const __m128i sl_ = TX_M(l_, k1_), sh_ = TX_M(h_, k1_); \
   const __m128i tl_ = TX_M(l_, k2_), th_ = TX_M(h_, k2_); \
   const __m128i ul_ = TX_M(m_, k3_), uh_ = TX_M(i_, k3_); \
   const __m128i vl_ = TX_M(m_, k4_), vh_ = TX_M(i_, k4_); \
   p = TX_DONE(TX_A(sl_, ul_), TX_A(sh_, uh_)); \
   q = TX_DONE(TX_A(tl_, vl_), TX_A(th_, vh_)); \
   r = TX_DONE(TX_S(sl_, ul_), TX_S(sh_, uh_)); \
   w = TX_DONE(TX_S(tl_, vl_), TX_S(th_, vh_)); \
} while (0)
#define TX_SUM4(p, a, x, b, y, c, z, d, w) do { \
   TX_PAIR(l_, h_, a, b); \
   TX_PAIR(m_, i_, c, d); \
   const __m128i k1_ = TX_K(x, y), k2_ = TX_K(z, w); \
   p = TX_DONE(TX_A(TX_M(l_, k1_), TX_M(m_, k2_)), \
         TX_A(TX_M(h_, k1_), TX_M(i_, k2_))); \
} while (0)

#elif defined(RVP9_TX_NEON)
#if TX_BITS == 16
#define TX_LANES      8
#define TX_V          int16x8_t
#define TX_W          int32x4_t
#define TX_ZERO       vdupq_n_s16(0)
#define TX_ADD(a, b)  vaddq_s16(a, b)
#define TX_SUB(a, b)  vsubq_s16(a, b)
#define TX_LO(a)      vget_low_s16(a)
#define TX_HI(a)      vget_high_s16(a)
#define TX_MUL(a, k)     vmull_n_s16(a, (int16_t)(k))
#define TX_MAC(s, a, k)  vmlal_n_s16(s, a, (int16_t)(k))
#define TX_A(a, b)    vaddq_s32(a, b)
#define TX_S(a, b)    vsubq_s32(a, b)
#define TX_DONE(l, h) vcombine_s16(vrshrn_n_s32(l, 14), vrshrn_n_s32(h, 14))
#else
#define TX_LANES      4
#define TX_V          int32x4_t
#define TX_W          int64x2_t
#define TX_ZERO       vdupq_n_s32(0)
#define TX_ADD(a, b)  vaddq_s32(a, b)
#define TX_SUB(a, b)  vsubq_s32(a, b)
#define TX_LO(a)      vget_low_s32(a)
#define TX_HI(a)      vget_high_s32(a)
#define TX_MUL(a, k)     vmull_n_s32(a, k)
#define TX_MAC(s, a, k)  vmlal_n_s32(s, a, k)
#define TX_A(a, b)    vaddq_s64(a, b)
#define TX_S(a, b)    vsubq_s64(a, b)
#define TX_DONE(l, h) vcombine_s32(vrshrn_n_s64(l, 14), vrshrn_n_s64(h, 14))
#endif
#define TX_M2(f, a, x, b, y)  TX_MAC(TX_MUL(f(a), x), f(b), y)
#define TX_ROT(p, q, a, b, x1, y1, x2, y2) do { \
   const TX_W pl_ = TX_M2(TX_LO, a, x1, b, y1), ph_ = TX_M2(TX_HI, a, x1, b, y1); \
   const TX_W ql_ = TX_M2(TX_LO, a, x2, b, y2), qh_ = TX_M2(TX_HI, a, x2, b, y2); \
   p = TX_DONE(pl_, ph_); \
   q = TX_DONE(ql_, qh_); \
} while (0)
#define TX_HALF(p, q, r, w, a, b, x1, y1, x2, y2, c, d, x3, y3, x4, y4) do { \
   const TX_W sl_ = TX_M2(TX_LO, a, x1, b, y1), sh_ = TX_M2(TX_HI, a, x1, b, y1); \
   const TX_W tl_ = TX_M2(TX_LO, a, x2, b, y2), th_ = TX_M2(TX_HI, a, x2, b, y2); \
   const TX_W ul_ = TX_M2(TX_LO, c, x3, d, y3), uh_ = TX_M2(TX_HI, c, x3, d, y3); \
   const TX_W vl_ = TX_M2(TX_LO, c, x4, d, y4), vh_ = TX_M2(TX_HI, c, x4, d, y4); \
   p = TX_DONE(TX_A(sl_, ul_), TX_A(sh_, uh_)); \
   q = TX_DONE(TX_A(tl_, vl_), TX_A(th_, vh_)); \
   r = TX_DONE(TX_S(sl_, ul_), TX_S(sh_, uh_)); \
   w = TX_DONE(TX_S(tl_, vl_), TX_S(th_, vh_)); \
} while (0)
#define TX_SUM4(p, a, x, b, y, c, z, d, w) do { \
   const TX_W l_ = TX_A(TX_M2(TX_LO, a, x, b, y), TX_M2(TX_LO, c, z, d, w)); \
   const TX_W h_ = TX_A(TX_M2(TX_HI, a, x, b, y), TX_M2(TX_HI, c, z, d, w)); \
   p = TX_DONE(l_, h_); \
} while (0)

#else
#define TX_LANES      1
#define TX_V          TX_T
#if TX_BITS == 16
#define TX_W          int32_t
#else
#define TX_W          int64_t
#endif
#define TX_ZERO       0
#define TX_ADD(a, b)  ((TX_T)((a) + (b)))
#define TX_SUB(a, b)  ((TX_T)((a) - (b)))
#define TX_DONE(v)    ((TX_T)(((v) + (1 << 13)) >> 14))
#define TX_M2(a, x, b, y)  ((TX_W)(a) * (x) + (TX_W)(b) * (y))
#define TX_ROT(p, q, a, b, x1, y1, x2, y2) do { \
   const TX_W p_ = TX_M2(a, x1, b, y1), q_ = TX_M2(a, x2, b, y2); \
   p = TX_DONE(p_); \
   q = TX_DONE(q_); \
} while (0)
#define TX_HALF(p, q, r, w, a, b, x1, y1, x2, y2, c, d, x3, y3, x4, y4) do { \
   const TX_W s_ = TX_M2(a, x1, b, y1), t_ = TX_M2(a, x2, b, y2); \
   const TX_W u_ = TX_M2(c, x3, d, y3), v_ = TX_M2(c, x4, d, y4); \
   p = TX_DONE(s_ + u_); \
   q = TX_DONE(t_ + v_); \
   r = TX_DONE(s_ - u_); \
   w = TX_DONE(t_ - v_); \
} while (0)
#define TX_SUM4(p, a, x, b, y, c, z, d, w) \
   p = TX_DONE(TX_M2(a, x, b, y) + TX_M2(c, z, d, w))
#endif
#define TX_NEG(a)     TX_SUB(TX_ZERO, a)

/* A transform of 2n is one of n of the even inputs, and the odd ones
 * added to and taken from it */
static INLINE void TX_FN(idct4)(TX_V *v)
{
   TX_V a, b, c, d;
   TX_ROT(a, b, v[0], v[2], RVP9_C16, RVP9_C16, RVP9_C16, -RVP9_C16);
   TX_ROT(c, d, v[1], v[3], RVP9_C24, -RVP9_C8, RVP9_C8, RVP9_C24);
   v[0] = TX_ADD(a, d);
   v[1] = TX_ADD(b, c);
   v[2] = TX_SUB(b, c);
   v[3] = TX_SUB(a, d);
}

static void TX_FN(idct8)(TX_V *v)
{
   TX_V e[4];
   TX_V a, b, c, d, t;
   e[0] = v[0]; e[1] = v[2]; e[2] = v[4]; e[3] = v[6];
   TX_FN(idct4)(e);
   TX_ROT(a, d, v[1], v[7], RVP9_C28, -RVP9_C4,  RVP9_C4,  RVP9_C28);
   TX_ROT(b, c, v[5], v[3], RVP9_C12, -RVP9_C20, RVP9_C20, RVP9_C12);
   t = TX_SUB(a, b); a = TX_ADD(a, b); b = t;
   t = TX_SUB(d, c); d = TX_ADD(d, c); c = t;
   TX_ROT(b, c, b, c, -RVP9_C16, RVP9_C16, RVP9_C16, RVP9_C16);
   v[0] = TX_ADD(e[0], d); v[7] = TX_SUB(e[0], d);
   v[1] = TX_ADD(e[1], c); v[6] = TX_SUB(e[1], c);
   v[2] = TX_ADD(e[2], b); v[5] = TX_SUB(e[2], b);
   v[3] = TX_ADD(e[3], a); v[4] = TX_SUB(e[3], a);
}

static void TX_FN(idct16)(TX_V *v)
{
   TX_V e[8], s[8], t[8];
   int i;
   for (i = 0; i < 8; i++)
      e[i] = v[2 * i];
   TX_FN(idct8)(e);
   TX_ROT(s[0], s[7], v[1],  v[15], RVP9_C30, -RVP9_C2,  RVP9_C2,  RVP9_C30);
   TX_ROT(s[1], s[6], v[9],  v[7],  RVP9_C14, -RVP9_C18, RVP9_C18, RVP9_C14);
   TX_ROT(s[2], s[5], v[5],  v[11], RVP9_C22, -RVP9_C10, RVP9_C10, RVP9_C22);
   TX_ROT(s[3], s[4], v[13], v[3],  RVP9_C6,  -RVP9_C26, RVP9_C26, RVP9_C6);
   t[0] = TX_ADD(s[0], s[1]); t[1] = TX_SUB(s[0], s[1]);
   t[2] = TX_SUB(s[3], s[2]); t[3] = TX_ADD(s[2], s[3]);
   t[4] = TX_ADD(s[4], s[5]); t[5] = TX_SUB(s[4], s[5]);
   t[6] = TX_SUB(s[7], s[6]); t[7] = TX_ADD(s[6], s[7]);
   TX_ROT(t[1], t[6], t[1], t[6], -RVP9_C8,  RVP9_C24, RVP9_C24, RVP9_C8);
   TX_ROT(t[2], t[5], t[2], t[5], -RVP9_C24, -RVP9_C8, -RVP9_C8, RVP9_C24);
   s[0] = TX_ADD(t[0], t[3]); s[3] = TX_SUB(t[0], t[3]);
   s[1] = TX_ADD(t[1], t[2]); s[2] = TX_SUB(t[1], t[2]);
   s[4] = TX_SUB(t[7], t[4]); s[7] = TX_ADD(t[4], t[7]);
   s[5] = TX_SUB(t[6], t[5]); s[6] = TX_ADD(t[5], t[6]);
   TX_ROT(s[2], s[5], s[2], s[5], -RVP9_C16, RVP9_C16, RVP9_C16, RVP9_C16);
   TX_ROT(s[3], s[4], s[3], s[4], -RVP9_C16, RVP9_C16, RVP9_C16, RVP9_C16);
   for (i = 0; i < 8; i++)
   {
      v[i]      = TX_ADD(e[i], s[7 - i]);
      v[15 - i] = TX_SUB(e[i], s[7 - i]);
   }
}

static void TX_FN(idct32)(TX_V *v)
{
   TX_V e[16], s[16], t[16];
   int i;
   for (i = 0; i < 16; i++)
      e[i] = v[2 * i];
   TX_FN(idct16)(e);
   TX_ROT(s[0], s[15], v[1],  v[31], RVP9_C31, -RVP9_C1,  RVP9_C1,  RVP9_C31);
   TX_ROT(s[1], s[14], v[17], v[15], RVP9_C15, -RVP9_C17, RVP9_C17, RVP9_C15);
   TX_ROT(s[2], s[13], v[9],  v[23], RVP9_C23, -RVP9_C9,  RVP9_C9,  RVP9_C23);
   TX_ROT(s[3], s[12], v[25], v[7],  RVP9_C7,  -RVP9_C25, RVP9_C25, RVP9_C7);
   TX_ROT(s[4], s[11], v[5],  v[27], RVP9_C27, -RVP9_C5,  RVP9_C5,  RVP9_C27);
   TX_ROT(s[5], s[10], v[21], v[11], RVP9_C11, -RVP9_C21, RVP9_C21, RVP9_C11);
   TX_ROT(s[6], s[9],  v[13], v[19], RVP9_C19, -RVP9_C13, RVP9_C13, RVP9_C19);
   TX_ROT(s[7], s[8],  v[29], v[3],  RVP9_C3,  -RVP9_C29, RVP9_C29, RVP9_C3);
   for (i = 0; i < 16; i += 4)
   {
      t[i]     = TX_ADD(s[i], s[i + 1]);
      t[i + 1] = TX_SUB(s[i], s[i + 1]);
      t[i + 2] = TX_SUB(s[i + 3], s[i + 2]);
      t[i + 3] = TX_ADD(s[i + 2], s[i + 3]);
   }
   TX_ROT(t[1], t[14], t[1], t[14], -RVP9_C4,  RVP9_C28,  RVP9_C28,  RVP9_C4);
   TX_ROT(t[2], t[13], t[2], t[13], -RVP9_C28, -RVP9_C4,  -RVP9_C4,  RVP9_C28);
   TX_ROT(t[5], t[10], t[5], t[10], -RVP9_C20, RVP9_C12,  RVP9_C12,  RVP9_C20);
   TX_ROT(t[6], t[9],  t[6], t[9],  -RVP9_C12, -RVP9_C20, -RVP9_C20, RVP9_C12);
   for (i = 0; i < 16; i += 8)
   {
      s[i]     = TX_ADD(t[i],     t[i + 3]);
      s[i + 1] = TX_ADD(t[i + 1], t[i + 2]);
      s[i + 2] = TX_SUB(t[i + 1], t[i + 2]);
      s[i + 3] = TX_SUB(t[i],     t[i + 3]);
      s[i + 4] = TX_SUB(t[i + 7], t[i + 4]);
      s[i + 5] = TX_SUB(t[i + 6], t[i + 5]);
      s[i + 6] = TX_ADD(t[i + 5], t[i + 6]);
      s[i + 7] = TX_ADD(t[i + 4], t[i + 7]);
   }
   TX_ROT(s[2], s[13], s[2], s[13], -RVP9_C8,  RVP9_C24, RVP9_C24, RVP9_C8);
   TX_ROT(s[3], s[12], s[3], s[12], -RVP9_C8,  RVP9_C24, RVP9_C24, RVP9_C8);
   TX_ROT(s[4], s[11], s[4], s[11], -RVP9_C24, -RVP9_C8, -RVP9_C8, RVP9_C24);
   TX_ROT(s[5], s[10], s[5], s[10], -RVP9_C24, -RVP9_C8, -RVP9_C8, RVP9_C24);
   for (i = 0; i < 4; i++)
   {
      t[i]      = TX_ADD(s[i],      s[7 - i]);
      t[7 - i]  = TX_SUB(s[i],      s[7 - i]);
      t[8 + i]  = TX_SUB(s[15 - i], s[8 + i]);
      t[15 - i] = TX_ADD(s[8 + i],  s[15 - i]);
   }
   for (i = 4; i < 8; i++)
      TX_ROT(t[i], t[15 - i], t[i], t[15 - i],
            -RVP9_C16, RVP9_C16, RVP9_C16, RVP9_C16);
   for (i = 0; i < 16; i++)
   {
      v[i]      = TX_ADD(e[i], t[15 - i]);
      v[31 - i] = TX_SUB(e[i], t[15 - i]);
   }
}

static INLINE void TX_FN(iadst4)(TX_V *v)
{
   const TX_V a = v[0], b = v[1], c = v[2], d = v[3];
   TX_SUM4(v[0], a, RVP9_S1, b, RVP9_S3,  c, RVP9_S4,  d, RVP9_S2);
   TX_SUM4(v[1], a, RVP9_S2, b, RVP9_S3,  c, -RVP9_S1, d, -RVP9_S4);
   TX_SUM4(v[2], a, RVP9_S3, b, 0,        c, -RVP9_S3, d, RVP9_S3);
   TX_SUM4(v[3], a, RVP9_S4, b, -RVP9_S3, c, RVP9_S2,  d, -RVP9_S1);
}

static void TX_FN(iadst8)(TX_V *v)
{
   TX_V s[8], x[8];
   TX_HALF(s[0], s[1], s[4], s[5],
         v[7], v[0], RVP9_C2,  RVP9_C30, RVP9_C30, -RVP9_C2,
         v[3], v[4], RVP9_C18, RVP9_C14, RVP9_C14, -RVP9_C18);
   TX_HALF(s[2], s[3], s[6], s[7],
         v[5], v[2], RVP9_C10, RVP9_C22, RVP9_C22, -RVP9_C10,
         v[1], v[6], RVP9_C26, RVP9_C6,  RVP9_C6,  -RVP9_C26);
   x[0] = TX_ADD(s[0], s[2]);
   x[1] = TX_ADD(s[1], s[3]);
   x[2] = TX_SUB(s[0], s[2]);
   x[3] = TX_SUB(s[1], s[3]);
   TX_HALF(x[4], x[5], x[6], x[7],
         s[4], s[5], RVP9_C8,   RVP9_C24, RVP9_C24, -RVP9_C8,
         s[6], s[7], -RVP9_C24, RVP9_C8,  RVP9_C8,  RVP9_C24);
   TX_ROT(x[2], x[3], x[2], x[3], RVP9_C16, RVP9_C16, RVP9_C16, -RVP9_C16);
   TX_ROT(x[6], x[7], x[6], x[7], RVP9_C16, RVP9_C16, RVP9_C16, -RVP9_C16);
   v[0] = x[0];         v[1] = TX_NEG(x[4]);
   v[2] = x[6];         v[3] = TX_NEG(x[2]);
   v[4] = x[3];         v[5] = TX_NEG(x[7]);
   v[6] = x[5];         v[7] = TX_NEG(x[1]);
}

static void TX_FN(iadst16)(TX_V *v)
{
   TX_V s[16], x[16];
   int i;
   TX_HALF(s[0], s[1], s[8], s[9],
         v[15], v[0],  RVP9_C1,  RVP9_C31, RVP9_C31, -RVP9_C1,
         v[7],  v[8],  RVP9_C17, RVP9_C15, RVP9_C15, -RVP9_C17);
   TX_HALF(s[2], s[3], s[10], s[11],
         v[13], v[2],  RVP9_C5,  RVP9_C27, RVP9_C27, -RVP9_C5,
         v[5],  v[10], RVP9_C21, RVP9_C11, RVP9_C11, -RVP9_C21);
   TX_HALF(s[4], s[5], s[12], s[13],
         v[11], v[4],  RVP9_C9,  RVP9_C23, RVP9_C23, -RVP9_C9,
         v[3],  v[12], RVP9_C25, RVP9_C7,  RVP9_C7,  -RVP9_C25);
   TX_HALF(s[6], s[7], s[14], s[15],
         v[9],  v[6],  RVP9_C13, RVP9_C19, RVP9_C19, -RVP9_C13,
         v[1],  v[14], RVP9_C29, RVP9_C3,  RVP9_C3,  -RVP9_C29);
   for (i = 0; i < 4; i++)
   {
      x[i]     = TX_ADD(s[i], s[i + 4]);
      x[i + 4] = TX_SUB(s[i], s[i + 4]);
   }
   TX_HALF(x[8], x[9], x[12], x[13],
         s[8],  s[9],  RVP9_C4,   RVP9_C28, RVP9_C28, -RVP9_C4,
         s[12], s[13], -RVP9_C28, RVP9_C4,  RVP9_C4,  RVP9_C28);
   TX_HALF(x[10], x[11], x[14], x[15],
         s[10], s[11], RVP9_C20,  RVP9_C12, RVP9_C12, -RVP9_C20,
         s[14], s[15], -RVP9_C12, RVP9_C20, RVP9_C20, RVP9_C12);
   for (i = 0; i < 16; i += 8)
   {
      s[i]     = TX_ADD(x[i],     x[i + 2]);
      s[i + 1] = TX_ADD(x[i + 1], x[i + 3]);
      s[i + 2] = TX_SUB(x[i],     x[i + 2]);
      s[i + 3] = TX_SUB(x[i + 1], x[i + 3]);
      TX_HALF(s[i + 4], s[i + 5], s[i + 6], s[i + 7],
            x[i + 4], x[i + 5], RVP9_C8,   RVP9_C24, RVP9_C24, -RVP9_C8,
            x[i + 6], x[i + 7], -RVP9_C24, RVP9_C8,  RVP9_C8,  RVP9_C24);
   }
   TX_ROT(s[2],  s[3],  s[2],  s[3],  -RVP9_C16, -RVP9_C16, RVP9_C16,  -RVP9_C16);
   TX_ROT(s[6],  s[7],  s[6],  s[7],  RVP9_C16,  RVP9_C16,  -RVP9_C16, RVP9_C16);
   TX_ROT(s[10], s[11], s[10], s[11], RVP9_C16,  RVP9_C16,  -RVP9_C16, RVP9_C16);
   TX_ROT(s[14], s[15], s[14], s[15], -RVP9_C16, -RVP9_C16, RVP9_C16,  -RVP9_C16);
   v[0]  = s[0];          v[1]  = TX_NEG(s[8]);
   v[2]  = s[12];         v[3]  = TX_NEG(s[4]);
   v[4]  = s[6];          v[5]  = s[14];
   v[6]  = s[10];         v[7]  = s[2];
   v[8]  = s[3];          v[9]  = s[11];
   v[10] = s[15];         v[11] = s[7];
   v[12] = s[5];          v[13] = TX_NEG(s[13]);
   v[14] = s[9];          v[15] = TX_NEG(s[1]);
}

static void TX_FN(transform)(TX_V *v, int tx_size, int adst)
{
   switch (tx_size)
   {
      case 0:
         if (adst)
            TX_FN(iadst4)(v);
         else
            TX_FN(idct4)(v);
         break;
      case 1:
         if (adst)
            TX_FN(iadst8)(v);
         else
            TX_FN(idct8)(v);
         break;
      case 2:
         if (adst)
            TX_FN(iadst16)(v);
         else
            TX_FN(idct16)(v);
         break;
      default:
         TX_FN(idct32)(v);
         break;
   }
}

/* The residual of a block, in rows of 8 for one of 4x4 and as wide as
 * the block for the others, in @res. All of @coefs past the first @rows
 * and @cols, each a power of two, is zero. @tmp is as large as @res.
 * @tx_type: 0 = DCT both ways, 1 = ADST down, 2 = ADST across, 3 = ADST */
static void TX_FN(inverse)(const rvp9_tran *coefs, int tx_size, int tx_type,
      int rows, int cols, TX_T *tmp, int16_t *res)
{
   TX_V v[32];
   const int n     = 4 << tx_size;
   const int width = n < 8 ? 8 : n;
   const int shift = tx_size > 1 ? 6 : 4 + tx_size;
   int x, y, k;
#if TX_LANES > 1
   int i;
#endif

   /* the rows that have coefficients, lanes of them at a time */
   for (y = 0; y < rows; y += TX_LANES)
   {
      const rvp9_tran *c = coefs + y * n;
      TX_T *t            = tmp + y * width;
#if TX_LANES == 8
      for (k = 0; k < cols; k += 8)
      {
         for (i = 0; i < 8; i++)
            v[k + i] = i < n ? rvp9_tx_load8(c + i * n + k, n) : TX_ZERO;
         rvp9_tx_turn8(v + k);
      }
#elif TX_LANES == 4
      for (k = 0; k < cols; k += 4)
      {
         for (i = 0; i < 4; i++)
            v[k + i] = rvp9_tx_load4(c + i * n + k);
         rvp9_tx_turn4(v + k);
      }
#else
      for (k = 0; k < cols; k++)
         v[k] = (TX_T)c[k];
#endif
      for (; k < n; k++)
         v[k] = TX_ZERO;
      TX_FN(transform)(v, tx_size, tx_type >> 1);
#if TX_LANES == 1
      for (k = 0; k < n; k++)
         t[k] = v[k];
#else
      for (k = 0; k < n; k += TX_LANES)
      {
#if TX_LANES == 8
         rvp9_tx_turn8(v + k);
         for (i = 0; i < width && i < 8 && i < n; i++)
            rvp9_tx_store8(t + i * width + k, v[k + i]);
#else
         rvp9_tx_turn4(v + k);
         for (i = 0; i < 4; i++)
            rvp9_tx_store4(t + i * width + k, v[k + i]);
#endif
      }
#endif
   }
   if (rows < TX_LANES)
      rows = TX_LANES < n ? TX_LANES : n;
   for (x = 0; x < n; x += TX_LANES)
   {
      for (k = 0; k < rows; k++)
#if TX_LANES == 8
         v[k] = rvp9_tx_get8(tmp + k * width + x);
#elif TX_LANES == 4
         v[k] = rvp9_tx_load4(tmp + k * width + x);
#else
         v[k] = tmp[k * width + x];
#endif
      for (; k < n; k++)
         v[k] = TX_ZERO;
      TX_FN(transform)(v, tx_size, tx_type & 1);
      for (k = 0; k < n; k++)
#if TX_LANES == 8
         rvp9_tx_store8(res + k * width + x, rvp9_tx_scale8(v[k], shift));
#elif TX_LANES == 4
         rvp9_tx_keep4(res + k * width + x, v[k], shift);
#else
      {
         /* saturated as the vectors are, past what a sample can hold */
#if TX_BITS == 16
         int r = (int)v[k] + (1 << (shift - 1));
         if (r > 32767)
            r = 32767;
         r >>= shift;
#else
         int r = (v[k] + (1 << (shift - 1))) >> shift;
         if (r > 32767)
            r = 32767;
         else if (r < -32768)
            r = -32768;
#endif
         res[k * width + x] = (int16_t)r;
      }
#endif
   }
}

#undef TX_FN
#undef TX_T
#undef TX_V
#undef TX_W
#undef TX_ZERO
#undef TX_LANES
#undef TX_ADD
#undef TX_SUB
#undef TX_NEG
#undef TX_K
#undef TX_M
#undef TX_A
#undef TX_S
#undef TX_RND
#undef TX_R1
#undef TX_PAIR
#undef TX_DONE
#undef TX_LO
#undef TX_HI
#undef TX_MUL
#undef TX_MAC
#undef TX_M2
#undef TX_ROT
#undef TX_HALF
#undef TX_SUM4
