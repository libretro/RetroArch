/* Copyright  (C) 2010-2024 The RetroArch team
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

/* Self-contained WebP decoder for libretro. No external dependencies.
 * Supports VP8L (lossless, all 4 transforms) and VP8 (lossy): full
 * key-frame decode -- coefficient tokens, dequantisation, the DCT/WHT
 * inverse transforms, 4x4 and 16x16 intra prediction, both the simple
 * and normal loop filters, fancy chroma upsampling and YUV->RGB. Only
 * VP8 key frames occur in WebP, so inter-frame prediction (motion
 * vectors, golden/altref reference frames) is intentionally absent.
 *
 * Alpha (ALPH chunks, all filter methods) is applied to lossy images,
 * and animated WebP (ANMF) is decoded into fully composited canvas
 * frames following the container spec's canvas/blend/dispose model.
 *
 * An ICCP profile (matrix/TRC) takes the output to sRGB, a row at a
 * time as rows are made, and every frame of an animation before it
 * is blended.
 * EXIF orientation is applied to animation canvases and by the shared
 * still-image loader. Raw still/row decoder APIs retain coded order.
 * What it does not implement: encoding, other EXIF/XMP metadata or
 * fragments (an abandoned spec draft). */

#include <formats/image_orientation.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <retro_inline.h>
#include <retro_endianness.h>
#include <formats/image.h>
#include <formats/image_cms.h>
#include <formats/rwebp.h>
#include <formats/rvp8.h>

/* ===== RIFF Container ===== */

static uint32_t rw32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1]<<8) |
          ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

#define RW_CC(a,b,c,d) \
   ((uint32_t)(a)|((uint32_t)(b)<<8)|((uint32_t)(c)<<16)|((uint32_t)(d)<<24))

typedef struct
{
   const uint8_t *vp8;  size_t vp8s;
   const uint8_t *vp8l; size_t vp8ls;
   const uint8_t *alph; size_t alphs;
   const uint8_t *iccp; size_t iccps;
   int lossless;
} rw_ctr;

/* An ICCP profile, read where it lies, to sRGB; NULL when it changes
 * nothing or cannot be used (WebP is RGB: a grey one is not) */
static image_cms_t *rw_cms_new(const uint8_t *icc, size_t len)
{
   struct image_cms_space sp;
   if (     !icc || image_cms_icc_is_gray(icc, len)
         || !image_cms_space_from_icc(&sp, icc, len))
      return NULL;
   return image_cms_new(&sp, 0);
}

static int rw_parse_prefix(const uint8_t *b, size_t l, size_t total, rw_ctr *c)
{
   size_t p;
   const uint8_t *pend_alph = NULL;
   size_t pend_alphs = 0;
   memset(c, 0, sizeof(*c));
   if (l < 12 || rw32(b) != RW_CC('R','I','F','F')
       || rw32(b+8) != RW_CC('W','E','B','P'))
      return 0;
   for (p = 12; p + 8 <= l; )
   {
      uint32_t tag = rw32(b+p);
      uint32_t sz  = rw32(b+p+4);
      const uint8_t *d = b + p + 8;
      if (sz > l - p - 8)
      {
         /* Only a final top-level image may start early. In particular
          * no later profile or frame can change this selection. */
         size_t left = total - p - 8;
         if (tag == RW_CC('V','P','8','L') && !c->vp8 && !c->vp8l
               && sz <= left && left - sz <= (sz & 1u)
               && l - p - 8 >= 5)
         {
            c->vp8l = d;
            c->vp8ls = sz;
            c->lossless = 1;
         }
         else if (tag == RW_CC('V','P','8',' ') && !c->vp8 && !c->vp8l
               && sz <= left && left - sz <= (sz & 1u)
               && l - p - 8 >= 10 && !(d[0] & 1)
               && ((rw32(d) >> 5) & 0x7ffff) <= l - p - 8 - 10)
         {
            c->vp8 = d;
            c->vp8s = sz;
            c->alph = pend_alph;
            c->alphs = pend_alphs;
         }
         break;
      }
      if (tag == RW_CC('V','P','8',' ') && !c->vp8)
      {
         c->vp8 = d; c->vp8s = sz; c->lossless = 0;
         /* An ALPH chunk pairs only with the lossy image of the same
          * (top-level) image; it always precedes its VP8 chunk. */
         c->alph = pend_alph; c->alphs = pend_alphs;
      }
      else if (tag == RW_CC('V','P','8','L') && !c->vp8l)
      { c->vp8l = d; c->vp8ls = sz; c->lossless = 1; }
      else if (tag == RW_CC('A','L','P','H'))
      { pend_alph = d; pend_alphs = sz; }
      else if (tag == RW_CC('I','C','C','P') && !c->iccp)
      { c->iccp = d; c->iccps = sz; }
      else if (tag == RW_CC('A','N','M','F') && sz >= 16)
      {
         /* Scan this frame's local chunks; commit the frame's image
          * together with the SAME frame's ALPH (if any). Alpha from a
          * different frame must never be applied - animation deltas
          * carry per-frame alpha covering only their changed region. */
         const uint8_t *fa = NULL, *fv = NULL, *fl = NULL;
         size_t fas = 0, fvs = 0, fls = 0;
         size_t sp;
         for (sp = 16; sp + 8 <= sz; )
         {
            uint32_t st = rw32(d+sp), ss = rw32(d+sp+4);
            if (sp+8+ss > sz) break;
            if (st == RW_CC('V','P','8',' ') && !fv)
            { fv = d+sp+8; fvs = ss; }
            else if (st == RW_CC('V','P','8','L') && !fl)
            { fl = d+sp+8; fls = ss; }
            else if (st == RW_CC('A','L','P','H') && !fa)
            { fa = d+sp+8; fas = ss; }
            sp += 8 + ((ss+1) & ~(size_t)1);
         }
         if (fl && !c->vp8l && !c->vp8)
         { c->vp8l = fl; c->vp8ls = fls; c->lossless = 1; }
         else if (fv && !c->vp8 && !c->vp8l)
         {
            c->vp8 = fv; c->vp8s = fvs; c->lossless = 0;
            c->alph = fa; c->alphs = fas;
         }
      }
      p += 8 + ((sz+1) & ~(size_t)1);
   }
   if (!c->vp8) { c->alph = NULL; c->alphs = 0; }
   return (c->vp8 || c->vp8l);
}

static int rw_parse(const uint8_t *b, size_t l, rw_ctr *c)
{
   return rw_parse_prefix(b, l, l, c);
}

/* ===== VP8L LSB Bit Reader ===== */

typedef struct { const uint8_t *buf, *end; uint64_t val; int nb; bool partial; } vbr;

static void vbr_init(vbr *b, const uint8_t *d, size_t l)
{ b->buf = d; b->end = d + l; b->val = 0; b->nb = 0; b->partial = false; }

static INLINE void vbr_fill(vbr *b)
{ while (b->nb < 56 && b->buf < b->end)
  { b->val |= (uint64_t)(*b->buf++) << b->nb; b->nb += 8; } }

static INLINE uint32_t vbr_read(vbr *b, int n)
{
   uint32_t v;
   if (b->nb < n) vbr_fill(b);
   v = (uint32_t)(b->val & (((uint64_t)1 << n) - 1));
   b->val >>= n; b->nb -= n;
   return v;
}

/* ===== VP8L Huffman Tables ===== */

#define VH_MAXCL 15
#define VH_ROOT  8   /* HUFFMAN_TABLE_BITS */

/* Two-level canonical Huffman table, ported from libwebp BuildHuffmanTable.
 * Each entry packs (bits << 16) | value. In the root table (1 << VH_ROOT
 * entries) an entry with bits > VH_ROOT is a pointer: value is the offset
 * (relative to the entry) to its second-level table, and bits is the total
 * code length. Otherwise value is the symbol and bits its code length. */
typedef struct { uint32_t *t; size_t off; int sz, rb; } vh;

/* Where the tables live: one block that every table of a stream is
 * carved out of in turn, rather than an allocation per table.  An
 * image with a meta-Huffman image has five tables per group and can
 * have hundreds of groups, and each table used to cost a calloc of its
 * own plus a malloc and free of its symbol scratch - all of it at
 * decode time, and per frame for an animation.  The block grows by
 * doubling when a table does not fit, which can move it, so a table
 * is recorded by its offset and the pointers are set once the last
 * one is built (vh_arena_bind).  A fixed arena (the code-length
 * table's, on the stack) cannot grow and fails instead. */
typedef struct { uint32_t *base; size_t used, cap; int fixed; } vh_arena;

static uint32_t *vh_arena_take(vh_arena *a, size_t n, size_t *off)
{
   if (n > a->cap - a->used)
   {
      size_t    cap = a->cap ? a->cap : 1024;
      uint32_t *nb;
      if (a->fixed)
         return NULL;
      while (cap - a->used < n)
         cap *= 2;
      if (!(nb = (uint32_t*)realloc(a->base, cap * sizeof(uint32_t))))
         return NULL;
      a->base = nb;
      a->cap  = cap;
   }
   *off     = a->used;
   a->used += n;
   memset(a->base + *off, 0, n * sizeof(uint32_t));
   return a->base + *off;
}

/* GetNextKey: reversed-prefix increment (libwebp). */
static uint32_t vh_next_key(uint32_t key, int len)
{
   uint32_t step = 1u << (len - 1);
   while (key & step) step >>= 1;
   return step ? (key & (step - 1)) + step : key;
}

/* ReplicateValue: fill table[0], table[step], ... table[end-step]. */
static void vh_replicate(uint32_t *table, int step, int end, uint32_t code)
{
   int cur = end;
   do { cur -= step; table[cur] = code; } while (cur > 0);
}

/* NextTableBitSize: size (in bits) of the 2nd-level table for prefix at len. */
static int vh_next_tbl_bits(const int *count, int len, int root_bits)
{
   int left = 1 << (len - root_bits);
   while (len < VH_MAXCL)
   {
      left -= count[len];
      if (left <= 0) break;
      ++len; left <<= 1;
   }
   return len - root_bits;
}

/* sorted is the caller's symbol scratch, room for ns entries.  Not a
 * stack array here: as int sorted[4096] it was 16 KiB in one frame -
 * twice the 8 KiB a GEKKO thread gets (the GEKKO STACKSIZE in
 * rthreads.c) - and this is reachable from a task handler, so it runs
 * on a worker rather than the main thread whenever the task queue is
 * threaded: task_file_load_handler -> task_image_load_handler ->
 * task_image_process -> image_transfer_process -> rwebp_process_image
 * -> ... -> vh_build, and the same via task_overlay_handler.  Wii and
 * GameCube build HAVE_RWEBP and HAVE_THREADS both.  So the stream
 * decode carries it, allocated once with the code-length scratch,
 * instead of every table allocating and freeing its own.
 *
 * uint16_t rather than int as well: every value here is a symbol
 * index, bounded by the ns > 4096 rejection below, and every read
 * of it is already masked with 0xFFFF. */
static int vh_build(vh *h, const uint8_t *lens, int ns, int root,
      uint16_t *sorted, vh_arena *a)
{
   int count[VH_MAXCL + 1], offset[VH_MAXCL + 1];
   int total_size = 1 << root;
   int len, symbol, i, pass;
   uint32_t *t = NULL;

   if (ns > 4096)
      return -1;
   memset(count, 0, sizeof(count));
   for (symbol = 0; symbol < ns; symbol++)
   {
      if (lens[symbol] > VH_MAXCL)
         return -1;
      count[lens[symbol]]++;
   }
   if (count[0] == ns)
      return -1;

   offset[1] = 0;
   for (len = 1; len < VH_MAXCL; len++)
   {
      if (count[len] > (1 << len))
         return -1;
      offset[len + 1] = offset[len] + count[len];
   }
   for (symbol = 0; symbol < ns; symbol++)
   {
      int cl = lens[symbol];
      if (cl > 0) sorted[offset[cl]++] = (uint16_t)symbol;
   }

   /* Single-symbol special case: 0-bit code returns that symbol. */
   if (offset[VH_MAXCL] == 1)
   {
      total_size = 1 << root;
      if (!(h->t = vh_arena_take(a, (size_t)total_size, &h->off)))
         return -1;
      h->sz = total_size; h->rb = root;
      for (i = 0; i < total_size; i++)
         h->t[i] = (uint32_t)(sorted[0] & 0xFFFF);
      return 0;
   }

   /* Two passes over the identical libwebp walk: pass 0 measures total_size,
    * pass 1 fills. Structure mirrors libwebp BuildHuffmanTable exactly. */
   for (pass = 0; pass < 2; pass++)
   {
      int c2[VH_MAXCL + 1];
      int step;
      uint32_t low = 0xffffffffu;
      uint32_t mask = (1 << root) - 1;
      uint32_t key = 0;
      int table_bits = root, table_size = 1 << table_bits;
      int table_off = 0;   /* offset (from base) of current 2nd-level table */

      memcpy(c2, count, sizeof(c2));
      total_size = 1 << root;
      symbol = 0;

      /* Root table. */
      for (len = 1, step = 2; len <= root; len++, step <<= 1)
         for (; c2[len] > 0; c2[len]--)
         {
            if (pass == 1)
            {
               uint32_t code = (uint32_t)((len << 16) | (sorted[symbol] & 0xFFFF));
               vh_replicate(&t[key], step, table_size, code);
            }
            symbol++;
            key = vh_next_key(key, len);
         }

      /* Second-level tables. */
      for (len = root + 1, step = 2; len <= VH_MAXCL; len++, step <<= 1)
         for (; c2[len] > 0; c2[len]--)
         {
            if ((key & mask) != low)
            {
               table_off += table_size;        /* advance past previous table */
               table_bits = vh_next_tbl_bits(c2, len, root);  /* live count */
               table_size = 1 << table_bits;
               total_size += table_size;
               low = key & mask;
               if (pass == 1)
                  t[low] = 0x80000000u
                         | (uint32_t)((table_bits + root) << 16)
                         | (uint32_t)(table_off & 0xFFFF);
            }
            if (pass == 1)
            {
               uint32_t code = (uint32_t)(((len - root) << 16) | (sorted[symbol] & 0xFFFF));
               vh_replicate(&t[table_off + (key >> root)], step, table_size, code);
            }
            symbol++;
            key = vh_next_key(key, len);
         }

      if (pass == 0
            && !(t = vh_arena_take(a, (size_t)total_size + 1, &h->off)))
         return -1;
   }

   h->t = t; h->sz = total_size; h->rb = root;
   return 0;
}

static INLINE int vh_read(const vh *h, vbr *b)
{
   uint32_t e;
   int idx, nbits;
   vbr_fill(b);
   idx = (int)(b->val & ((1u << h->rb) - 1));
   e = h->t[idx];
   if (e & 0x80000000u)
   {
      /* pointer entry: extra nbits in [30:16], subtable offset in [15:0] */
      int so = (int)(e & 0xFFFF);
      nbits = (int)((e >> 16) & 0x7FFF) - h->rb;
      b->val >>= h->rb; b->nb -= h->rb;
      e = h->t[so + (int)(b->val & ((1u << nbits) - 1))];
   }
   { int cl = (int)((e >> 16) & 0x7FFF); if (cl > 0) { b->val >>= cl; b->nb -= cl; } }
   return (int)(e & 0xFFFF);
}

/* Code-length alphabet order */
static const uint8_t vh_cl_order[19] =
   {17,18,0,1,2,3,4,5,16,6,7,8,9,10,11,12,13,14,15};

static int vh_read_codes(vbr *br, int ns, uint8_t *lens)
{
   int i;
   memset(lens, 0, ns);
   if (vbr_read(br, 1)) /* simple */
   {
      int n = vbr_read(br, 1) + 1;
      int f8 = vbr_read(br, 1);
      int s0 = vbr_read(br, f8 ? 8 : 1);
      if (s0 < ns) lens[s0] = 1;
      if (n == 2)
      {
         int s1 = vbr_read(br, 8);
         if (s1 < ns) lens[s1] = 1;
      }
   }
   else
   {
      uint8_t cl[19];
      uint16_t cls[19];
      /* Code lengths are three bits, so no code here is longer than
       * the 7-bit root: one root table and no second level, 128
       * entries and the build's spare one. */
      uint32_t clb[(1 << 7) + 1];
      vh_arena cla;
      vh clt;
      int ncl, prev = 8, si, ms;
      cla.base = clb; cla.used = 0;
      cla.cap  = sizeof(clb) / sizeof(clb[0]); cla.fixed = 1;
      memset(&clt, 0, sizeof(clt));
      memset(cl, 0, 19);
      ncl = vbr_read(br, 4) + 4;
      if (ncl > 19) ncl = 19;
      for (i = 0; i < ncl; i++)
         cl[vh_cl_order[i]] = (uint8_t)vbr_read(br, 3);
      if (vh_build(&clt, cl, 19, 7, cls, &cla) < 0) return -1;
      ms = ns;
      if (vbr_read(br, 1))
      {
         int nb = 2 + 2 * vbr_read(br, 3);
         ms = 2 + vbr_read(br, nb);
         if (ms > ns) return -1;   /* invalid per libwebp */
      }
      si = 0;
      while (si < ns)
      {
         int c;
         if (ms-- == 0) break;     /* code-count budget, per libwebp */
         c = vh_read(&clt, br);
         if (c < 16) { lens[si++] = (uint8_t)c; if (c) prev = c; }
         else
         {
            int slot = c - 16;
            int extra = (slot == 0) ? 2 : (slot == 1) ? 3 : 7;
            int roff  = (slot == 0) ? 3 : (slot == 1) ? 3 : 11;
            int r = (int)vbr_read(br, extra) + roff;
            int val = (c == 16) ? prev : 0;
            if (si + r > ns) break;
            while (r-- > 0) lens[si++] = (uint8_t)val;
         }
      }
   }
   return 0;
}

/* ===== VP8L Pixel Math ===== */

static INLINE uint32_t px_add(uint32_t a, uint32_t b)
{
   return ((((a>>8)&0xFF00FF)+((b>>8)&0xFF00FF))&0xFF00FF)<<8 |
          (((a&0xFF00FF)+(b&0xFF00FF))&0xFF00FF);
}
static INLINE uint32_t px_avg2(uint32_t a, uint32_t b)
{ return (((a^b)&0xFEFEFEFEu)>>1)+(a&b); }
static INLINE int px_abs(int x) { return x<0?-x:x; }
static INLINE int px_clb(int v) { return v<0?0:v>255?255:v; }

static uint32_t px_select(uint32_t TL, uint32_t T, uint32_t L)
{
   /* libwebp Select(top, left, top_left):
    * (sum |L-TL|) - (sum |T-TL|) <= 0 ? T : L */
   int d = px_abs((int)((L>>24)&0xFF)-(int)((TL>>24)&0xFF)) - px_abs((int)((T>>24)&0xFF)-(int)((TL>>24)&0xFF))
         + px_abs((int)((L>>16)&0xFF)-(int)((TL>>16)&0xFF)) - px_abs((int)((T>>16)&0xFF)-(int)((TL>>16)&0xFF))
         + px_abs((int)((L>> 8)&0xFF)-(int)((TL>> 8)&0xFF)) - px_abs((int)((T>> 8)&0xFF)-(int)((TL>> 8)&0xFF))
         + px_abs((int)( L     &0xFF)-(int)( TL     &0xFF)) - px_abs((int)( T     &0xFF)-(int)( TL     &0xFF));
   return d <= 0 ? T : L;
}
static uint32_t px_casf(uint32_t a, uint32_t b, uint32_t c)
{
   return ((uint32_t)px_clb((int)((a>>24)&0xFF)+(int)((b>>24)&0xFF)-(int)((c>>24)&0xFF))<<24)
        | ((uint32_t)px_clb((int)((a>>16)&0xFF)+(int)((b>>16)&0xFF)-(int)((c>>16)&0xFF))<<16)
        | ((uint32_t)px_clb((int)((a>> 8)&0xFF)+(int)((b>> 8)&0xFF)-(int)((c>> 8)&0xFF))<< 8)
        |  (uint32_t)px_clb((int)( a     &0xFF)+(int)( b     &0xFF)-(int)( c     &0xFF));
}
static uint32_t px_cash(uint32_t a, uint32_t b)
{
   return ((uint32_t)px_clb((int)((a>>24)&0xFF)+((int)((a>>24)&0xFF)-(int)((b>>24)&0xFF))/2)<<24)
        | ((uint32_t)px_clb((int)((a>>16)&0xFF)+((int)((a>>16)&0xFF)-(int)((b>>16)&0xFF))/2)<<16)
        | ((uint32_t)px_clb((int)((a>> 8)&0xFF)+((int)((a>> 8)&0xFF)-(int)((b>> 8)&0xFF))/2)<< 8)
        |  (uint32_t)px_clb((int)( a     &0xFF)+((int)( a     &0xFF)-(int)( b     &0xFF))/2);
}

static uint32_t px_predict(int m, uint32_t L, uint32_t T, uint32_t TL, uint32_t TR)
{
   switch (m)
   {
      case 0: return 0xFF000000u;
      case 1: return L;
      case 2: return T;
      case 3: return TR;
      case 4: return TL;
      case 5: return px_avg2(px_avg2(L,TR),T);
      case 6: return px_avg2(L,TL);
      case 7: return px_avg2(L,T);
      case 8: return px_avg2(TL,T);
      case 9: return px_avg2(T,TR);
      case 10: return px_avg2(px_avg2(L,TL),px_avg2(T,TR));
      case 11: return px_select(TL,T,L);
      case 12: return px_casf(L,T,TL);
      case 13: return px_cash(px_avg2(L,T),TL);
      default: return 0xFF000000u;
   }
}

/* Distance mapping, per libwebp PlaneCodeToDistance: the decoded distance
 * prefix value ("plane code") 1..120 maps through kCodeToPlane to a 2D
 * (x,y) offset; values above 120 are linear distances (code - 120). */
static const uint8_t vl_code_to_plane[120] = {
   0x18, 0x07, 0x17, 0x19, 0x28, 0x06, 0x27, 0x29, 0x16, 0x1a, 0x26, 0x2a,
   0x38, 0x05, 0x37, 0x39, 0x15, 0x1b, 0x36, 0x3a, 0x25, 0x2b, 0x48, 0x04,
   0x47, 0x49, 0x14, 0x1c, 0x35, 0x3b, 0x46, 0x4a, 0x24, 0x2c, 0x58, 0x45,
   0x4b, 0x34, 0x3c, 0x03, 0x57, 0x59, 0x13, 0x1d, 0x56, 0x5a, 0x23, 0x2d,
   0x44, 0x4c, 0x55, 0x5b, 0x33, 0x3d, 0x68, 0x02, 0x67, 0x69, 0x12, 0x1e,
   0x66, 0x6a, 0x22, 0x2e, 0x54, 0x5c, 0x43, 0x4d, 0x65, 0x6b, 0x32, 0x3e,
   0x78, 0x01, 0x77, 0x79, 0x53, 0x5d, 0x11, 0x1f, 0x64, 0x6c, 0x42, 0x4e,
   0x76, 0x7a, 0x21, 0x2f, 0x75, 0x7b, 0x31, 0x3f, 0x63, 0x6d, 0x52, 0x5e,
   0x00, 0x74, 0x7c, 0x41, 0x4f, 0x10, 0x20, 0x62, 0x6e, 0x30, 0x73, 0x7d,
   0x51, 0x5f, 0x40, 0x72, 0x7e, 0x61, 0x6f, 0x50, 0x71, 0x7f, 0x60, 0x70
};

static int vl_plane_to_dist(int xsize, int plane_code)
{
   int dist_code, yoffset, xoffset, dist;
   if (plane_code > 120)
      return plane_code - 120;
   dist_code = vl_code_to_plane[plane_code - 1];
   yoffset = dist_code >> 4;
   xoffset = 8 - (dist_code & 0xF);
   dist = yoffset * xsize + xoffset;
   return (dist >= 1) ? dist : 1;
}

static int vl_prefix(int c, vbr *br)
{
   int ri, extra, off;
   if (c < 4) return c + 1;
   ri = (c - 2) >> 1;
   extra = ri;
   if (extra > 24) extra = 24;
   off = (2 + ((c - 2) & 1)) << ri;
   return off + (int)vbr_read(br, extra) + 1;
}

/* ===== VP8L Pixel Decode ===== */

/* One Huffman group = 5 trees (green+len / red / blue / alpha / dist). */
typedef struct { vh t[5]; } vh_group;

/* Read a single Huffman group's 5 trees. The green tree's alphabet is
 * enlarged by the color-cache size (shared across all groups). */
static int vl_read_group(vbr *br, vh_group *g, int ccs, uint8_t *cl,
      uint16_t *sorted, vh_arena *a)
{
   int ns[5], i;
   ns[0] = 256 + 24 + ccs; ns[1] = 256; ns[2] = 256; ns[3] = 256; ns[4] = 40;
   for (i = 0; i < 5; i++)
   {
      if (vh_read_codes(br, ns[i], cl) < 0 || (br->partial && br->nb < 0))
         return -1;
      if (vh_build(&g->t[i], cl, ns[i], VH_ROOT, sorted, a) < 0) return -1;
   }
   return 0;
}

/* Point every table at where it ended up in the arena. */
static void vh_arena_bind(vh_group *groups, int num_groups,
      const vh_arena *a)
{
   int gi, i;
   for (gi = 0; gi < num_groups; gi++)
      for (i = 0; i < 5; i++)
         groups[gi].t[i].t = a->base + groups[gi].t[i].off;
}

/* Forward decl: entropy image is itself a VP8L image stream (no transforms,
 * no meta-Huffman recursion, but may carry its own color cache). */
static uint32_t *vl_decode_stream(vbr *br, int w, int h, int allow_meta);

/* Decode a spatially-coded ARGB image of size w x h.
 * allow_meta: if nonzero, a meta-Huffman (entropy) image may select a
 * different Huffman group per (x >> hbits, y >> hbits) block. Sub-images
 * (transform data, entropy image) pass allow_meta = 0. */
/* Resumable VP8L stream decode state: the bit reader, colour cache,
 * Huffman groups and entropy image persist between pixel batches. */
typedef struct vlds
{
   vbr *br;
   uint32_t *pix;
   uint32_t  ring_mask; /* nonzero: pix is a ring of ring_mask + 1 words */
   uint8_t  *pix8;      /* vlds_begin's bytes8: green only, a byte each */
   uint32_t *huff_img;
   vh_group *groups;
   uint32_t *tables;    /* the arena every group's tables are in */
   uint32_t *cc;
   uint8_t *cl;
   int ccb, ccs;
   int hbits, hxs;
   int num_groups;
   int w, h;
   int pi;
} vlds;

static void vlds_abort(vlds *s)
{
   free(s->cl);
   free(s->cc);
   free(s->huff_img);
   free(s->tables);
   free(s->groups);
   free(s->pix);
   free(s->pix8);
   memset(s, 0, sizeof(*s));
}

/* Parse the stream prologue (colour cache, entropy image, Huffman
 * groups) and allocate the pixel buffer. Returns 0 on success.
 * bytes8: a caller that only wants green (ALPH alpha) and can take it
 * as a byte a pixel - the stream's pixels then go into a bytes8-byte
 * buffer (pix8) as their green alone, unless a colour cache needs the
 * whole ARGB to hash, when it is the words as ever. */
/* The farthest back an LZ77 copy can reach: distance prefix 39 gives
 * at most 3 << 18 + 2^18 = 2^20, less the 120 short plane codes */
#define VL_RING_BITS 20

static int vlds_begin(vlds *s, vbr *br, int w, int h, int allow_meta,
      size_t bytes8, int ring, size_t storage_width)
{
   uint32_t *pix = NULL;
   uint32_t *huff_img = NULL;
   vh_group *groups = NULL;
   uint32_t *cc = NULL;
   uint8_t *cl = NULL;
   vh_arena arena;
   int ccb = 0, ccs = 0;
   int hbits = 0, hxs = 0;
   int num_groups = 1, gi;

   memset(s, 0, sizeof(*s));
   memset(&arena, 0, sizeof(arena));

   /* --- Color cache (before Huffman codes, per DecodeImageStream) --- */
   if (vbr_read(br, 1))
   {
      ccb = vbr_read(br, 4);
      if (ccb < 1 || ccb > 11) return -1;
      ccs = 1 << ccb;
      cc = (uint32_t*)calloc(ccs, sizeof(uint32_t));
      if (!cc) return -1;
   }

   /* --- Meta-Huffman (entropy image) --- */
   if (allow_meta && vbr_read(br, 1))
   {
      int hp = 2 + (int)vbr_read(br, 3);   /* MIN_HUFFMAN_BITS + bits(3) */
      int hys, hpix, i, maxg = 1;
      hxs = (w + (1 << hp) - 1) >> hp;
      hys = (h + (1 << hp) - 1) >> hp;
      hpix = hxs * hys;
      huff_img = vl_decode_stream(br, hxs, hys, 0);
      if (!huff_img) { free(cc); return -1; }
      hbits = hp;
      for (i = 0; i < hpix; i++)
      {
         int group = (int)((huff_img[i] >> 8) & 0xFFFF);  /* red<<8 | green */
         huff_img[i] = (uint32_t)group;
         if (group >= maxg) maxg = group + 1;
      }
      num_groups = maxg;
   }

   /* --- Read the Huffman groups --- */
   /* Code lengths (4096 bytes) and the table build's symbol scratch
    * (4096 uint16_t) in one block, for every table of the stream.  The
    * arena starts at the five root tables of every group, which is
    * all most groups need; second-level tables grow it. */
   cl = (uint8_t*)malloc(4096 + 4096 * sizeof(uint16_t));
   if (!cl) goto bfail;
   groups = (vh_group*)calloc(num_groups, sizeof(vh_group));
   if (!groups) goto bfail;
   arena.cap  = (size_t)num_groups * 5 * (1 << VH_ROOT) + 1024;
   arena.base = (uint32_t*)malloc(arena.cap * sizeof(uint32_t));
   if (!arena.base) goto bfail;
   for (gi = 0; gi < num_groups; gi++)
      if (vl_read_group(br, &groups[gi], ccs, cl,
               (uint16_t*)(cl + 4096), &arena) < 0) goto bfail;
   vh_arena_bind(groups, num_groups, &arena);

   if (bytes8 && !cc)
   {
      if (ring && bytes8 > ((size_t)1 << VL_RING_BITS))
      {
         bytes8       = (size_t)1 << VL_RING_BITS;
         s->ring_mask = ((uint32_t)1 << VL_RING_BITS) - 1;
      }
      if (!(s->pix8 = (uint8_t*)malloc(bytes8)))
         goto bfail;
   }
   else if (ring && (size_t)w * h > ((size_t)1 << VL_RING_BITS))
   {
      /* ring: the pixels go to a caller that takes them row by row as
       * they complete (vlbd_stream_row), so only as many need keeping
       * as a copy can reach back over */
      pix = (uint32_t*)malloc(((size_t)1 << VL_RING_BITS) * sizeof(uint32_t));
      if (!pix) goto bfail;
      s->ring_mask = ((uint32_t)1 << VL_RING_BITS) - 1;
   }
   else
   {
      pix = (uint32_t*)malloc(storage_width * h * sizeof(uint32_t));
      if (!pix) goto bfail;
   }

   s->br = br;
   s->pix = pix;
   s->huff_img = huff_img;
   s->groups = groups;
   s->tables = arena.base;
   s->cc = cc;
   s->cl = cl;
   s->ccb = ccb; s->ccs = ccs;
   s->hbits = hbits; s->hxs = hxs;
   s->num_groups = num_groups;
   s->w = w; s->h = h;
   s->pi = 0;
   return 0;

bfail:
   free(cl);
   free(cc);
   free(huff_img);
   free(arena.base);
   free(groups);
   return -1;
}

/* Decode up to npix pixels (an LZ77 run in progress may slightly
 * overshoot). Returns 1 while pixels remain, 0 when complete. The loop
 * body is the original decode loop verbatim over the state struct. */
static int vlds_pixels(vlds *s, int npix)
{
   vbr *br = s->br;
   uint32_t *pix = s->pix;
   uint32_t *huff_img = s->huff_img;
   uint32_t *cc = s->cc;
   const int ccb = s->ccb, ccs = s->ccs;
   const int hbits = s->hbits, hxs = s->hxs;
   const int num_groups = s->num_groups;
   const int w = s->w, h = s->h;
   int pi = s->pi;
   int stop = pi + npix;

   while (pi < w * h && pi < stop)
   {
      int x = pi % w, y = pi / w;
      vh_group *g;
      int sym;
      if (huff_img)
      {
         int mi = huff_img[hxs * (y >> hbits) + (x >> hbits)];
         if (mi < 0 || mi >= num_groups) mi = 0;
         g = &s->groups[mi];
      }
      else
         g = &s->groups[0];

      sym = vh_read(&g->t[0], br);
      if (sym < 256)
      {
         int r = vh_read(&g->t[1], br);
         int b = vh_read(&g->t[2], br);
         int a = vh_read(&g->t[3], br);
         uint32_t argb = ((uint32_t)a<<24)|((uint32_t)r<<16)|((uint32_t)sym<<8)|(uint32_t)b;
         pix[pi++] = argb;
         if (cc) cc[(0x1E35A7BDu * argb) >> (32 - ccb)] = argb;
      }
      else if (sym < 256 + 24)
      {
         int lc = sym - 256;
         int length = vl_prefix(lc, br);
         int dc = vh_read(&g->t[4], br);
         int dist = vl_plane_to_dist(w, vl_prefix(dc, br));
         int k;
         for (k = 0; k < length && pi < w * h; k++)
         {
            int src = pi - dist;
            uint32_t argb = (src >= 0) ? pix[src] : 0xFF000000u;
            pix[pi++] = argb;
            if (cc) cc[(0x1E35A7BDu * argb) >> (32 - ccb)] = argb;
         }
      }
      else
      {
         int ci = sym - 256 - 24;
         pix[pi++] = (cc && ci < ccs) ? cc[ci] : 0xFF000000u;
      }
   }
   s->pi = pi;
   return (pi < w * h) ? 1 : 0;
}

/* vlds_pixels into a ring (ring_mask): the same decode, positions taken
 * modulo the ring.  The caller takes each row out of the ring as it
 * completes and before npix more can come round onto it. */
static int vlds_pixels_ring(vlds *s, int npix)
{
   vbr *br = s->br;
   uint32_t *pix = s->pix;
   const uint32_t m = s->ring_mask;
   uint32_t *huff_img = s->huff_img;
   uint32_t *cc = s->cc;
   const int ccb = s->ccb, ccs = s->ccs;
   const int hbits = s->hbits, hxs = s->hxs;
   const int num_groups = s->num_groups;
   const int w = s->w, n = s->w * s->h;
   int pi = s->pi;
   int stop = pi + npix;

   while (pi < n && pi < stop)
   {
      vh_group *g;
      int sym;
      if (huff_img)
      {
         int x = pi % w, y = pi / w;
         int mi = huff_img[hxs * (y >> hbits) + (x >> hbits)];
         if (mi < 0 || mi >= num_groups) mi = 0;
         g = &s->groups[mi];
      }
      else
         g = &s->groups[0];

      sym = vh_read(&g->t[0], br);
      if (sym < 256)
      {
         int r = vh_read(&g->t[1], br);
         int b = vh_read(&g->t[2], br);
         int a = vh_read(&g->t[3], br);
         uint32_t argb = ((uint32_t)a<<24)|((uint32_t)r<<16)|((uint32_t)sym<<8)|(uint32_t)b;
         pix[pi++ & m] = argb;
         if (cc) cc[(0x1E35A7BDu * argb) >> (32 - ccb)] = argb;
      }
      else if (sym < 256 + 24)
      {
         int length = vl_prefix(sym - 256, br);
         int dc     = vh_read(&g->t[4], br);
         int dist   = vl_plane_to_dist(w, vl_prefix(dc, br));
         int k;
         for (k = 0; k < length && pi < n; k++)
         {
            int src = pi - dist;
            uint32_t argb = (src >= 0) ? pix[src & m] : 0xFF000000u;
            pix[pi++ & m] = argb;
            if (cc) cc[(0x1E35A7BDu * argb) >> (32 - ccb)] = argb;
         }
      }
      else
      {
         int ci = sym - 256 - 24;
         pix[pi++ & m] = (cc && ci < ccs) ? cc[ci] : 0xFF000000u;
      }
   }
   s->pi = pi;
   return (pi < n) ? 1 : 0;
}

/* vlds_pixels for a pix8 stream: the same symbols read, green kept.
 * No colour cache here (vlds_begin keeps those on words), so red, blue
 * and alpha are read past and nothing needs them; an LZ77 copy copies
 * the green bytes, and one from before the image gives the opaque
 * black's green, 0. */
static int vlds_pixels8(vlds *s, int npix)
{
   vbr *br = s->br;
   uint8_t *pix = s->pix8;
   const uint32_t m = s->ring_mask ? s->ring_mask : 0xFFFFFFFFu;
   uint32_t *huff_img = s->huff_img;
   const int hbits = s->hbits, hxs = s->hxs;
   const int num_groups = s->num_groups;
   const int w = s->w, n = s->w * s->h;
   int pi = s->pi;
   int stop = pi + npix;

   while (pi < n && pi < stop)
   {
      vh_group *g;
      int sym;
      if (huff_img)
      {
         int x = pi % w, y = pi / w;
         int mi = huff_img[hxs * (y >> hbits) + (x >> hbits)];
         if (mi < 0 || mi >= num_groups) mi = 0;
         g = &s->groups[mi];
      }
      else
         g = &s->groups[0];

      sym = vh_read(&g->t[0], br);
      if (sym < 256)
      {
         vh_read(&g->t[1], br);
         vh_read(&g->t[2], br);
         vh_read(&g->t[3], br);
         pix[pi++ & m] = (uint8_t)sym;
      }
      else if (sym < 256 + 24)
      {
         int length = vl_prefix(sym - 256, br);
         int dc     = vh_read(&g->t[4], br);
         int dist   = vl_plane_to_dist(w, vl_prefix(dc, br));
         int k;
         for (k = 0; k < length && pi < n; k++, pi++)
            pix[pi & m] = (pi - dist >= 0) ? pix[(pi - dist) & m] : 0;
      }
      else
         pix[pi++ & m] = 0;   /* a cache symbol with no cache: opaque black */
   }
   s->pi = pi;
   return (pi < n) ? 1 : 0;
}

/* Detach the pixel buffer (ownership to caller) and free the rest. */
static uint32_t *vlds_finish(vlds *s)
{
   uint32_t *pix = s->pix;
   s->pix = NULL;
   vlds_abort(s);
   return pix;
}

static uint32_t *vl_decode_stream(vbr *br, int w, int h, int allow_meta)
{
   vlds s;
   if (vlds_begin(&s, br, w, h, allow_meta, 0, 0, w) != 0)
      return NULL;
   /* Transform and entropy images share the header reader. Stop a
    * short probe before using its zero-padded pixels as tree indices. */
   do
   {
      int more = vlds_pixels(&s, br->partial ? 4096 : w * h);
      if (br->partial && br->nb < 0)
      {
         vlds_abort(&s);
         return NULL;
      }
      if (!more) break;
   } while (1);
   return vlds_finish(&s);
}

/* Back-compat wrapper: sub-images never use meta-Huffman. */
static uint32_t *vl_decode_pixels(vbr *br, int w, int h)
{
   return vl_decode_stream(br, w, h, 0);
}
/* ===== VP8L Full Decode with Transforms ===== */

#define XF_PRED 0
#define XF_CCOL 1
#define XF_SUBG 2
#define XF_CIDX 3
#define XF_MAX  4

typedef struct { int type, bits, dw, dh; uint32_t *data; } xf_t;

/* Decode a VP8L stream body (transforms + pixels + inverse transforms).
 * The caller supplies dimensions and a positioned bit reader; used both by
 * regular VP8L images (after the signature/size header) and by headerless
 * ALPH-chunk lossless alpha streams. */
/* Resumable VP8L body state: parsed transforms plus the pixel-stream
 * state, and a row cursor for the inverse-transform stage. */
typedef struct vlbd
{
   vlds st;
   xf_t xf[XF_MAX];
   int nxf;
   uint32_t width, height;
   int cw, ch;
   int xi;          /* current inverse transform (reverse order) */
   int xrow;        /* row cursor within the current transform */
   int swap_rb;     /* emit memory R,G,B,A words instead of ARGB */
   const image_cms_t *cms; /* final rows to sRGB, or NULL */
   int swrow;       /* final-buffer rows already swapped/converted */
   /* vlbd_stream_row: one work row for all inverse transforms,
    * each predictor stage's previous output row, and the width each
    * stage reads and writes */
   uint32_t *srow;
   int lend_rows;
   uint32_t *sprev[XF_MAX];
   int sw_in[XF_MAX], sw_out[XF_MAX];
} vlbd;

/* Swap the R and B channel bytes of n words, optionally in place (ARGB <-> the
 * memory R,G,B,A layout). */
static void vl_swap_into(uint32_t *p, const uint32_t *src, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      uint32_t v = src[i];
      p[i] = (v & 0xFF00FF00u) | ((v & 0xFF) << 16) | ((v >> 16) & 0xFF);
   }
}

static void vl_swap_px(uint32_t *p, size_t n)
{
   vl_swap_into(p, p, n);
}

static void vlbd_abort(vlbd *s)
{
   int i;
   vlds_abort(&s->st);
   free(s->srow);
   for (i = 0; i < XF_MAX; i++)
      free(s->sprev[i]);
   for (i = 0; i < s->nxf; i++)
      free(s->xf[i].data);
   memset(s, 0, sizeof(*s));
}

/* Parse the transform table and the pixel-stream prologue.  green8:
 * the caller wants green alone (ALPH alpha); when no transform but the
 * colour-indexing and subtract-green ones is used - neither of which
 * lets red, blue or alpha reach green - the pixels go to st.pix8 as a
 * byte each.  ring: the caller takes rows as they complete (a ring past
 * 2^20 pixels, vlds_begin). */
static int vlbd_begin(vlbd *s, vbr *br2, uint32_t width, uint32_t height,
      int green8, int ring)
{
   int nxf = 0, cw, ch;
   xf_t *xf;

   memset(s, 0, sizeof(*s));
   if (width > 16384 || height > 16384) return -1;
   xf = s->xf;
   cw = (int)width; ch = (int)height;

   /* Read transforms */
   while (vbr_read(br2, 1))
   {
      int tt = vbr_read(br2, 2);
      xf_t *x;
      if (nxf >= XF_MAX) goto xfail;
      s->sw_out[nxf] = cw;
      x = &xf[nxf++];
      x->type = tt;

      switch (tt)
      {
         case XF_PRED:
         case XF_CCOL:
         {
            int bb = vbr_read(br2, 3) + 2;
            int bw = ((cw-1) >> bb) + 1;
            int bh = ((ch-1) >> bb) + 1;
            x->bits = bb; x->dw = bw; x->dh = bh;
            x->data = vl_decode_pixels(br2, bw, bh);
            if (!x->data) goto xfail;
            break;
         }
         case XF_SUBG:
            break;
         case XF_CIDX:
         {
            int nc = vbr_read(br2, 8) + 1, bits, pi2;
            x->dw = nc; x->dh = 1;
            x->data = vl_decode_pixels(br2, nc, 1);
            if (!x->data) goto xfail;
            /* Delta-decode palette */
            for (pi2 = 1; pi2 < nc; pi2++)
               x->data[pi2] = px_add(x->data[pi2], x->data[pi2-1]);
            if      (nc <= 2)  bits = 3;
            else if (nc <= 4)  bits = 2;
            else if (nc <= 16) bits = 1;
            else               bits = 0;
            x->bits = bits;
            if (bits > 0) cw = ((cw + (1 << bits) - 1) >> bits);
            break;
         }
      }
   }

   s->nxf = nxf;
   s->width = width; s->height = height;
   s->cw = cw; s->ch = ch;
   s->xi = nxf - 1;
   s->xrow = 0;

   {
      size_t bytes8 = 0;
      if (green8)
      {
         int i, ncidx = 0;
         for (i = 0; i < nxf; i++)
         {
            if (xf[i].type == XF_CIDX)
               ncidx++;
            else if (xf[i].type != XF_SUBG)
               break;
         }
         if (i == nxf && ncidx <= 1)
            bytes8 = (size_t)cw * ch;
      }
      if (vlds_begin(&s->st, br2, cw, ch, 1, bytes8, ring, ring ? (size_t)cw : width) != 0)
         goto xfail;
   }
   return 0;

xfail:
   {
      int i;
      for (i = 0; i < nxf; i++) free(xf[i].data);
   }
   memset(s, 0, sizeof(*s));
   return -1;
}

/* Expand from the right so each packed word survives until its last
 * index is read. The destination can start at or after the source. */
static void vl_expand_palette(uint32_t *dst, const uint32_t *src,
      int width, const xf_t *xf)
{
   int x, bits = xf->bits;
   int per = 8 >> bits;
   for (x = width - 1; x >= 0; x--)
   {
      int shift = (x & ((1 << bits) - 1)) * per;
      int idx = (src[x >> bits] >> (8 + shift)) & ((1 << per) - 1);
      dst[x] = xf->data[idx < xf->dw ? idx : 0];
   }
}

/* Apply up to nrows rows of the current inverse transform. Predictors
 * run top down. Packed palettes expand bottom up in the final buffer,
 * so xrow counts completed rows from the bottom for that pass.
 *
 * When swap_rb is set, output rows are converted to memory R,G,B,A
 * order as they become final: rows completed by the LAST transform
 * pass are swapped at the end of the same call, while they are still
 * cache-warm, instead of by a whole-image post-pass over cold memory.
 * The predictor transform reads the row above the one being predicted,
 * so mid-pass its most recent completed row is left unswapped until
 * the following call has moved past it (pointwise transforms have no
 * such dependency). Transform-less streams have no pass to fuse into;
 * for those the swap runs as its own sliced stage below, and the same
 * branch flushes any deferred tail row. */
static int vlbd_xform_rows(vlbd *s, int nrows)
{
   uint32_t *pix = s->st.pix;
   const uint32_t width = s->width;
   const uint32_t height = s->height;
   int cw = s->cw;
   int r0, r1;
   int was_last, ptype;

   if (s->xi < 0)
   {
      if ((s->swap_rb || s->cms) && s->swrow < (int)height)
      {
         int r1s = s->swrow + nrows;
         uint32_t *fin = s->st.pix + (size_t)s->swrow * width;
         size_t    n;
         if (r1s > (int)height) r1s = (int)height;
         n = (size_t)(r1s - s->swrow) * width;
         if (s->swap_rb)
            vl_swap_px(fin, n);
         if (s->cms)
            image_cms_row(s->cms, fin, n, s->swap_rb != 0);
         s->swrow = r1s;
         return (s->swrow < (int)height) ? 1 : 0;
      }
      return 0;
   }
   r0 = s->xrow;
   r1 = r0 + nrows;
   if (r1 > (int)height) r1 = (int)height;
   was_last = (s->xi == 0);
   ptype    = s->xf[s->xi].type;

   {
      xf_t *x = &s->xf[s->xi];
      switch (x->type)
      {
         case XF_CIDX:
         {
            uint32_t *pal = x->data;
            int nc = x->dw, rw = s->sw_out[s->xi];
            int y;
            if (!x->bits)
            {
               size_t j, j1 = (size_t)r1 * cw;
               for (j = (size_t)r0 * cw; j < j1; j++)
               {
                  int idx = (int)((pix[j] >> 8) & 0xFF);
                  pix[j]  = pal[idx < nc ? idx : 0];
               }
               break;
            }
            for (y = (int)height - r0 - 1; y >= (int)height - r1; y--)
               vl_expand_palette(pix + (size_t)y * rw, pix + (size_t)y * cw, rw, x);
            if (r1 == (int)height)
               s->cw = rw;
            break;
         }
         case XF_SUBG:
         {
            int j, j0 = r0 * cw, j1 = r1 * cw;
            for (j = j0; j < j1; j++)
            {
               uint32_t c = pix[j];
               uint32_t g = (c >> 8) & 0xFF;
               uint32_t r = (((c >> 16) & 0xFF) + g) & 0xFF;
               uint32_t b2 = ((c & 0xFF) + g) & 0xFF;
               pix[j] = (c & 0xFF00FF00u) | (r << 16) | b2;
            }
            break;
         }
         case XF_PRED:
         {
            int bw = x->dw;
            uint32_t *td = x->data;
            int px2, py2;
            for (py2 = r0; py2 < r1; py2++)
            {
               for (px2 = 0; px2 < cw; px2++)
               {
                  uint32_t L  = (px2 > 0)            ? pix[py2*cw+px2-1]     : 0xFF000000u;
                  uint32_t T  = (py2 > 0)             ? pix[(py2-1)*cw+px2]   : 0xFF000000u;
                  uint32_t TL = (px2>0 && py2>0)      ? pix[(py2-1)*cw+px2-1] : 0xFF000000u;
                  /* TR at the last column wraps to the current row's
                   * first pixel (libwebp reads upper[x+1] in the flat
                   * buffer, which is contiguous with the next row). */
                  uint32_t TR = (py2 > 0)             ? pix[(py2-1)*cw+px2+1] : 0xFF000000u;
                  int bx = px2 >> x->bits, by = py2 >> x->bits;
                  int mode;
                  if (bx >= bw) bx = bw - 1;
                  mode = (td[by * bw + bx] >> 8) & 0xF;
                  if (px2 == 0 && py2 == 0) mode = 0;
                  else if (px2 == 0) mode = 2;
                  else if (py2 == 0) mode = 1;
                  pix[py2*cw+px2] = px_add(pix[py2*cw+px2], px_predict(mode, L, T, TL, TR));
               }
            }
            break;
         }
         case XF_CCOL:
         {
            int bw = x->dw;
            uint32_t *td = x->data;
            int px2, py2;
            for (py2 = r0; py2 < r1; py2++)
            {
               for (px2 = 0; px2 < cw; px2++)
               {
                  int bx = px2 >> x->bits, by = py2 >> x->bits;
                  uint32_t td2, c2;
                  int8_t g2r, g2b, r2b;
                  int r, g, b2;
                  if (bx >= bw) bx = bw - 1;
                  td2 = td[by * bw + bx];
                  /* libwebp ColorCodeToMultipliers: green_to_red in the
                   * BLUE byte, green_to_blue in GREEN, red_to_blue in RED. */
                  g2r = (int8_t)(td2 & 0xFF);
                  g2b = (int8_t)((td2 >>  8) & 0xFF);
                  r2b = (int8_t)((td2 >> 16) & 0xFF);
                  c2 = pix[py2 * cw + px2];
                  /* Channel values are SIGNED in the color transform
                   * (libwebp ColorTransformDelta takes int8_t). */
                  g = (int)(int8_t)((c2 >> 8) & 0xFF);
                  r = (int)((c2 >> 16) & 0xFF);
                  b2 = (int)(c2 & 0xFF);
                  r = (r + ((g2r * g) >> 5)) & 0xFF;
                  b2 = b2 + ((g2b * g) >> 5);
                  b2 = (b2 + ((r2b * (int)(int8_t)r) >> 5)) & 0xFF;
                  pix[py2*cw+px2] = (c2 & 0xFF00FF00u) | ((uint32_t)r << 16) | (uint32_t)b2;
               }
            }
            break;
         }
      }
   }

   if (r1 >= (int)height)
   {
      s->xi--;
      s->xrow = 0;
   }
   else
      s->xrow = r1;

   /* Fused channel swap: rows written by the last transform pass are
    * final, so convert them while they are still cache-warm. A still
    * in-flight predictor pass will read its most recent row as the
    * prediction context of the next call, so that row is deferred one
    * call (the completion case swaps through height regardless). Packed
    * palette slices finish at the bottom first. */
   if ((s->swap_rb || s->cms) && was_last)
   {
      int safe = r1;
      if (ptype == XF_PRED && r1 < (int)height)
         safe = r1 - 1;
      if (safe > s->swrow)
      {
         int first = (ptype == XF_CIDX && s->xf[0].bits)
                   ? (int)height - safe : s->swrow;
         uint32_t *fin = pix + (size_t)first * width;
         size_t    n   = (size_t)(safe - s->swrow) * width;
         if (s->swap_rb)
            vl_swap_px(fin, n);
         /* To sRGB with the swap, on the same rows */
         if (s->cms)
            image_cms_row(s->cms, fin, n, s->swap_rb != 0);
         s->swrow = safe;
      }
   }
   return (s->xi >= 0) ? 1 : 0;
}

/* Detach the finished pixel buffer and free the rest. */
static uint32_t *vlbd_finish(vlbd *s)
{
   uint32_t *pix = s->st.pix;
   int i;
   s->st.pix = NULL;
   vlds_abort(&s->st);
   for (i = 0; i < s->nxf; i++)
      free(s->xf[i].data);
   memset(s, 0, sizeof(*s));
   return pix;
}

/* Row by row (rwebp_set_rows): every inverse transform run over one
 * row at a time, taken out of the pixel stream (a ring, for a big
 * image) the moment it completes, so no frame is ever held.  The
 * stream keeps its raw residuals - later LZ77 copies read those - and
 * only unchanged rows may be lent directly. A predictor stage predicts
 * from the row above as that stage left it, so each keeps its last
 * output row.  The passes are vlbd_xform_rows's, row for row. */
static int vlbd_stream_begin(vlbd *s)
{
   int i, cur = (int)s->width, maxw = (int)s->width;
   for (i = 0; i < s->nxf; i++)
   {
      const xf_t *x = &s->xf[i];
      s->sw_out[i] = cur;
      if (x->type == XF_CIDX && x->bits > 0)
         cur = (cur + (1 << x->bits) - 1) >> x->bits;
      s->sw_in[i] = cur;
   }
   if (cur != s->cw)
      return -1;
#ifndef MSB_FIRST
   /* Only a row that crosses the ring boundary needs unwrapping.
    * Channel conversion and colour management must never edit history. */
   s->lend_rows = !s->nxf && !s->swap_rb && !s->cms;
   if (s->lend_rows && (!s->st.ring_mask || !((s->st.ring_mask + 1) % cur)))
      return 0;
#endif
   if (!(s->srow = (uint32_t*)malloc((size_t)maxw * sizeof(uint32_t))))
      return -1;
   for (i = 0; i < s->nxf; i++)
   {
      if (s->xf[i].type != XF_PRED) continue;
#ifndef MSB_FIRST
      /* A sole predictor can keep its output in the work row if no
       * unwrapping or subsequent conversion can overwrite it. */
      if (s->nxf == 1 && !s->swap_rb && !s->cms
            && (!s->st.ring_mask || !((s->st.ring_mask + 1) % cur)))
         continue;
#endif
      if (!(s->sprev[i] = (uint32_t*)malloc(
                  (size_t)s->sw_in[i] * sizeof(uint32_t))))
         return -1;
   }
   return 0;
}

/* Row y, every transform undone, in the caller's channel order */
static uint32_t *vlbd_stream_row(vlbd *s, int y)
{
   const int cw  = s->cw;
   uint32_t *row = s->srow;
   const uint32_t *src;
   size_t at = (size_t)y * cw;
   int xi;
   if (s->st.ring_mask)
      at &= s->st.ring_mask;
   src = s->st.pix + at;
   if (s->st.ring_mask && at + cw > (size_t)s->st.ring_mask + 1)
   {
      size_t first = (size_t)s->st.ring_mask + 1 - at;
      memcpy(row, src, first * sizeof(*row));
      memcpy(row + first, s->st.pix, (cw - first) * sizeof(*row));
      src = row;
   }
   else if (s->lend_rows)
      return s->st.pix + at;
   if (!s->nxf)
   {
      if (s->swap_rb)
         vl_swap_into(row, src, cw);
      else if (src != row)
         memcpy(row, src, (size_t)cw * sizeof(*row));
      return row;
   }
   /* The first inverse transform reads residuals directly. Later
    * transforms run in place, leaving LZ77 history untouched. */
   for (xi = s->nxf - 1; xi >= 0; xi--)
   {
      xf_t *x = &s->xf[xi];
      const int sw = s->sw_in[xi];
      int px2;
      switch (x->type)
      {
         case XF_CIDX:
         {
            const uint32_t *pal = x->data;
            const int nc = x->dw, bits = x->bits, ow = s->sw_out[xi];
            if (bits == 0)
            {
               for (px2 = 0; px2 < sw; px2++)
               {
                  int idx = (int)((src[px2] >> 8) & 0xFF);
                  row[px2] = pal[idx < nc ? idx : 0];
               }
            }
            else
               vl_expand_palette(row, src, ow, x);
            break;
         }
         case XF_SUBG:
            for (px2 = 0; px2 < sw; px2++)
            {
               uint32_t c = src[px2];
               uint32_t g = (c >> 8) & 0xFF;
               uint32_t r = (((c >> 16) & 0xFF) + g) & 0xFF;
               uint32_t b2 = ((c & 0xFF) + g) & 0xFF;
               row[px2] = (c & 0xFF00FF00u) | (r << 16) | b2;
            }
            break;
         case XF_PRED:
         {
            const int bw = x->dw;
            const uint32_t *td = x->data;
            uint32_t *prev = s->sprev[xi] ? s->sprev[xi] : row;
            uint32_t TL = 0xFF000000u;
            for (px2 = 0; px2 < sw; px2++)
            {
               uint32_t L  = (px2 > 0)          ? row[px2-1]  : 0xFF000000u;
               uint32_t T  = (y > 0)            ? prev[px2]   : 0xFF000000u;
               /* TR at the last column wraps to this row's first pixel,
                * as in the whole-image pass */
               uint32_t TR = (y > 0)
                  ? (px2 + 1 < sw ? prev[px2+1] : row[0]) : 0xFF000000u;
               int bx = px2 >> x->bits, by = y >> x->bits;
               int mode;
               if (bx >= bw) bx = bw - 1;
               mode = (td[by * bw + bx] >> 8) & 0xF;
               if (px2 == 0 && y == 0) mode = 0;
               else if (px2 == 0) mode = 2;
               else if (y == 0) mode = 1;
               /* Preserve the old top for the next top-left before
                * advancing the predictor history in place. */
               row[px2] = px_add(src[px2], px_predict(mode, L, T, TL, TR));
               TL = T;
               if (prev != row) prev[px2] = row[px2];
            }
            break;
         }
         case XF_CCOL:
         {
            const int bw = x->dw;
            const uint32_t *td = x->data;
            for (px2 = 0; px2 < sw; px2++)
            {
               int bx = px2 >> x->bits, by = y >> x->bits;
               uint32_t td2, c2;
               int8_t g2r, g2b, r2b;
               int r, g, b2;
               if (bx >= bw) bx = bw - 1;
               td2 = td[by * bw + bx];
               g2r = (int8_t)(td2 & 0xFF);
               g2b = (int8_t)((td2 >>  8) & 0xFF);
               r2b = (int8_t)((td2 >> 16) & 0xFF);
               c2 = src[px2];
               g = (int)(int8_t)((c2 >> 8) & 0xFF);
               r = (int)((c2 >> 16) & 0xFF);
               b2 = (int)(c2 & 0xFF);
               r = (r + ((g2r * g) >> 5)) & 0xFF;
               b2 = b2 + ((g2b * g) >> 5);
               b2 = (b2 + ((r2b * (int)(int8_t)r) >> 5)) & 0xFF;
               row[px2] = (c2 & 0xFF00FF00u) | ((uint32_t)r << 16) | (uint32_t)b2;
            }
            break;
         }
      }
      src = row;
   }
   if (s->swap_rb)
      vl_swap_px(row, s->width);
   return row;
}

static uint32_t *vl_decode_body(vbr *brp, uint32_t width, uint32_t height,
      int swap_rb)
{
   vlbd s;
   if (vlbd_begin(&s, brp, width, height, 0, 0) != 0)
      return NULL;
   s.swap_rb = swap_rb;
   while (vlds_pixels(&s.st, s.cw * s.ch) > 0)
      ;
   /* Bounded row chunks (matching the sliced driver) keep the fused
    * channel swap in vlbd_xform_rows operating on cache-warm rows
    * instead of running one whole-image pass after another. */
   while (vlbd_xform_rows(&s, 64) > 0)
      ;
   return vlbd_finish(&s);
}

static uint32_t *vl_decode_full(const uint8_t *data, size_t len,
      unsigned *ow, unsigned *oh, int swap_rb)
{
   vbr br;
   uint32_t sig, width, height;
   uint32_t *pix;

   vbr_init(&br, data, len);
   sig = vbr_read(&br, 8);
   if (sig != 0x2F) return NULL;
   width = vbr_read(&br, 14) + 1;
   height = vbr_read(&br, 14) + 1;
   vbr_read(&br, 1); /* alpha_is_used */
   if (vbr_read(&br, 3) != 0) return NULL; /* version */
   pix = vl_decode_body(&br, width, height, swap_rb);
   if (pix) { *ow = width; *oh = height; }
   return pix;
}

/* ===== ALPH chunk (lossy alpha plane) =====
 * Header byte: bits 0-1 compression (0 raw, 1 VP8L), bits 2-3 filter
 * (0 none, 1 horizontal, 2 vertical, 3 gradient), bits 4-5 preprocessing,
 * bits 6-7 reserved (must be 0). The VP8L stream is headerless (no
 * signature or size); dimensions come from the VP8 frame. Alpha values
 * live in the green channel of the decoded ARGB. */

static INLINE int alph_grad(int a, int b, int c)
{
   int g = a + b - c;
   return ((g & ~0xFF) == 0) ? g : (g < 0) ? 0 : 255;
}

/* Read residuals from src. The destination can replace either src or
 * prev: the gradient saves the old top value before writing each byte. */
static void alph_unfilter_row(int filter, const uint8_t *prev,
      const uint8_t *src, uint8_t *row, int width)
{
   int i;
   switch (filter)
   {
      case 1: /* horizontal */
      {
         int pred = prev ? prev[0] : 0;
         for (i = 0; i < width; i++)
         {
            row[i] = (uint8_t)(pred + src[i]);
            pred = row[i];
         }
         break;
      }
      case 2: /* vertical */
         if (!prev) { alph_unfilter_row(1, NULL, src, row, width); break; }
         for (i = 0; i < width; i++)
            row[i] = (uint8_t)(prev[i] + src[i]);
         break;
      case 3: /* gradient */
         if (!prev) { alph_unfilter_row(1, NULL, src, row, width); break; }
         {
            int top = prev[0], top_left = top, left = top;
            for (i = 0; i < width; i++)
            {
               top = prev[i];
               left = (uint8_t)(src[i] + alph_grad(left, top, top_left));
               top_left = top;
               row[i] = (uint8_t)left;
            }
         }
         break;
      default:
         break;
   }
}

/* An ALPH chunk's plane, handed out a row at a time in order, so the
 * lossy frame can take its alpha as each of its rows is made - by the
 * sliced decode, the row sink, or the one-shot path alike - and no
 * frame-sized buffer has to exist just to carry it.
 *
 * Raw alpha (method 0) is the chunk's own bytes, borrowed.  VP8L alpha
 * (method 1) decodes as the rows are asked for, no further: a byte a
 * pixel when only green can reach the alpha (a palette and subtract-
 * green at most, no colour cache - what encoders make of alpha), with
 * palette indices expanded a row at a time; otherwise the words, every
 * transform run a row at a time (vlbd_stream_row).  Either way the
 * stream is held as far back as an LZ77 copy reaches (2^20 pixels) at
 * most, not as a frame.  Each row is unfiltered against the one above
 * it, in a row of its own. */
typedef struct
{
   const uint8_t *raw;     /* method 0: the chunk's rows, borrowed     */
   vlbd          *lb;      /* method 1: the VP8L stream                */
   vbr            br;      /* its bit reader (lb points at it)         */
   uint8_t       *lines;   /* decoded residuals and/or predictor history */
   uint8_t        first;   /* horizontal predictor for the next row */
   uint8_t       *plane;   /* alph_materialize: every row, final       */
   unsigned       w;       /* 0: no alpha (none, or it failed: opaque) */
   unsigned       h;
   unsigned       next;    /* the row the next alph_row must be        */
   int            filter;
   int            bits;    /* palette indices packed 2^bits to a byte  */
   uint8_t        lut[256];/* palette index (or green) -> alpha        */
} alph_st;

static void alph_end(alph_st *a)
{
   if (a->lb)
   {
      vlbd_abort(a->lb);
      free(a->lb);
   }
   free(a->lines);
   free(a->plane);
   memset(a, 0, sizeof(*a));
}

/* Returns 0, leaving no alpha (opaque kept), on any failure the header
 * can show: anything past it fails as the stream's own decode does.
 * a must not move once begun (the stream points at a->br). */
static int alph_begin(alph_st *a, const uint8_t *data, size_t len,
      unsigned w, unsigned h)
{
   int method, rsrv, k;
   size_t lines;

   memset(a, 0, sizeof(*a));
   if (len < 1 || w == 0 || h == 0)
      return 0;
   method    = data[0] & 3;
   a->filter = (data[0] >> 2) & 3;
   rsrv      = (data[0] >> 6) & 3;
   if (method > 1 || rsrv != 0)
      return 0;
   if (method == 0 && len - 1 < (size_t)w * h)
      return 0;
   /* Only filtered VP8L needs a residual row. Vertical and gradient
    * prediction need the entire previous row. */
   lines = (method && a->filter) + (a->filter >= 2);
   if (lines && !(a->lines = (uint8_t*)malloc((size_t)w * lines)))
      return 0;
   for (k = 0; k < 256; k++)
      a->lut[k] = (uint8_t)k;
   if (method == 0)
      a->raw = data + 1;
   else
   {
      vlbd *lb = (vlbd*)malloc(sizeof(*lb));
      int   i;
      vbr_init(&a->br, data + 1, len - 1);
      if (!lb || vlbd_begin(lb, &a->br, w, h, 1, 1) != 0)
      {
         free(lb);
         free(a->lines);
         a->lines = NULL;
         return 0;
      }
      a->lb = lb;
      if (!lb->st.pix8 && vlbd_stream_begin(lb) != 0)
      {
         alph_end(a);
         return 0;
      }
      for (i = 0; lb->st.pix8 && i < lb->nxf; i++)
         if (lb->xf[i].type == XF_CIDX)
         {
            const uint32_t *pal = lb->xf[i].data;
            int nc = lb->xf[i].dw;
            a->bits = lb->xf[i].bits;
            for (k = 0; k < 256; k++)
               a->lut[k] = (uint8_t)((pal[k < nc ? k : 0] >> 8) & 0xFF);
         }
   }
   a->w = w;
   a->h = h;
   return 1;
}

/* Unfiltered streams can write the alpha byte directly into the
 * colour row. Filtering and materialization need contiguous bytes. */
static INLINE void alph_store(uint8_t *row, uint32_t *out, unsigned x,
      uint8_t alpha)
{
   if (out)
      out[x] = (out[x] & 0x00FFFFFFu) | ((uint32_t)alpha << 24);
   else
      row[x] = alpha;
}

static void alph_stream_row(alph_st *a, unsigned y, uint8_t *row, uint32_t *out)
{
   vlbd    *lb   = a->lb;
   const int cw  = lb->cw;
   size_t   need = (size_t)(y + 1) * cw;
   unsigned x;
   while ((size_t)lb->st.pi < need)
   {
      int more = lb->st.pix8   ? vlds_pixels8(&lb->st, 65536)
         : lb->st.ring_mask    ? vlds_pixels_ring(&lb->st, 65536)
         :                       vlds_pixels(&lb->st, 65536);
      if (!more)
         break;
   }
   if (lb->st.pix8)
   {
      /* Consume the decoder ring before the next decode can reuse it.
       * Split at the wrap on a byte boundary, even for packed indices. */
      const uint8_t *pix = lb->st.pix8;
      size_t mask = lb->st.ring_mask;
      size_t at = (size_t)y * cw;
      x = 0;
      while (x < a->w)
      {
         size_t pos = at + (x >> a->bits);
         unsigned end = a->w;
         const uint8_t *in;
         if (mask)
         {
            size_t left;
            pos &= mask;
            left = mask + 1 - pos;
            if (left < (size_t)cw - (x >> a->bits))
               end = x + ((unsigned)left << a->bits);
         }
         in = pix + pos;
         if (!a->bits)
            for (; x < end; x++)
               alph_store(row, out, x, a->lut[*in++]);
         else
         {
            unsigned start = x;
            unsigned per = 8u >> a->bits;
            unsigned index_mask = (1u << per) - 1;
            for (; x < end; x++)
               alph_store(row, out, x, a->lut[(in[(x - start) >> a->bits]
                     >> ((x & ((1u << a->bits) - 1)) * per)) & index_mask]);
         }
      }
   }
   else
   {
      const uint32_t *argb = vlbd_stream_row(lb, (int)y);
      for (x = 0; x < a->w; x++)
         alph_store(row, out, x, (uint8_t)(argb[x] >> 8));   /* green */
   }
}

/* Row y's alpha into the top byte of each word of out (either channel
 * order keeps alpha there).  Rows come in order; one that does not, or
 * no alpha at all, leaves the row opaque. */
static void alph_row(alph_st *a, unsigned y, uint32_t *out)
{
   const uint8_t *src;
   unsigned x;

   if (!a->w || y != a->next || y >= a->h)
      return;
   if (a->plane)
      src = a->plane + (size_t)y * a->w;
   else
   {
      if (a->lb)
      {
         if (!a->filter)
         {
            alph_stream_row(a, y, NULL, out);
            a->next++;
            return;
         }
         alph_stream_row(a, y, a->lines, NULL);
         src = a->lines;
      }
      else
         src = a->raw + (size_t)y * a->w;

      if (a->filter == 1)
      {
         uint8_t pred = a->first;
         for (x = 0; x < a->w; x++)
         {
            pred = (uint8_t)(pred + src[x]);
            out[x] = (out[x] & 0x00FFFFFFu) | ((uint32_t)pred << 24);
         }
         a->first = (uint8_t)(out[0] >> 24);
         a->next++;
         return;
      }
      if (a->filter >= 2)
      {
         uint8_t *history = a->lines + (a->lb ? a->w : 0);
         alph_unfilter_row(a->filter, y ? history : NULL, src, history, (int)a->w);
         src = history;
      }
   }
   for (x = 0; x < a->w; x++)
      out[x] = (out[x] & 0x00FFFFFFu) | ((uint32_t)src[x] << 24);
   a->next++;
}

/* A words-path VP8L stream's rows (a predictor or colour cache), all
 * now, unfiltered into a byte plane, and the stream freed: for a frame
 * made whole, where the plane costs less than the stream held to the
 * end.  Raw and byte-path alpha stay as they are - they hold less. */
static void alph_materialize(alph_st *a)
{
   uint8_t *plane;
   unsigned y;
   if (!a->w || !a->lb || a->lb->st.pix8 || a->next)
      return;
   if (!(plane = (uint8_t*)malloc((size_t)a->w * a->h)))
      return;   /* streamed as it is, then */
   for (y = 0; y < a->h; y++)
   {
      uint8_t *row = plane + (size_t)y * a->w;
      alph_stream_row(a, y, row, NULL);
      alph_unfilter_row(a->filter, y ? row - a->w : NULL, row, row, (int)a->w);
   }
   vlbd_abort(a->lb);
   free(a->lb);
   a->lb = NULL;
   free(a->lines);
   a->lines = NULL;
   a->plane = plane;
}

/* A whole w*h frame's alpha at once (the one-shot and animation paths) */
static int alph_apply(const uint8_t *data, size_t len,
      unsigned w, unsigned h, uint32_t *pix)
{
   alph_st  a;
   unsigned y;
   if (!alph_begin(&a, data, len, w, h))
      return 0;
   for (y = 0; y < h; y++)
      alph_row(&a, y, pix + (size_t)y * w);
   alph_end(&a);
   return 1;
}



/* ===== Top-level ===== */

static uint32_t *rwebp_do(const uint8_t *buf, size_t len,
      unsigned *w, unsigned *h, bool rgba)
{
   rw_ctr c;
   uint32_t *pix = NULL;
   if (!rw_parse(buf, len, &c)) return NULL;
   /* Both decoders emit the requested channel order directly - the
    * lossy path at the YUV->RGB store (swap_rb), the lossless path
    * fused into the final inverse-transform pass - so no post-pass
    * swizzle is needed. The ALPH composite is order-agnostic: alpha
    * is the top byte of the word in both layouts. */
   if (c.vp8l && c.vp8ls > 0)
      pix = vl_decode_full(c.vp8l, c.vp8ls, w, h, rgba ? 1 : 0);
   if (!pix && c.vp8 && c.vp8s > 0)
   {
      pix = rvp8_decode(c.vp8, c.vp8s, w, h, rgba ? 1 : 0);
      if (pix && c.alph && c.alphs > 0)
         alph_apply(c.alph, c.alphs, *w, *h, pix);
   }
   return pix;
}

static int rwebp_frame_opaque(const uint32_t *pix, unsigned n)
{
   unsigned i;
   uint32_t acc = 0xFF000000u;
   for (i = 0; i < n; i++)
      acc &= pix[i];
   return (acc >> 24) == 0xFF;
}

/* Decode a single ANMF frame payload (the bytes after the 16-byte ANMF
 * header) into RGBA. Mirrors rwebp_do's lossy/lossless + ALPH handling
 * but operates on the frame's local chunk list. */
static uint32_t *rwebp_anim_frame_pixels(const uint8_t *d, size_t sz,
      unsigned *ow, unsigned *oh, int *out_opaque, int swap_rb)
{
   const uint8_t *fv = NULL, *fl = NULL, *fa = NULL;
   size_t fvs = 0, fls = 0, fas = 0;
   size_t sp;
   uint32_t *pix = NULL;
   unsigned w = 0, h = 0;

   for (sp = 0; sp + 8 <= sz; )
   {
      uint32_t st = rw32(d+sp), ss = rw32(d+sp+4);
      if (sp + 8 + ss > sz) break;
      if      (st == RW_CC('V','P','8',' ') && !fv) { fv = d+sp+8; fvs = ss; }
      else if (st == RW_CC('V','P','8','L') && !fl) { fl = d+sp+8; fls = ss; }
      else if (st == RW_CC('A','L','P','H') && !fa) { fa = d+sp+8; fas = ss; }
      sp += 8 + ((ss+1) & ~(size_t)1);
   }

   if (out_opaque)
      *out_opaque = 0;
   if (fl && fls > 0)
      pix = vl_decode_full(fl, fls, &w, &h, swap_rb); /* canvas order */
   else if (fv && fvs > 0)
   {
      /* A VP8 sub-image without an ALPH chunk decodes with every alpha
       * byte set to 0xFF; blending a fully opaque source over the
       * canvas is defined (and implemented) as a plain copy, so the
       * caller can skip per-pixel blending for such frames. */
      if (out_opaque && !(fa && fas > 0))
         *out_opaque = 1;
      pix = rvp8_decode(fv, fvs, &w, &h, swap_rb); /* canvas order */
      if (pix && fa && fas > 0)
         alph_apply(fa, fas, w, h, pix);
   }
   if (!pix) return NULL;
   /* Frames of both kinds decode straight into the canvas's current
    * channel order (the swap_rb parameter): lossy via the rvp8_decode
    * store, lossless via the transform-fused swap in vl_decode_full.
    * The ALPH merge and the opacity scan below touch only byte 3, so
    * they are order-agnostic, as is everything downstream (the blend
    * loops channels 0/8/16 symmetrically, disposal clears to zero). All
    * that remains is the AND-mask accumulation over the alpha bytes:
    * encoders routinely emit an ALPH chunk (or a VP8L alpha channel)
    * whose bytes are all 0xFF, and detecting that lets the compositor
    * use a plain row copy instead of per-pixel blending over the
    * whole frame. */
   if (out_opaque && !*out_opaque)
      *out_opaque = rwebp_frame_opaque(pix, w * h);
   *ow = w; *oh = h;
   return pix;
}

/* Only opaque key-frame VP8 can write a lend without reading it back.
 * Lossless back-references and alpha composition keep cached decoder memory. */
static bool rwebp_anim_opaque_vp8(const uint8_t *d, size_t size,
      const uint8_t **payload, size_t *bytes)
{
   const uint8_t *vp8 = NULL;
   size_t at = 0, len = 0;
   while (size - at >= 8)
   {
      uint32_t tag = rw32(d + at), n = rw32(d + at + 4);
      size_t step;
      if ((size_t)n > size - at - 8) return false;
      step = 8 + (size_t)n;
      if (n & 1)
      {
         if (step == size - at) return false;
         step++;
      }
      if (tag == RW_CC('A','L','P','H') || tag == RW_CC('V','P','8','L'))
         return false;
      if (tag == RW_CC('V','P','8',' '))
      {
         if (vp8) return false;
         vp8 = d + at + 8; len = n;
      }
      at += step;
   }
   if (at != size || !vp8 || len < 10 || (vp8[0] & 1)
         || vp8[3] != 0x9d || vp8[4] != 0x01 || vp8[5] != 0x2a)
      return false;
   if (payload) *payload = vp8;
   if (bytes) *bytes = len;
   return true;
}

/* ===== Animation (ANMF) decoder =====
 * Decodes an animated WebP into a sequence of fully-composited RGBA
 * canvas frames plus per-frame durations, following the canvas/blend/
 * dispose model from the WebP container spec (mirrors libwebp's
 * anim_decode.c). Each returned frame is a complete canvas ready to be
 * uploaded as a texture; the caller advances frames on its own clock.
 *
 * This lives alongside the still-image path and does not affect it. */

typedef struct
{
   uint32_t *pixels;   /* canvas_w * canvas_h, memory order R,G,B,A */
   int       duration; /* milliseconds; 0 is treated as a single tick */
} rwebp_frame;

struct rwebp_anim
{
   rwebp_frame *frames;
   int          num_frames;
   int          canvas_w, canvas_h;
   int          loop_count;   /* 0 = infinite */
};

/* Non-premultiplied "src over dst", per libwebp BlendPixelNonPremult.
 * All pixels are R,G,B,A in memory (little-endian word A,B,G,R). */
static uint32_t rwebp_blend_px(uint32_t src, uint32_t dst)
{
   int src_a = (int)((src >> 24) & 0xFF);
   int dst_a, dst_fa, blend_a, i;
   uint32_t scale, out;
   /* libwebp BlendPixelRowNonPremult leaves fully-opaque source pixels
    * untouched; running the blend on them would round each channel down
    * by one. */
   if (src_a == 0xFF) return src;
   if (src_a == 0)    return dst;
   dst_a  = (int)((dst >> 24) & 0xFF);
   dst_fa = (dst_a * (256 - src_a)) >> 8;
   blend_a = src_a + dst_fa;
   if (blend_a == 0) return 0;
   scale = (1UL << 24) / (uint32_t)blend_a;
   out = (uint32_t)blend_a << 24;
   for (i = 0; i < 3; i++)
   {
      int sc = (int)((src >> (i*8)) & 0xFF);
      int dc = (int)((dst >> (i*8)) & 0xFF);
      uint32_t bu = (uint32_t)(sc * src_a + dc * dst_fa);
      uint32_t v  = (bu * scale) >> 24;
      out |= (v & 0xFF) << (i*8);
   }
   return out;
}

static int rwebp_full_frame(int w, int h, int cw, int ch)
{
   return (w == cw && h == ch);
}

void rwebp_anim_free(rwebp_anim_t *a)
{
   int i;
   if (!a) return;
   if (a->frames)
   {
      for (i = 0; i < a->num_frames; i++)
         free(a->frames[i].pixels);
      free(a->frames);
   }
   free(a);
}

int rwebp_anim_num_frames(const rwebp_anim_t *a)
{ return a ? a->num_frames : 0; }

void rwebp_anim_get_info(const rwebp_anim_t *a,
      unsigned *width, unsigned *height, int *loop_count)
{
   if (!a) return;
   if (width)      *width      = (unsigned)a->canvas_w;
   if (height)     *height     = (unsigned)a->canvas_h;
   if (loop_count) *loop_count = a->loop_count;
}

const uint32_t *rwebp_anim_get_frame(const rwebp_anim_t *a, int index,
      int *duration_ms)
{
   if (!a || index < 0 || index >= a->num_frames) return NULL;
   if (duration_ms) *duration_ms = a->frames[index].duration;
   return a->frames[index].pixels;
}

/* ---- Streaming iterator ----
 * Bounded frame scratch and a borrowed file buffer. Frames use a private
 * compositing canvas or caller-lent independent output. The eager decoder
 * below collects emitted canvases into a frame array. */

enum rwebp_frame_facts
{
   RWEBP_FRAME_HEADER = 1,
   RWEBP_FRAME_FULL = 2,
   RWEBP_FRAME_SOURCE = 4,
   RWEBP_FRAME_BACKGROUND = 8,
   RWEBP_FRAME_VP8 = 16,
   RWEBP_FRAME_OPAQUE = 32,
   RWEBP_FRAME_PROBED = 64
};
struct rwebp_anmf_ent
{
   size_t off, probe;
   uint32_t sz;
   unsigned facts;
};
struct rwebp_anim_stream
{
   const uint8_t *buf;    /* borrowed; must outlive the stream */
   size_t         len;
   /* Progressive scan state.  The container is indexed chunk header by
    * chunk header from scan_pos, never reading at or past 'avail' (the
    * caller's readable bound: exact, and lowered by a windowing feeder
    * when it takes pages back). Partial frames keep private decode state
    * until next() can publish a complete canvas.  A stream opened over a
    * complete buffer has avail == len and scans everything at open. */
   size_t    avail;
   size_t    scan_pos;    /* next chunk header to index */
   size_t    media_floor; /* offset of the first ANMF chunk header */
   int       scan_done;   /* nothing left to index */
   int       have_vp8x;
   int       vp8x_flags;
   unsigned  orientation;
   int       orientation_seen;
   struct rwebp_anmf_ent *anmf; /* ANMF payload offsets */
   int       num_anmf;
   int       cap_anmf;
   int       probe_next;  /* first frame with unfinished header probing */
   int       cursor;      /* next ANMF index to try */
   int       emitted;     /* frames emitted since open/rewind */
   int       canvas_w, canvas_h;
   int       loop_count;
   uint32_t *canvas;
   uint32_t *out;          /* caller-owned independent frame */
   rvp8_dec *direct;       /* reused key-frame decode scratch */
   unsigned out_stride;
   rwebp_t *pending;
   rw_ctr local;
   uint8_t frame_header[16];
   size_t pending_hi;
   int pending_argb;
   bool waiting, direct_pending;
   /* Disposal is applied lazily: the returned canvas must stay intact
    * until the next call, and the post-disposal state differs from it
    * only inside the previous frame's rectangle, so instead of keeping
    * a second full canvas ('disposed') and copying the whole canvas
    * back and forth around every frame, remember the rectangle and
    * clear just that region when the next frame is prepared. */
   int       prev_fx, prev_fy, prev_fw, prev_fh;
   int       prev_disp_bg, prev_full, prev_key;
   /* Channel order of the canvas (and of emitted frames): 0 = memory
    * R,G,B,A (the default), 1 = ARGB words.  A property of the whole
    * canvas, since frames blend onto it; switched at frame boundaries
    * by rwebp_anim_stream_set_argb. */
   int       emit_argb;
   int       canvas_lost; /* a lent/transferred frame is no longer a baseline */
   int       lent_frame; /* the last emitted frame belongs to the caller */
   /* The file's ICCP profile (where it lies) and its transform to
    * sRGB, made once and used on every frame before it is blended */
   const uint8_t *iccp;
   size_t    iccps;
   image_cms_t *cms;
};

void rwebp_anim_stream_close(rwebp_anim_stream_t *s)
{
   if (!s) return;
   rwebp_free(s->pending);
   free(s->anmf);
   free(s->canvas);
   if (s->direct)
   {
      rvp8_abort(s->direct);
      free(s->direct);
   }
   image_cms_free(s->cms);
   free(s);
}

/* Cache facts before the feeder can retire a frame's pages. Only chunk
 * headers and the VP8 key-frame header are read; compressed payloads are
 * skipped arithmetically. A blocked probe resumes at that chunk, not at
 * earlier headers whose pages may already have been decommitted. */
static void rwebp_anim_probe(rwebp_anim_stream_t *s, struct rwebp_anmf_ent *e)
{
   size_t end = e->off + e->sz;
   if (e->facts & RWEBP_FRAME_PROBED) return;
   if (!(e->facts & RWEBP_FRAME_HEADER))
   {
      const uint8_t *d;
      unsigned w, h;
      if (e->off > s->avail || s->avail - e->off < 16) return;
      d = s->buf + e->off;
      w = 1 + d[6] + ((unsigned)d[7] << 8) + ((unsigned)d[8] << 16);
      h = 1 + d[9] + ((unsigned)d[10] << 8) + ((unsigned)d[11] << 16);
      e->facts = RWEBP_FRAME_HEADER;
      if (!d[0] && !d[1] && !d[2] && !d[3] && !d[4] && !d[5]
            && w == (unsigned)s->canvas_w && h == (unsigned)s->canvas_h)
         e->facts |= RWEBP_FRAME_FULL;
      if (d[15] & 2) e->facts |= RWEBP_FRAME_SOURCE;
      if (d[15] & 1) e->facts |= RWEBP_FRAME_BACKGROUND;
      e->probe = e->off + 16;
      if (!(e->facts & RWEBP_FRAME_FULL)) goto done;
   }
   while (e->probe < end)
   {
      const uint8_t *d;
      uint32_t tag, n;
      size_t step;
      if (end - e->probe < 8) goto done;
      if (e->probe > s->avail || s->avail - e->probe < 8) return;
      d = s->buf + e->probe;
      tag = rw32(d); n = rw32(d + 4);
      if ((size_t)n > end - e->probe - 8) goto done;
      step = 8 + (size_t)n;
      if (n & 1)
      {
         if (step == end - e->probe) goto done;
         step++;
      }
      if (tag == RW_CC('A','L','P','H') || tag == RW_CC('V','P','8','L'))
         goto done;
      if (tag == RW_CC('V','P','8',' '))
      {
         const uint8_t *vp8;
         unsigned w, h;
         if ((e->facts & RWEBP_FRAME_VP8) || n < 10) goto done;
         if (s->avail - e->probe < 18) return;
         vp8 = d + 8;
         w = (vp8[6] | ((unsigned)vp8[7] << 8)) & 0x3fff;
         h = (vp8[8] | ((unsigned)vp8[9] << 8)) & 0x3fff;
         if ((vp8[0] & 1) || vp8[3] != 0x9d || vp8[4] != 1 || vp8[5] != 0x2a
               || w != (unsigned)s->canvas_w || h != (unsigned)s->canvas_h)
            goto done;
         e->facts |= RWEBP_FRAME_VP8;
      }
      e->probe += step;
   }
   if (e->facts & RWEBP_FRAME_VP8) e->facts |= RWEBP_FRAME_OPAQUE;
done:
   e->facts |= RWEBP_FRAME_PROBED;
}

static void rwebp_anim_probe_pending(rwebp_anim_stream_t *s)
{
   while (s->probe_next < s->num_anmf)
   {
      struct rwebp_anmf_ent *e = &s->anmf[s->probe_next];
      rwebp_anim_probe(s, e);
      if (!(e->facts & RWEBP_FRAME_PROBED)) break;
      s->probe_next++;
   }
}

static bool rwebp_anim_independent(const struct rwebp_anmf_ent *e)
{
   return (e->facts & RWEBP_FRAME_FULL)
      && (e->facts & (RWEBP_FRAME_SOURCE | RWEBP_FRAME_OPAQUE));
}

/* A discarded frame must not be the baseline for its successor. Full
 * background disposal supplies zero; otherwise require a known replacement
 * or a known end of pass (rewind starts from zero). Unknown means keep it. */
static bool rwebp_anim_discard_after(const rwebp_anim_stream_t *s, int frame)
{
   unsigned facts = s->anmf[frame].facts;
   if ((facts & (RWEBP_FRAME_FULL | RWEBP_FRAME_BACKGROUND))
         == (RWEBP_FRAME_FULL | RWEBP_FRAME_BACKGROUND))
      return true;
   if (frame + 1 < s->num_anmf)
      return rwebp_anim_independent(&s->anmf[frame + 1]);
   return s->scan_done != 0;
}

static bool rwebp_anim_can_lend(const rwebp_anim_stream_t *s)
{
   int frame = s->cursor;
   if (s->pending || s->orientation != 1 || !s->num_anmf) return false;
   if (frame >= s->num_anmf)
   {
      if (!s->scan_done) return false;
      frame = 0; /* an output may be armed before rewinding a completed pass */
   }
   return (s->anmf[frame].facts & RWEBP_FRAME_OPAQUE)
      && rwebp_anim_discard_after(s, frame);
}

/* Index chunks from scan_pos as far as the wall allows.  Only the
 * chunk headers and small image/frame headers are read,
 * so a frame is indexed as soon as its header is resident; its payload
 * is checked against the wall when it is decoded.  Stops at the wall
 * (resumed by the next set_avail/next), at the end of the file, or at
 * the first chunk whose declared size runs past the file. */
static bool rwebp_anim_scan(rwebp_anim_stream_t *s,
      rwebp_anim_ensure_t ensure, void *user)
{
   const uint8_t *buf = s->buf;
   size_t p           = s->scan_pos;

   while (!s->scan_done)
   {
      uint32_t tag, sz;
      size_t   body;

      if (p > s->len || s->len - p < 8)
      {
         s->scan_done = 1;
         break;
      }
      if (p + 8 > s->avail)
      {
         if (!ensure) break;
         if (!ensure(user, p, p + 8)) return false;
      }

      tag  = rw32(buf + p);
      sz   = rw32(buf + p + 4);
      body = p + 8;
      if ((size_t)sz > s->len - body)
      {
         /* chunk runs past the file: truncated - nothing after it is
          * addressable, and the chunk itself can never be decoded */
         s->scan_done = 1;
         break;
      }

      if (tag == RW_CC('V','P','8','X'))
      {
         if (sz < 10)
         {
            s->scan_done = 1;            /* malformed */
            break;
         }
         if (body + 10 > s->avail)
         {
            if (!ensure) break;
            if (!ensure(user, body, body + 10)) return false;
         }
         if (!s->have_vp8x)
         {
            const uint8_t *d = buf + body;
            s->have_vp8x  = 1;
            s->vp8x_flags = (int)d[0];
            s->canvas_w   = (int)(((uint32_t)d[4] | ((uint32_t)d[5]<<8)
                  | ((uint32_t)d[6]<<16)) + 1);
            s->canvas_h   = (int)(((uint32_t)d[7] | ((uint32_t)d[8]<<8)
                  | ((uint32_t)d[9]<<16)) + 1);
         }
      }
      else if (tag == RW_CC('I','C','C','P') && !s->iccp)
      {
         /* Before ANIM and every frame, so here by the first of them */
         if (body + sz > s->avail)
         {
            if (!ensure) break;
            if (!ensure(user, body, body + sz)) return false;
         }
         s->iccp  = buf + body;
         s->iccps = sz;
      }
      else if (tag == RW_CC('E','X','I','F') && !s->orientation_seen)
      {
         unsigned orientation;
         if (body + sz > s->avail)
         {
            if (!ensure) break;
            if (!ensure(user, body, body + sz)) return false;
         }
         orientation = image_orientation_tiff(buf + body, sz);
         if (orientation && !s->emitted)
         {
            s->orientation = orientation;
            s->orientation_seen = 1;
         }
      }
      else if (tag == RW_CC('A','N','I','M') && sz >= 6)
      {
         const uint8_t *d = buf + body;
         if (body + 6 > s->avail)
         {
            if (!ensure) break;
            if (!ensure(user, body, body + 6)) return false;
         }
         s->loop_count = (int)((uint32_t)d[4] | ((uint32_t)d[5]<<8));
      }
      else if (tag == RW_CC('A','N','M','F') && sz >= 16)
      {
         if (s->num_anmf >= s->cap_anmf)
         {
            struct rwebp_anmf_ent *na;
            int ncap = s->cap_anmf ? s->cap_anmf * 2 : 16;
            na = (struct rwebp_anmf_ent*)realloc(s->anmf,
                  (size_t)ncap * sizeof(*s->anmf));
            if (!na)
               break;                    /* retry on a later call */
            s->anmf     = na;
            s->cap_anmf = ncap;
         }
         if (s->num_anmf == 0)
            s->media_floor = p;
         memset(&s->anmf[s->num_anmf], 0, sizeof(*s->anmf));
         s->anmf[s->num_anmf].off = body;
         s->anmf[s->num_anmf].sz  = sz;
         s->num_anmf++;
      }
      /* Per RIFF every chunk body is padded to an even length; the
       * padding is skipped arithmetically, never read. */
      p           = body + (size_t)sz + (size_t)(sz & 1);
      s->scan_pos = p;
      /* A sparse open never exposes skipped frame bodies to the
       * codec probes. Follow a promised EXIF chunk for orientation. */
      if (ensure && s->num_anmf >= 2 &&
            (!(s->vp8x_flags & 8) || s->orientation_seen))
         break;
   }
   rwebp_anim_probe_pending(s);
   return true;
}

static rwebp_anim_stream_t *rwebp_anim_open_internal(const uint8_t *buf,
      size_t len, size_t avail, int *need_more,
      rwebp_anim_ensure_t ensure, void *user)
{
   rwebp_anim_stream_t *s;

   if (need_more)
      *need_more = 0;
   if (avail > len)
      avail = len;
   if (len < 12)
      return NULL;
   if (avail < 12)
   {
      if (need_more)
         *need_more = 1;
      return NULL;
   }
   if (rw32(buf) != RW_CC('R','I','F','F')
       || rw32(buf+8) != RW_CC('W','E','B','P'))
      return NULL;

   s = (rwebp_anim_stream_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->buf      = buf;
   s->len      = len;
   s->avail    = avail;
   s->orientation = 1;
   s->scan_pos = 12;
   if (!rwebp_anim_scan(s, ensure, user)) goto ofail;

   if (s->scan_pos == 12 && !s->scan_done)
   {
      /* not even the first chunk is resident */
      if (need_more)
         *need_more = 1;
      goto ofail;
   }
   /* VP8X, when present, is the first chunk; a file that opens with
    * anything else is a simple (still) WebP.  An extended file without
    * the animation flag is a still too: ANMF chunks may only appear
    * when the flag is set, so neither verdict needs the rest of the
    * file. */
   if (!s->have_vp8x || !(s->vp8x_flags & 0x02))
      goto ofail;
   if (   s->canvas_w <= 0 || s->canvas_h <= 0
       || s->canvas_w > 16384 || s->canvas_h > 16384)
      goto ofail;
   /* Two indexed headers mean the first frame lies wholly below the
    * wall and there is a second one behind it.  With the whole file
    * scanned one frame is accepted as it always was; a partial prefix
    * that has shown only one asks for more, so the verdict on a
    * single-frame file is the same either way. */
   if (s->num_anmf < 2 && !(s->num_anmf == 1 && s->scan_done))
   {
      if (!s->scan_done && s->avail < s->len && need_more)
         *need_more = 1;
      goto ofail;
   }

   /* EXIF may follow the frames. Freeze display geometry before emitting. */
   if ((s->vp8x_flags & 8) && !s->orientation_seen && !s->scan_done)
   {
      if (need_more) *need_more = 1;
      goto ofail;
   }
   s->cms = rw_cms_new(s->iccp, s->iccps);
   /* Allocate a private canvas only when a frame actually needs one. */
   return s;

ofail:
   rwebp_anim_stream_close(s);
   return NULL;
}

rwebp_anim_stream_t *rwebp_anim_stream_open_avail(const uint8_t *buf,
      size_t len, size_t avail, int *need_more)
{
   return rwebp_anim_open_internal(buf, len, avail, need_more, NULL, NULL);
}

rwebp_anim_stream_t *rwebp_anim_stream_open_window(const uint8_t *buf,
      size_t len, size_t prefix, rwebp_anim_ensure_t ensure, void *user)
{
   if (!ensure) return NULL;
   return rwebp_anim_open_internal(buf, len, prefix, NULL, ensure, user);
}

rwebp_anim_stream_t *rwebp_anim_stream_open(const uint8_t *buf, size_t len)
{
   return rwebp_anim_stream_open_avail(buf, len, len, NULL);
}

void rwebp_anim_stream_set_avail(rwebp_anim_stream_t *s, size_t avail)
{
   if (!s)
      return;
   if (avail > s->len)
      avail = s->len;
   s->avail = avail;
   /* Index whatever headers the new bound exposes now, so num_frames
    * and next_span are current before the next decode. */
   rwebp_anim_scan(s, NULL, NULL);
}

size_t rwebp_anim_stream_media_floor(const rwebp_anim_stream_t *s)
{
   return s ? s->media_floor : 0;
}

static const uint8_t *rwebp_vp8_next(const rvp8_dec *d)
{
   const uint8_t *next = d->br.buf;
   int i;
   for (i = 0; i < d->num_parts; i++)
      if (d->tbr[i].buf < next)
         next = d->tbr[i].buf;
   return next;
}

bool rwebp_anim_stream_waiting(const rwebp_anim_stream_t *s)
{
   return s && s->waiting;
}

size_t rwebp_anim_stream_consumed(const rwebp_anim_stream_t *s)
{
   if (!s)
      return 0;
   if (s->direct_pending)
      return (size_t)(rwebp_vp8_next(s->direct) - s->buf);
   if (s->pending)
      return s->anmf[s->cursor].off + 16 + rwebp_still_consumed(s->pending);
   if (s->cursor < s->num_anmf)
      return s->anmf[s->cursor].off - 8;
   return s->scan_done ? s->len : s->scan_pos;
}

void rwebp_anim_stream_next_span(const rwebp_anim_stream_t *s,
      size_t *lo, size_t *hi)
{
   if (lo)
      *lo = 0;
   if (hi)
      *hi = 0;
   if (!s || s->cursor >= s->num_anmf)
      return;
   if (lo)
      *lo = rwebp_anim_stream_consumed(s);
   if (hi)
      *hi = s->anmf[s->cursor].off + (size_t)s->anmf[s->cursor].sz;
}

void rwebp_anim_stream_get_info(const rwebp_anim_stream_t *s,
      unsigned *width, unsigned *height, int *num_frames, int *loop_count)
{
   if (!s) return;
   if (width)      *width      = (unsigned)(s->orientation >= 5 ? s->canvas_h : s->canvas_w);
   if (height)     *height     = (unsigned)(s->orientation >= 5 ? s->canvas_w : s->canvas_h);
   if (num_frames) *num_frames = s->num_anmf;
   if (loop_count) *loop_count = s->loop_count;
}

static void rwebp_anim_swap_rb(uint32_t *pixels, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      uint32_t v = pixels[i];
      pixels[i] = (v & 0xFF00FF00u) | ((v & 255) << 16) | ((v >> 16) & 255);
   }
}

void rwebp_anim_stream_set_argb(rwebp_anim_stream_t *s, int argb)
{
   int want;
   if (!s)
      return;
   want = argb ? 1 : 0;
   if (want == s->emit_argb)
      return;
   /* The order is a property of the persistent canvas - later frames
    * blend onto earlier pixels - so switching converts the canvas in
    * place once, at a frame boundary, and subsequent sub-frames decode
    * directly in the new order.  Before the first emitted frame the
    * canvas is all zeros (identical in either order) and the flag can
    * simply flip; the first frame is a key frame and rebuilds it. */
   if (s->emitted > 0 && s->canvas && !s->lent_frame)
      rwebp_anim_swap_rb(s->canvas, (size_t)s->canvas_w * s->canvas_h);
   s->emit_argb = want;
}

void rwebp_anim_stream_rewind(rwebp_anim_stream_t *s)
{
   if (!s) return;
   rwebp_free(s->pending);
   s->pending = NULL;
   s->direct_pending = false;
   s->waiting = false;
   s->cursor       = 0;
   s->emitted      = 0;
   s->prev_disp_bg = 0;
   s->prev_full    = 0;
   s->prev_key     = 0;
   s->canvas_lost  = 0;
   /* No canvas clearing needed: the first emitted frame is always a
    * key frame, which memsets the canvas before compositing. */
}

static rwebp_t *rwebp_local_decoder(const uint8_t *data, size_t len,
      const rw_ctr *local);

/* Recognize a single terminal image with optional preceding ALPH.
 * Unusual chunk lists stay on the complete-frame path. */
static bool rwebp_anim_start_partial(rwebp_anim_stream_t *s,
      const uint8_t *d, size_t size, size_t have)
{
   rw_ctr *c = &s->local;
   size_t at = 0;
   uint32_t tag, n;
   memset(c, 0, sizeof(*c));
   for (;;)
   {
      if (at > have || have - at < 8) return false;
      tag = rw32(d + at);
      n = rw32(d + at + 4);
      at += 8;
      if (tag == RW_CC('V','P','8',' ') || tag == RW_CC('V','P','8','L'))
         break;
      if (n > have - at) return false;
      if (tag == RW_CC('A','L','P','H'))
      {
         if (c->alph) return false;
         c->alph = d + at;
         c->alphs = n;
      }
      at += (size_t)n + (n & 1);
   }
   if (n > size - at || size - at - n > (n & 1) || have - at >= n)
      return false;
   if (tag == RW_CC('V','P','8','L') && !c->alph && have - at >= 5)
   {
      c->vp8l = d + at;
      c->vp8ls = n;
   }
   else if (tag == RW_CC('V','P','8',' ') && have - at >= 10
         && !(d[at] & 1))
   {
      c->vp8 = d + at;
      c->vp8s = n;
   }
   else return false;
   if (s->out)
   {
      /* Decode only into private YUV planes until the final call.
       * The caller may change or withdraw its output during a wait. */
      if (!c->vp8 || c->alph) return false;
      if (!s->direct && !(s->direct = (rvp8_dec*)calloc(1, sizeof(*s->direct))))
         return false;
      if (rvp8_begin_prefix(c->vp8, c->vp8s, have - at, s->direct, 0) != 0)
         return false;
      s->direct_pending = true;
   }
   else
   {
      s->pending = rwebp_local_decoder(d, size, c);
      if (!s->pending) return false;
   }
   s->pending_argb = s->emit_argb;
   s->pending_hi = 0;
   memcpy(s->frame_header, d - 16, 16);
   return true;
}

const uint32_t *rwebp_anim_stream_next(rwebp_anim_stream_t *s,
      int *duration_ms)
{
   int cw, ch;
   if (!s) return NULL;
   s->waiting = false;
   cw = s->canvas_w; ch = s->canvas_h;

   for (;;)
   {
      const uint8_t *d;
      size_t   off;
      uint32_t sz;
      int fx, fy, fw, fh, dur, disp_bg, no_blend;
      unsigned sub_w = 0, sub_h = 0;
      uint32_t *sub;
      int is_key, x, y;
      int sub_opaque = 0;
      int swapped;

      if (s->cursor >= s->num_anmf)
      {
         /* Every indexed frame is out: index more if the wall has
          * moved, else this is the end of the pass (or the wall). */
         if (s->scan_done)
            return NULL;
         rwebp_anim_scan(s, NULL, NULL);
         if (s->cursor >= s->num_anmf)
         {
            s->waiting = !s->scan_done && s->avail < s->len;
            return NULL;
         }
      }
      off = s->anmf[s->cursor].off;
      sz  = s->anmf[s->cursor].sz;
      if (s->avail < off + 16)
      {
         s->waiting = true;
         return NULL;
      }
      d = (s->pending || s->direct_pending) ? s->frame_header : s->buf + off;
      fx       = (int)(((uint32_t)d[0] | ((uint32_t)d[1]<<8) | ((uint32_t)d[2]<<16)) * 2);
      fy       = (int)(((uint32_t)d[3] | ((uint32_t)d[4]<<8) | ((uint32_t)d[5]<<16)) * 2);
      fw       = (int)(((uint32_t)d[6] | ((uint32_t)d[7]<<8) | ((uint32_t)d[8]<<16)) + 1);
      fh       = (int)(((uint32_t)d[9] | ((uint32_t)d[10]<<8) | ((uint32_t)d[11]<<16)) + 1);
      dur      = (int)((uint32_t)d[12] | ((uint32_t)d[13]<<8) | ((uint32_t)d[14]<<16));
      disp_bg  = (d[15] & 1) ? 1 : 0;
      no_blend = (d[15] & 2) ? 1 : 0;

      if (fx < 0 || fy < 0 || fw <= 0 || fh <= 0
            || fx + fw > cw || fy + fh > ch)
      {
         s->cursor++;
         continue;
      }

      if (s->out && !rwebp_anim_can_lend(s)) s->out = NULL;
      if (!s->pending && !s->direct_pending && s->avail < off + sz)
      {
         if (!(s->anmf[s->cursor].facts & RWEBP_FRAME_PROBED)
               || !rwebp_anim_start_partial(s, d + 16, sz - 16, s->avail - off - 16))
         {
            s->waiting = true;
            return NULL;
         }
      }
      if (s->pending || s->direct_pending)
      {
         size_t have = s->avail < off + sz ? s->avail - off - 16 : sz - 16;
         /* A shrinking window must restore the previous high bound
          * before any reader resumes. Wait for an odd chunk's pad too. */
         if (have <= s->pending_hi || have + 1 == sz - 16)
         {
            s->waiting = true;
            return NULL;
         }
         s->pending_hi = have;
      }
      if (s->pending)
      {
         void *pixels = NULL;
         int rc;
         rwebp_set_avail(s->pending, s->pending_hi);
         do
            rc = rwebp_process_image(s->pending, &pixels, sz - 16,
                  &sub_w, &sub_h, !s->pending_argb);
         while (rc == IMAGE_PROCESS_NEXT);
         if (rc == IMAGE_PROCESS_WAIT)
         {
            s->waiting = true;
            return NULL;
         }
         rwebp_free(s->pending);
         s->pending = NULL;
         s->cursor++;
         if (rc != IMAGE_PROCESS_END || !pixels) continue;
         sub = (uint32_t*)pixels;
         sub_opaque = (s->local.vp8 && !s->local.alph)
               || rwebp_frame_opaque(sub, sub_w * sub_h);
         if (s->pending_argb != s->emit_argb)
            rwebp_anim_swap_rb(sub, (size_t)sub_w * sub_h);
         goto composite;
      }
      if (s->out || s->direct_pending)
      {
         if (s->direct_pending)
         {
            rvp8_extend(s->direct, s->buf + s->avail);
            if (rvp8_rows(s->direct, s->direct->mbh) == RVP8_WAIT)
            {
               s->waiting = true;
               return NULL;
            }
            s->direct_pending = false;
            s->cursor++;
         }
         else
         {
            const uint8_t *vp8;
            size_t bytes;
            s->cursor++;
            if (!rwebp_anim_opaque_vp8(d + 16, sz - 16, &vp8, &bytes))
               continue;
            if (!s->direct && !(s->direct = (rvp8_dec*)calloc(1, sizeof(*s->direct))))
               return NULL;
            if (rvp8_begin(vp8, bytes, s->direct) != 0
                  || s->direct->w != fw || s->direct->h != fh)
               continue;
            rvp8_rows(s->direct, s->direct->mbh);
         }
         rvp8_filter_rows(s->direct, 0, s->direct->mbh);
         s->direct->swap_rb = s->emit_argb ? 0 : 1;
         if (!s->out)
         {
            sub = rvp8_output(s->direct);
            if (!sub) return NULL;
            rvp8_upsample_rows(s->direct, sub, 0, fh);
            sub_w = (unsigned)fw;
            sub_h = (unsigned)fh;
            sub_opaque = 1;
            goto composite;
         }
         if (!s->cms)
         {
            if (rvp8_upsample_rows_stride(s->direct, s->out, s->out_stride,
                     0, fh) != fh)
               return NULL;
         }
         else
         {
            /* A few rows at a time, each to sRGB while still warm */
            int y0 = 0, y1;
            while (y0 < fh)
            {
               if ((y1 = rvp8_upsample_rows_stride(s->direct, s->out,
                        s->out_stride, y0, 16)) <= y0)
                  return NULL;
               for (; y0 < y1; y0++)
                  image_cms_row(s->cms, s->out + (size_t)y0 * s->out_stride,
                        (size_t)fw, s->emit_argb ? false : true);
            }
         }
         is_key = 1;
         s->lent_frame = 1;
         s->canvas_lost = 1;
         goto frame_done;
      }
      s->cursor++;
      sub = rwebp_anim_frame_pixels(d + 16, sz - 16, &sub_w, &sub_h,
            &sub_opaque, s->emit_argb ? 0 : 1);
      if (!sub)
         continue;
composite:
      /* To sRGB before it is blended onto the canvas */
      if (s->cms)
         image_cms_row(s->cms, sub, (size_t)sub_w * sub_h,
               s->emit_argb ? false : true);
      if ((int)sub_w != fw || (int)sub_h != fh)
      { free(sub); continue; }
      if (s->emitted == 0)
         is_key = 1;
      else if (no_blend && rwebp_full_frame(fw, fh, cw, ch))
         is_key = 1;
      else
         is_key = s->prev_disp_bg && (s->prev_full || s->prev_key);

      /* A frame that covers the canvas and is copied rather than
       * blended (no_blend, or a source with every alpha byte 0xFF)
       * replaces every canvas pixel, and its decoded buffer is exactly
       * canvas-sized: it becomes the canvas, and the old one is freed
       * in its place, instead of being copied over - and nothing the
       * copy would overwrite (the key-frame clear, the previous frame's
       * disposal) needs doing first. */
      swapped = (no_blend || sub_opaque) && rwebp_full_frame(fw, fh, cw, ch);
      if (swapped)
      {
         uint32_t *old = s->canvas;
         if (s->orientation != 1)
         {
            struct image_orientation_pixels orient;
            unsigned width = (unsigned)fw, height = (unsigned)fh;
            int status;
            memset(&orient, 0, sizeof(orient));
            do { status = image_orientation_pixels_step(&orient, sub, &width, &height, s->orientation); } while (!status);
            if (status < 0) { free(orient.seen); free(sub); return NULL; }
         }
         s->canvas     = sub;
         sub           = old;
      }
      else
      {
         /* A bad replacement may have been skipped after a frame was lent.
          * Do not composite from absent or stale pixels in that case. */
         if (s->canvas_lost && !is_key) { free(sub); return NULL; }
         if (!s->canvas)
            s->canvas = (uint32_t*)calloc((size_t)cw * ch, sizeof(uint32_t));
         if (!s->canvas) { free(sub); return NULL; }
      }
      if (!swapped && is_key)
         memset(s->canvas, 0, (size_t)cw * ch * sizeof(uint32_t));
      else if (!swapped && s->prev_disp_bg)
      {
         /* Lazily apply the previous frame's dispose-to-background:
          * clear its rectangle (the only region where the disposal
          * state differs from the displayed canvas). */
         for (y = 0; y < s->prev_fh; y++)
            if (s->orientation == 1)
               memset(s->canvas + (size_t)(s->prev_fy + y) * cw + s->prev_fx,
                     0, (size_t)s->prev_fw * sizeof(uint32_t));
            else
               for (x = 0; x < s->prev_fw; x++)
                  s->canvas[image_orientation_index((size_t)(s->prev_fy + y) * cw + s->prev_fx + x,
                        (unsigned)cw, (unsigned)ch, s->orientation)] = 0;
      }

      if (!swapped)
      {
         for (y = 0; y < fh; y++)
         {
            uint32_t *crow = s->canvas + (size_t)(fy + y) * cw + fx;
            const uint32_t *srow = sub + (size_t)y * fw;
            /* A fully opaque source blends to a plain copy (the per-pixel
             * fast path in rwebp_blend_px), so frames known opaque at
             * parse time skip the per-pixel loop entirely. */
            if (s->orientation != 1)
               for (x = 0; x < fw; x++)
               {
                  size_t dst = image_orientation_index((size_t)(fy + y) * cw + fx + x,
                        (unsigned)cw, (unsigned)ch, s->orientation);
                  s->canvas[dst] = no_blend || sub_opaque ? srow[x] : rwebp_blend_px(srow[x], s->canvas[dst]);
               }
            else if (no_blend || sub_opaque)
               memcpy(crow, srow, (size_t)fw * sizeof(uint32_t));
            else
               for (x = 0; x < fw; x++)
                  crow[x] = rwebp_blend_px(srow[x], crow[x]);
         }
      }
      free(sub);
      s->lent_frame = 0;
      s->canvas_lost = 0;

frame_done:
      s->prev_fx      = fx;
      s->prev_fy      = fy;
      s->prev_fw      = fw;
      s->prev_fh      = fh;
      s->prev_disp_bg = disp_bg;
      s->prev_full    = rwebp_full_frame(fw, fh, cw, ch);
      s->prev_key     = is_key;
      s->emitted++;

      if (duration_ms) *duration_ms = dur;
      return s->out ? s->out : s->canvas;
   }
}

bool rwebp_anim_stream_set_output_stride(rwebp_anim_stream_t *s,
      uint32_t *out, unsigned stride)
{
   if (s && out && s->orientation != 1) { s->out = NULL; return false; }
   if (!s || (out && stride && stride < (unsigned)s->canvas_w))
      return false;
   if (out && !rwebp_anim_can_lend(s))
   {
      s->out = NULL;
      return false;
   }
   s->out = out;
   s->out_stride = stride ? stride : (unsigned)s->canvas_w;
   return true;
}

void *rwebp_anim_stream_take_pixels(rwebp_anim_stream_t *s)
{
   void *pixels;
   bool discard;
   if (!s || !s->emitted || !s->canvas || s->lent_frame) return NULL;
   discard = s->prev_disp_bg && (s->prev_full || s->prev_key);
   if (s->cursor < s->num_anmf)
      discard = discard || rwebp_anim_independent(&s->anmf[s->cursor]);
   else
      discard = discard || s->scan_done;
   if (!discard) return NULL;
   pixels = s->canvas;
   s->canvas = NULL;
   s->canvas_lost = 1;
   return pixels;
}

/* ---- Eager decode: collect every frame from a stream. ---- */
rwebp_anim_t *rwebp_anim_decode(const uint8_t *buf, size_t len)
{
   rwebp_anim_t *a;
   rwebp_anim_stream_t *s;
   const uint32_t *px;
   int dur, cap = 0;
   size_t canvas_px;

   s = rwebp_anim_stream_open(buf, len);
   if (!s) return NULL;

   a = (rwebp_anim_t*)calloc(1, sizeof(*a));
   if (!a) { rwebp_anim_stream_close(s); return NULL; }
   a->canvas_w   = s->orientation >= 5 ? s->canvas_h : s->canvas_w;
   a->canvas_h   = s->orientation >= 5 ? s->canvas_w : s->canvas_h;
   a->loop_count = s->loop_count;
   canvas_px     = (size_t)s->canvas_w * s->canvas_h;

   while ((px = rwebp_anim_stream_next(s, &dur)) != NULL)
   {
      if (a->num_frames >= cap)
      {
         int ncap = cap ? cap * 2 : 8;
         rwebp_frame *nf = (rwebp_frame*)realloc(a->frames,
               (size_t)ncap * sizeof(rwebp_frame));
         if (!nf) goto afail;
         a->frames = nf; cap = ncap;
      }
      /* The eager result owns each canvas until anim_free. Transfer
       * the stream allocation when disposal or the next frame makes
       * it independent; otherwise preserve the compositing baseline. */
      a->frames[a->num_frames].pixels =
            (uint32_t*)rwebp_anim_stream_take_pixels(s);
      if (!a->frames[a->num_frames].pixels)
      {
         a->frames[a->num_frames].pixels =
               (uint32_t*)malloc(canvas_px * sizeof(uint32_t));
         if (!a->frames[a->num_frames].pixels) goto afail;
         memcpy(a->frames[a->num_frames].pixels, px,
               canvas_px * sizeof(uint32_t));
      }
      a->frames[a->num_frames].duration = dur;
      a->num_frames++;
   }

   rwebp_anim_stream_close(s);
   if (a->num_frames == 0) { rwebp_anim_free(a); return NULL; }
   return a;

afail:
   rwebp_anim_stream_close(s);
   rwebp_anim_free(a);
   return NULL;
}

/* ===== Public API ===== */

/* Incremental decode phases for rwebp_process_image. Mirrors the
 * rpng/rjpeg contract: each call does a bounded slice of work and
 * returns IMAGE_PROCESS_NEXT, so the caller's time-budgeted loop can
 * yield between slices instead of blocking on one monolithic decode.
 * The sliced path covers lossy (VP8) images without an alpha chunk -
 * the common large-photo case; lossless and alpha-bearing images fall
 * back to a single-shot decode on the first call. */
#define RWEBP_PHASE_IDLE       0
#define RWEBP_PHASE_ROWS       1
#define RWEBP_PHASE_FILTER     2
#define RWEBP_PHASE_UPSAMPLE   3
#define RWEBP_PHASE_L_PIXELS   4
#define RWEBP_PHASE_L_XFORM    5
#define RWEBP_PHASE_FUSED      6   /* rwebp_set_rows: rvp8_rows_fused */
#define RWEBP_PHASE_L_STREAM   7   /* rwebp_set_rows: lossless, by rows */

/* The MB rows a still's planes hold under rwebp_set_rows: four are live
 * at most, the rest let the window move up several rows at a time */
#define RWEBP_WINDOW_MB_ROWS   8

/* MB rows decoded per call (~0.5-3 ms depending on content and host),
 * loop-filter MB rows per call, upsampled luma rows per call, VP8L
 * pixels and inverse-transform rows per call. Each is sized to keep
 * individual calls well under a vsync so the caller's budget check
 * stays responsive. */
#define RWEBP_ROWS_PER_CALL     4
#define RWEBP_LF_ROWS_PER_CALL  8
#define RWEBP_UPS_ROWS_PER_CALL 128
#define RWEBP_L_PX_PER_CALL     (64 * 1024)
#define RWEBP_L_XF_ROWS_PER_CALL 256

struct rwebp
{
   uint8_t *buff_data;
   size_t buff_len;
   size_t avail, retry_at, payload_end;
   const rw_ctr *local; /* borrowed ANMF chunk descriptors */
   bool size_sent;
   uint32_t *output_image;
   union
   {
      rvp8_dec d;        /* lossy (VP8) incremental state */
      struct
      {
         vlbd b;     /* lossless (VP8L) incremental state */
         vbr br;     /* bit reader referenced by b (must not move) */
      } l;
   } u;
   int phase;
   int cursor;       /* row / pixel progress within the current phase */
   /* rwebp_set_rows: where a lossy still's rows go (NULL once declined
    * or done), and the two rows they are made in */
   const struct rwebp_rows *rows;
   uint32_t *rows_buf;
   size_t    rows_buf_w;
   /* A lossy image's ALPH plane, merged into each row as it is made */
   alph_st   alph;
   /* The ICCP profile to sRGB, for each row as it is finished */
   image_cms_t *cms;
   bool      rgba;
   bool      raw_colour; /* rwebp_set_raw_colour */
};

static rwebp_t *rwebp_local_decoder(const uint8_t *data, size_t len,
      const rw_ctr *local)
{
   rwebp_t *r = rwebp_alloc();
   if (!r) return NULL;
   rwebp_set_buf_ptr(r, (void*)data, len);
   r->local = local;
   return r;
}

size_t rwebp_still_consumed_pinned(const rwebp_t *r, size_t *lo, size_t *hi)
{
   const uint8_t *next;
   const alph_st *a;
   if (lo && hi) *lo = *hi = 0;
   if (!r || !r->buff_data || !r->buff_len || r->phase == RWEBP_PHASE_IDLE)
      return 0;
   if (r->phase == RWEBP_PHASE_L_XFORM)
      return r->avail;
   if (r->phase == RWEBP_PHASE_L_PIXELS || r->phase == RWEBP_PHASE_L_STREAM)
      return (size_t)(r->u.l.br.buf - r->buff_data);

   /* VP8 reads modes and token partitions concurrently. Once filtering
    * starts, only an unmaterialized alpha plane can still borrow input. */
   next = r->buff_data + r->avail;
   if (r->phase == RWEBP_PHASE_ROWS || r->phase == RWEBP_PHASE_FUSED)
   {
      next = rwebp_vp8_next(&r->u.d);
   }
   a = &r->alph;
   if (a->w && !a->plane && a->next < a->h)
   {
      const uint8_t *alpha = a->lb ? a->br.buf
            : a->raw + (size_t)a->next * a->w;
      const uint8_t *end = a->lb ? a->br.end : a->raw + (size_t)a->w * a->h;
      if (alpha < end && alpha < next)
      {
         if (lo && hi)
         {
            *lo = (size_t)(alpha - r->buff_data);
            *hi = (size_t)(end - r->buff_data);
         }
         else
            next = alpha;
      }
   }
   return (size_t)(next - r->buff_data);
}

size_t rwebp_still_consumed(const rwebp_t *r)
{
   return rwebp_still_consumed_pinned(r, NULL, NULL);
}

/* A row made for rwebp_set_rows's caller, in byte order */
static void rwebp_row_out(void *user, unsigned y, uint32_t *row)
{
   rwebp_t *rwebp = (rwebp_t*)user;
#ifdef MSB_FIRST
   int x;
#endif
   alph_row(&rwebp->alph, y, row);
   if (rwebp->cms)
      image_cms_row(rwebp->cms, row, (size_t)rwebp->u.d.w, rwebp->rgba);
#ifdef MSB_FIRST
   for (x = 0; x < rwebp->u.d.w; x++)
   {
      uint32_t v = row[x];
      row[x] = (v >> 24) | ((v >> 8) & 0xFF00u)
             | ((v << 8) & 0xFF0000u) | (v << 24);
   }
#endif
   if (rwebp->rows->done)
      rwebp->rows->done(rwebp->rows->user, y, (const uint8_t*)row);
}

/* A lossless row for rwebp_set_rows's caller, in byte order */
static void rwebp_lrow_out(rwebp_t *rwebp, unsigned y, uint32_t *row,
      unsigned w)
{
#ifdef MSB_FIRST
   unsigned x;
#endif
   if (rwebp->cms)
      image_cms_row(rwebp->cms, row, w, rwebp->rgba);
#ifdef MSB_FIRST
   for (x = 0; x < w; x++)
   {
      uint32_t v = row[x];
      row[x] = (v >> 24) | ((v >> 8) & 0xFF00u)
             | ((v << 8) & 0xFF0000u) | (v << 24);
   }
#endif
   if (rwebp->rows->done)
      rwebp->rows->done(rwebp->rows->user, y, (const uint8_t*)row);
}

/* Tear down an in-flight incremental decode. Frees the pending output
 * buffer as well - callers that hand the buffer out (the END paths)
 * must clear output_image first, transferring ownership. */
static void rwebp_proc_reset(rwebp_t *rwebp)
{
   if (rwebp->phase != RWEBP_PHASE_IDLE)
   {
      if (rwebp->phase == RWEBP_PHASE_L_PIXELS
            || rwebp->phase == RWEBP_PHASE_L_XFORM
            || rwebp->phase == RWEBP_PHASE_L_STREAM)
         vlbd_abort(&rwebp->u.l.b);
      else
         rvp8_abort(&rwebp->u.d);
      free(rwebp->output_image);
      rwebp->output_image = NULL;
   }
   alph_end(&rwebp->alph);
   image_cms_free(rwebp->cms);
   rwebp->cms    = NULL;
   rwebp->phase  = RWEBP_PHASE_IDLE;
   rwebp->cursor = 0;
}

/* A literal consumes at most four 15-bit codes. A copy consumes two
 * codes plus at most 10 length and 18 distance bits. Budget eight
 * unread bytes per output pixel until the final refill. Read-ahead
 * stays in the accumulator and a copy only increases pixel progress. */
static int rwebp_pixel_budget(const rwebp_t *r)
{
   const vbr *br = &r->u.l.br;
   size_t count;
   if (r->avail >= r->payload_end)
      return RWEBP_L_PX_PER_CALL;
   count = (size_t)(br->end - br->buf) / 8;
   return count < RWEBP_L_PX_PER_CALL ? (int)count : RWEBP_L_PX_PER_CALL;
}

int rwebp_process_image(rwebp_t *rwebp, void **buf_data,
      size_t size, unsigned *width, unsigned *height,
      bool supports_rgba)
{
   size_t len;
   if (!rwebp || !rwebp->buff_data) return IMAGE_PROCESS_ERROR;
   len = rwebp->buff_len > 0 ? rwebp->buff_len : size;
   if (!rwebp->buff_len) rwebp->avail = len;

   switch (rwebp->phase)
   {
      case RWEBP_PHASE_IDLE:
      {
         rw_ctr c;
         /* The container once, for the profile and the image both */
         int parsed;
         if (rwebp->local)
         {
            if (rwebp->avail < rwebp->retry_at) return IMAGE_PROCESS_WAIT;
            c = *rwebp->local;
            len = rwebp->avail;
            parsed = 1;
         }
         else if (rwebp->buff_len && rwebp->avail < len)
         {
            if (rwebp->avail < rwebp->retry_at)
               return IMAGE_PROCESS_WAIT;
            len = rwebp->avail;
            parsed = rw_parse_prefix(rwebp->buff_data, len, rwebp->buff_len, &c);
            if (!parsed) return IMAGE_PROCESS_WAIT;
         }
         else
            parsed = rw_parse(rwebp->buff_data, len, &c);
         image_cms_free(rwebp->cms);
         rwebp->cms  = parsed && !rwebp->raw_colour
            ? rw_cms_new(c.iccp, c.iccps) : NULL;
         rwebp->rgba = supports_rgba;
         if (     parsed
               && c.vp8 && c.vp8s > 0
               && !(c.vp8l && c.vp8ls > 0))
         {
            /* The key frame's size (bytes 6-9 of the VP8 chunk, which
             * rvp8_begin reads too; a chunk too short for them fails
             * there) */
            unsigned fw = c.vp8s >= 10
               ? (unsigned)((c.vp8[6] | (c.vp8[7] << 8)) & 0x3FFF) : 0;
            unsigned fh = c.vp8s >= 10
               ? (unsigned)((c.vp8[8] | (c.vp8[9] << 8)) & 0x3FFF) : 0;
            size_t offset = (size_t)(c.vp8 - rwebp->buff_data);
            int rc;
            if (!rwebp->size_sent)
            {
               if (rwebp->rows && rwebp->rows->size
                     && !rwebp->rows->size(rwebp->rows->user, fw, fh))
                  rwebp->rows = NULL;
               rwebp->size_sent = true;
               /* The alpha stream, which then decodes a row at a time as
                * the colour rows ask for it - streamed, the frame is never
                * held.  Made whole instead, words-path VP8L alpha (a
                * predictor or a colour cache) is unpacked to a byte plane
                * now, while its stream is the only thing held: kept to the
                * end, the stream and its row buffers would outweigh the
                * plane on top of the colour planes and the image.  One
                * whose size turns out not to match is dropped below.  A
                * failed ALPH leaves the image opaque, as the one-shot path
                * always has. */
               alph_end(&rwebp->alph);   /* one a failed step left */
               if (c.alph && c.alphs > 0 && fw && fh)
               {
                  alph_begin(&rwebp->alph, c.alph, c.alphs, fw, fh);
                  if (!rwebp->rows)
                     alph_materialize(&rwebp->alph);
               }
            }
            rc = rvp8_begin_prefix(c.vp8, c.vp8s, len - offset, &rwebp->u.d,
                  rwebp->rows ? RWEBP_WINDOW_MB_ROWS : 0);
            if (rc > 0) return IMAGE_PROCESS_WAIT;
            if (rc < 0) return IMAGE_PROCESS_ERROR;
            if (     rwebp->rows
                  && rwebp->rows_buf_w < (size_t)rwebp->u.d.w)
            {
               uint32_t *buf = (uint32_t*)malloc(
                     (size_t)rwebp->u.d.w * 2 * sizeof(uint32_t));
               if (!buf)
               {
                  rvp8_abort(&rwebp->u.d);
                  return IMAGE_PROCESS_ERROR;
               }
               free(rwebp->rows_buf);
               rwebp->rows_buf   = buf;
               rwebp->rows_buf_w = (size_t)rwebp->u.d.w;
            }
            if (     !rwebp->rows
                  && !(rwebp->output_image = rvp8_output(&rwebp->u.d)))
            {
               rvp8_abort(&rwebp->u.d);
               return IMAGE_PROCESS_ERROR;
            }
            /* Alpha goes into each row as it is made, sliced or
             * streamed */
            if (     rwebp->alph.w != (unsigned)rwebp->u.d.w
                  || rwebp->alph.h != (unsigned)rwebp->u.d.h)
               alph_end(&rwebp->alph);
            rwebp->phase   = rwebp->rows ? RWEBP_PHASE_FUSED
                                         : RWEBP_PHASE_ROWS;
            rwebp->cursor  = 0;
            /* Channel order is selected at the YUV->RGB store inside
             * rvp8_upsample_rows. */
            rwebp->u.d.swap_rb = supports_rgba ? 1 : 0;
            *width  = (unsigned)rwebp->u.d.w;
            *height = (unsigned)rwebp->u.d.h;
            return IMAGE_PROCESS_NEXT;
         }
         if (parsed && c.vp8l && c.vp8ls > 0)
         {
            /* Sliced lossless path. The header is parsed here; the
             * bit reader must live in the context because the stream
             * state keeps a pointer to it across calls. */
            uint32_t sig, lw, lh;
            vbr *br = &rwebp->u.l.br;
            size_t offset = (size_t)(c.vp8l - rwebp->buff_data);
            size_t have = len - offset;
            bool partial = have < c.vp8ls;
            int rc;
            rwebp->payload_end = offset + c.vp8ls;
            vbr_init(br, c.vp8l, partial ? have : c.vp8ls);
            br->partial = partial;
            sig = vbr_read(br, 8);
            lw  = vbr_read(br, 14) + 1;
            lh  = vbr_read(br, 14) + 1;
            vbr_read(br, 1);                    /* alpha_is_used */
            /* rwebp_set_rows: rows instead of the image, each made as
             * its pixels complete - the pixels kept in a ring as far
             * back as a copy can reach, not a frame - unless the size
             * is declined */
            if (!rwebp->size_sent && rwebp->rows && rwebp->rows->size
                  && !rwebp->rows->size(rwebp->rows->user, lw, lh))
               rwebp->rows = NULL;
            rwebp->size_sent = true;
            if (sig == 0x2F && vbr_read(br, 3) != 0)
               sig = 0;
            rc = sig == 0x2F ? vlbd_begin(&rwebp->u.l.b, br, lw, lh,
                  0, rwebp->rows != NULL) : -1;
            /* Transform subimages and Huffman trees are built together.
             * If the prefix ran out, discard that attempt and double
             * the probe size. Never resume a zero-padded bit reader. */
            if (partial && (rc || br->nb < 0))
            {
               if (!rc) vlbd_abort(&rwebp->u.l.b);
               rwebp->retry_at = have > c.vp8ls / 2
                     ? rwebp->payload_end : offset + 2 * have;
               return IMAGE_PROCESS_WAIT;
            }
            if (!rc)
            {
               rwebp->u.l.b.swap_rb = supports_rgba ? 1 : 0;
               rwebp->u.l.b.cms = rwebp->cms;
               if (rwebp->rows && vlbd_stream_begin(&rwebp->u.l.b) != 0)
               {
                  vlbd_abort(&rwebp->u.l.b);
                  rwebp->rows = NULL;
                  return IMAGE_PROCESS_ERROR;
               }
               rwebp->phase = rwebp->rows ? RWEBP_PHASE_L_STREAM
                                           : RWEBP_PHASE_L_PIXELS;
               rwebp->cursor = 0;
               *width = lw;
               *height = lh;
               return IMAGE_PROCESS_NEXT;
            }
            rwebp->rows = NULL;
            /* Malformed header: fall through to the one-shot path,
             * which reports the failure through the usual route. */
         }
         if (rwebp->local) return IMAGE_PROCESS_ERROR;
         /* Everything else: single-shot decode */
         rwebp->output_image = rwebp_do(rwebp->buff_data, len,
               width, height, supports_rgba);
         if (rwebp->output_image && rwebp->cms)
            image_cms_row(rwebp->cms, rwebp->output_image,
                  (size_t)*width * *height, supports_rgba);
         *buf_data = rwebp->output_image;
         return rwebp->output_image ? IMAGE_PROCESS_END : IMAGE_PROCESS_ERROR;
      }

      case RWEBP_PHASE_L_STREAM:
      {
         vlbd    *b  = &rwebp->u.l.b;
         unsigned lw = b->width, lh = b->height;
         int y       = rwebp->cursor;
         int count = rwebp_pixel_budget(rwebp);
         int more;
         if (!count) return IMAGE_PROCESS_WAIT;
         more = b->st.ring_mask ? vlds_pixels_ring(&b->st, count)
                                : vlds_pixels(&b->st, count);
         /* Each row out the moment its last pixel is in - before the
          * next batch could come round the ring onto it */
         while (     y < (int)lh
               && (  !more
                  || (size_t)(y + 1) * (size_t)b->cw <= (size_t)b->st.pi))
         {
            rwebp_lrow_out(rwebp, (unsigned)y, vlbd_stream_row(b, y), lw);
            y++;
         }
         rwebp->cursor = y;
         *width  = lw;
         *height = lh;
         if (y < (int)lh)
            return IMAGE_PROCESS_NEXT;
         if (rwebp->avail < rwebp->payload_end)
            return IMAGE_PROCESS_WAIT;
         *buf_data   = NULL;    /* the rows went to rwebp_set_rows's caller */
         rwebp->rows = NULL;
         rwebp_proc_reset(rwebp);
         return IMAGE_PROCESS_END;
      }

      case RWEBP_PHASE_L_PIXELS:
      {
         int count = rwebp_pixel_budget(rwebp);
         if (!count) return IMAGE_PROCESS_WAIT;
         if (vlds_pixels(&rwebp->u.l.b.st, count) == 0)
         {
            if (rwebp->avail < rwebp->payload_end)
               return IMAGE_PROCESS_WAIT;
            rwebp->phase = RWEBP_PHASE_L_XFORM;
         }
         *width  = rwebp->u.l.b.width;
         *height = rwebp->u.l.b.height;
         return IMAGE_PROCESS_NEXT;
      }

      case RWEBP_PHASE_L_XFORM:
      {
         /* Capture dimensions first: vlbd_finish clears the state. */
         unsigned lw = rwebp->u.l.b.width;
         unsigned lh = rwebp->u.l.b.height;
         int rc = vlbd_xform_rows(&rwebp->u.l.b, RWEBP_L_XF_ROWS_PER_CALL);
         *width  = lw;
         *height = lh;
         if (rc < 0)
         {
            rwebp_proc_reset(rwebp);
            return IMAGE_PROCESS_ERROR;
         }
         if (rc > 0)
            return IMAGE_PROCESS_NEXT;
         rwebp->output_image = vlbd_finish(&rwebp->u.l.b);
         if (!rwebp->output_image)
         {
            rwebp->phase = RWEBP_PHASE_IDLE;
            return IMAGE_PROCESS_ERROR;
         }
         *buf_data = rwebp->output_image;
         rwebp->output_image = NULL; /* ownership -> caller */
         rwebp->phase = RWEBP_PHASE_IDLE;
         return IMAGE_PROCESS_END;
      }

      case RWEBP_PHASE_ROWS:
      {
         int rc = rvp8_rows(&rwebp->u.d, RWEBP_ROWS_PER_CALL);
         if (rc == RVP8_WAIT) return IMAGE_PROCESS_WAIT;
         if (!rc)
         {
            rwebp->phase  = RWEBP_PHASE_FILTER;
            rwebp->cursor = 0;
         }
         *width  = (unsigned)rwebp->u.d.w;
         *height = (unsigned)rwebp->u.d.h;
         return IMAGE_PROCESS_NEXT;
      }

      case RWEBP_PHASE_FILTER:
         if (rwebp->u.d.lf_level <= 0)
         {
            rwebp->phase  = RWEBP_PHASE_UPSAMPLE;
            rwebp->cursor = 0;
         }
         else
         {
            rvp8_filter_rows(&rwebp->u.d, rwebp->cursor,
                  rwebp->cursor + RWEBP_LF_ROWS_PER_CALL);
            rwebp->cursor += RWEBP_LF_ROWS_PER_CALL;
            if (rwebp->cursor >= rwebp->u.d.mbh)
            {
               rwebp->phase  = RWEBP_PHASE_UPSAMPLE;
               rwebp->cursor = 0;
            }
         }
         *width  = (unsigned)rwebp->u.d.w;
         *height = (unsigned)rwebp->u.d.h;
         return IMAGE_PROCESS_NEXT;

      case RWEBP_PHASE_FUSED:
      {
         int rc = rvp8_rows_fused(&rwebp->u.d, rwebp->rows_buf,
               RWEBP_ROWS_PER_CALL, rwebp_row_out, rwebp);
         if (rc == RVP8_WAIT) return IMAGE_PROCESS_WAIT;
         *width  = (unsigned)rwebp->u.d.w;
         *height = (unsigned)rwebp->u.d.h;
         if (rc < 0)
         {
            rwebp->rows = NULL;
            rwebp_proc_reset(rwebp);
            return IMAGE_PROCESS_ERROR;
         }
         if (rc > 0)
            return IMAGE_PROCESS_NEXT;
         *buf_data   = NULL;    /* the rows went to rwebp_set_rows's caller */
         rwebp->rows = NULL;
         rwebp_proc_reset(rwebp);
         return IMAGE_PROCESS_END;
      }

      case RWEBP_PHASE_UPSAMPLE:
      {
         int y = rwebp->cursor;
         rwebp->cursor = rvp8_upsample_rows(&rwebp->u.d,
               rwebp->output_image, rwebp->cursor,
               RWEBP_UPS_ROWS_PER_CALL);
         /* The rows just made take their alpha, and go to sRGB, while
          * cache-warm */
         for (; y < rwebp->cursor; y++)
         {
            uint32_t *row = rwebp->output_image + (size_t)y * rwebp->u.d.w;
            alph_row(&rwebp->alph, (unsigned)y, row);
            if (rwebp->cms)
               image_cms_row(rwebp->cms, row, (size_t)rwebp->u.d.w,
                     rwebp->rgba);
         }
         *width  = (unsigned)rwebp->u.d.w;
         *height = (unsigned)rwebp->u.d.h;
         if (rwebp->cursor >= rwebp->u.d.h)
         {
            *buf_data = rwebp->output_image;
            rwebp->output_image = NULL; /* ownership -> caller */
            rwebp_proc_reset(rwebp);
            return IMAGE_PROCESS_END;
         }
         return IMAGE_PROCESS_NEXT;
      }
   }
   return IMAGE_PROCESS_ERROR;
}

bool rwebp_is_animated_ex(const uint8_t *buf, size_t len, int *need_more)
{
   if (need_more) *need_more = 0;
   if (len < 12)
   {
      if (need_more) *need_more = 1;
      return false;
   }
   if (rw32(buf) != RW_CC('R','I','F','F') || rw32(buf+8) != RW_CC('W','E','B','P'))
      return false;
   if (len < 21)
   {
      if (need_more) *need_more = 1;
      return false;
   }
   /* VP8X is the first chunk when present; its first payload byte
    * carries the flags, bit 1 the animation */
   if (rw32(buf+12) != RW_CC('V','P','8','X'))
      return false;
   return (buf[20] & 0x02) != 0;
}

bool rwebp_still_ready(const void *buf, size_t avail)
{
   rw_ctr c;
   /* rw_parse's chunk walk stops at the first chunk that does not fit
    * inside 'avail', so success means the still image's chunk - and
    * everything a decode of it touches - lies wholly within the
    * prefix. */
   return rw_parse((const uint8_t*)buf, avail, &c) != 0;
}

bool rwebp_set_buf_ptr(rwebp_t *rwebp, void *data, size_t len)
{
   if (!rwebp) return false;
   rwebp->buff_data = (uint8_t*)data;
   rwebp->buff_len = len;
   rwebp->avail = len;
   rwebp->retry_at = rwebp->payload_end = 0;
   rwebp->size_sent = false;
   return true;
}

void rwebp_set_avail(rwebp_t *r, size_t avail)
{
   if (!r) return;
   if (avail > r->buff_len) avail = r->buff_len;
   if (r->phase == RWEBP_PHASE_ROWS || r->phase == RWEBP_PHASE_FUSED)
   {
      if (avail <= r->avail) return;
      rvp8_extend(&r->u.d, r->buff_data + avail);
   }
   else if (r->phase == RWEBP_PHASE_L_STREAM || r->phase == RWEBP_PHASE_L_PIXELS)
   {
      if (avail <= r->avail) return;
      r->u.l.br.end = r->buff_data + (avail < r->payload_end ? avail : r->payload_end);
   }
   r->avail = avail;
}

void rwebp_free(rwebp_t *rwebp)
{
   if (!rwebp)
      return;
   rwebp_proc_reset(rwebp);
   free(rwebp->rows_buf);
   free(rwebp);
}

bool rwebp_set_rows(rwebp_t *rwebp, const struct rwebp_rows *rows)
{
   if (!rwebp || rwebp->phase != RWEBP_PHASE_IDLE)
      return false;
   rwebp->rows = rows;
   return true;
}

void rwebp_set_raw_colour(rwebp_t *rwebp, bool raw)
{
   if (rwebp && rwebp->phase == RWEBP_PHASE_IDLE)
      rwebp->raw_colour = raw;
}

rwebp_t *rwebp_alloc(void) { return (rwebp_t*)calloc(1, sizeof(rwebp_t)); }
