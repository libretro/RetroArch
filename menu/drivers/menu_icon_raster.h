#ifndef MENU_ICON_RASTER_H
#define MENU_ICON_RASTER_H

#include <string.h>
#include "../../gfx/gfx_icon_coverage.h"

#define OZONE_ICON_SIZE MENU_ART_SIZE
#define OZONE_ICON_X_SCALE (OZONE_ICON_SIZE * 4 / 64)
#define OZONE_ICON_Y_SCALE (OZONE_ICON_SIZE * 8 / 64)

typedef struct ozone_point
{
   double x, y;
} ozone_point_t;

/* Quantise before sorting. Equal sample positions have zero width. */
static int ozone_icon_sample(double x)
{
   return (int)(x * OZONE_ICON_X_SCALE + 0.5);
}

static void ozone_icon_span(uint32_t *pixels, int y, int x, int end,
      bool erase, uint32_t mask)
{
   /* Each nibble covers four horizontal samples. */
   static const uint32_t suffix[5] = {
      0xffffffffu, 0xeeeeeeeeu, 0xccccccccu, 0x88888888u, 0
   };
   uint32_t *row = pixels + (y >> 3) * OZONE_ICON_SIZE;
   int first, last;
   uint32_t left, right;
   x = MAX(0,x);
   end = MIN(OZONE_ICON_SIZE * 4,end);
   if (x >= end)
      return;
   first = x >> 2;
   last = (end - 1) >> 2;
   /* A run of whole pixels needs no read-modify-write. */
   if (mask == 0xffffffffu && !((x | end) & 3))
   {
      memset(row + first, erase ? 0 : 0xff, (last - first + 1) * sizeof(*row));
      return;
   }
   /* Clip the first and last pixels in each active four-bit subrow. */
   left = mask & suffix[x & 3];
   right = mask & ~suffix[((end - 1) & 3) + 1];
   if (first == last)
      left &= right;
   if (erase)
   {
      row[first] &= ~left;
      for (x = first + 1; x < last; x++)
         row[x] &= ~mask;
      if (first != last)
         row[last] &= ~right;
   }
   else
   {
      row[first] |= left;
      for (x = first + 1; x < last; x++)
         row[x] |= mask;
      if (first != last)
         row[last] |= right;
   }
}

/* Combine identical horizontal spans within each destination row. */
static void ozone_icon_rows(uint32_t *pixels, int y, int limit,
      int left, int right, bool erase)
{
   uint32_t mask = 0xffffffffu << (4 * (y & 7));
   int next = (y | 7) + 1;
   while (next <= limit)
   {
      ozone_icon_span(pixels, y, left, right, erase, mask);
      y = next;
      next += 8;
      mask = 0xffffffffu;
   }
   if (y < limit)
   {
      mask &= (1u << (4 * (limit & 7))) - 1;
      ozone_icon_span(pixels, y, left, right, erase, mask);
   }
}

/* Rounded boxes, capsules and ellipses share a horizontal span. */
static void ozone_icon_box(uint32_t *pixels, double cx, double cy,
      double w, double h, double rx, double ry, bool erase)
{
   int y = MAX(0, (int)((cy - h) * OZONE_ICON_Y_SCALE + 0.5));
   int end = MIN(OZONE_ICON_SIZE * 8, (int)((cy + h) * OZONE_ICON_Y_SCALE + 0.5));
   /* Reflect only when the clipped sample interval is exactly centred.
    * Both halves then have identical distances on the binary grid. */
   int start = ozone_icon_sample(cx - w);
   int stop = ozone_icon_sample(cx + w);
   bool mirror = y + end == cy * (2 * OZONE_ICON_Y_SCALE);
   for (; y < end; y++)
   {
      double dy = fabs((y + 0.5) / OZONE_ICON_Y_SCALE - cy) - (h - ry);
      if (dy > 0 && ry > 0)
      {
         int left = 0, right = 0;
         uint32_t mask = 0, reflected = 0;
         /* Combine matching spans until either half reaches the next
          * pixel row. Each mask holds eight four-bit subrows. */
         for (;;)
         {
            double d = dy / ry;
            double extent = w - rx * (1 - sqrt(MAX(0.0, 1 - d * d)));
            int l = ozone_icon_sample(cx - extent);
            int r = ozone_icon_sample(cx + extent);
            if (mask && (l != left || r != right))
            {
               ozone_icon_span(pixels, y, left, right, erase, mask);
               if (reflected)
                  ozone_icon_span(pixels, end, left, right, erase, reflected);
               mask = reflected = 0;
            }
            left = l;
            right = r;
            mask |= 15u << (4 * (y & 7));
            if (mirror && y + 1 < end)
            {
               end--;
               reflected |= 15u << (4 * (end & 7));
            }
            if ((y & 7) == 7 || y + 1 >= end || (mirror && !(end & 7)))
               break;
            dy = fabs((y + 1.5) / OZONE_ICON_Y_SCALE - cy) - (h - ry);
            if (dy <= 0)
               break;
            y++;
         }
         if (reflected)
            ozone_icon_span(pixels, end, left, right, erase, reflected);
         ozone_icon_span(pixels, y, left, right, erase, mask);
      }
      else
      {
         /* Straight sides have identical coverage until the next corner. */
         int limit = end;
         if (ry > 0)
         {
            limit = (int)((cy + (h - ry)) * OZONE_ICON_Y_SCALE + 0.5);
            limit = MIN(limit, end);
            /* Check the last sample with the same rounding as dy above. */
            while (limit > y + 1 &&
                  (limit - 0.5) / OZONE_ICON_Y_SCALE - cy > h - ry)
               limit--;
            limit = MAX(limit, y + 1);
         }
         ozone_icon_rows(pixels, y, limit, start, stop, erase);
         y = limit - 1;
      }
   }
}

static int ozone_icon_crossing(const ozone_point_t *a,
      const ozone_point_t *b, double h)
{
   return ozone_icon_sample(a->x + (h - a->y) * (b->x - a->x) / (b->y - a->y));
}

static void ozone_icon_polygon(uint32_t *pixels, const ozone_point_t *v,
      unsigned count, bool erase)
{
   unsigned i, j, n = 0;
   uint8_t active[96];
   uint16_t edges[96];
   double lo = 64, hi = 0, next = 0;
   int y, end;
   if (count > ARRAY_SIZE(active))
      return;
   for (i = 0; i < count; i++)
   {
      lo = MIN(lo, v[i].y);
      hi = MAX(hi, v[i].y);
   }
   end = MIN(OZONE_ICON_SIZE * 8, (int)(hi * OZONE_ICON_Y_SCALE + 0.5));
   for (y = MAX(0, (int)(lo * OZONE_ICON_Y_SCALE)); y < end; y++)
   {
      double h = (y + 0.5) / OZONE_ICON_Y_SCALE;
      /* Only vertex heights change which edges cross the sample row. */
      if (h >= next)
      {
         n = 0;
         next = hi;
         for (i = 0, j = count - 1; i < count; j = i++)
         {
            if (v[i].y > h && v[i].y < next)
               next = v[i].y;
            if ((v[i].y > h) != (v[j].y > h))
               active[n++] = (uint8_t)i;
         }
      }
      /* A single span can reuse the same edge pair up to the next
       * vertex. Merge adjacent subrows with matching endpoints. */
      if (n == 2)
      {
         const ozone_point_t *a = v + active[0];
         const ozone_point_t *b = v + (active[0] ? active[0] - 1u : count - 1);
         const ozone_point_t *c = v + active[1];
         /* Active indices are increasing, so only the first can wrap. */
         const ozone_point_t *d = c - 1;
         int left = 0, right = 0;
         uint32_t mask = 0;
         if (a->x == b->x && c->x == d->x)
         {
            int u = ozone_icon_sample(a->x);
            int w = ozone_icon_sample(c->x);
            int limit = MIN(end, (int)(next * OZONE_ICON_Y_SCALE + 0.5));
            /* A sample exactly on the next vertex belongs to the next pair. */
            if ((limit - 0.5) / OZONE_ICON_Y_SCALE >= next)
               limit--;
            ozone_icon_rows(pixels, y, limit, MIN(u,w), MAX(u,w), erase);
            y = limit - 1;
            continue;
         }
         for (;;)
         {
            int u = ozone_icon_crossing(a, b, h);
            int w = ozone_icon_crossing(c, d, h);
            int l = MIN(u,w), r = MAX(u,w);
            if (mask && (l != left || r != right || !(y & 7)))
            {
               ozone_icon_span(pixels, y - 1, left, right, erase, mask);
               mask = 0;
            }
            left = l;
            right = r;
            mask |= 15u << (4 * (y & 7));
            h = (y + 1.5) / OZONE_ICON_Y_SCALE;
            if (y + 1 == end || h >= next)
               break;
            y++;
         }
         ozone_icon_span(pixels, y, left, right, erase, mask);
         continue;
      }
      for (i = 0; i < n; i++)
      {
         unsigned k = i;
         unsigned a = active[i];
         unsigned b = a ? a - 1 : count - 1;
         int sample = ozone_icon_crossing(v + a, v + b, h);
         /* Clipping preserves the order and pairing of crossings. */
         sample = MAX(0, MIN(sample, OZONE_ICON_SIZE * 4));
         while (k && edges[k - 1] > sample)
         {
            edges[k] = edges[k - 1];
            k--;
         }
         edges[k] = (uint16_t)sample;
      }
      for (i = 0; i < n; i += 2)
         ozone_icon_span(pixels, y, edges[i], edges[i + 1], erase,
               15u << (4 * (y & 7)));
   }
}


/* Draw the main-menu invader into an empty coverage mask. */
static INLINE void ozone_icon_invader(uint32_t *pixels)
{
   static const ozone_point_t body[] = {
      {6,34},{8.5,23},{12,23},{10.5,29},{16,29},{17.5,22.5},
      {25,22.5},{22,18},{25.5,18},{29,22.5},{35,22.5},{38.5,18},
      {42,18},{39,22.5},{46.5,22.5},{48,29},{53.5,29},{52,23},
      {55.5,23},{58,34},{49.5,34},{50.5,38.5},{42.5,38.5},
      {48,45.5},{43,45.5},{37.5,38.5},{26.5,38.5},{21,45.5},
      {16,45.5},{21.5,38.5},{13.5,38.5},{14.5,34}
   };
   ozone_icon_polygon(pixels, body, ARRAY_SIZE(body), false);
   ozone_icon_box(pixels, 23, 28.5, 3, 2.9, 0.5, 0.5, true);
   ozone_icon_box(pixels, 41, 28.5, 3, 2.9, 0.5, 0.5, true);
}

static void ozone_icon_segment(uint32_t *p, double x, double y,
      double u, double v, double radius, bool start_cap)
{
   double dx = u - x, dy = v - y;
   double scale = radius / sqrt(dx * dx + dy * dy);
   ozone_point_t side[4];
   dx *= scale;
   dy *= scale;
   side[0].x = x - dy; side[0].y = y + dx;
   side[1].x = x + dy; side[1].y = y - dx;
   side[2].x = u + dy; side[2].y = v - dx;
   side[3].x = u - dy; side[3].y = v + dx;
   ozone_icon_polygon(p,side,4,false);
   if (start_cap)
      ozone_icon_box(p,x,y,radius,radius,radius,radius,false);
   ozone_icon_box(p,u,v,radius,radius,radius,radius,false);
}

static INLINE void ozone_icon_stroke(uint32_t *p, double x, double y,
      double u, double v, double radius)
{
   ozone_icon_segment(p,x,y,u,v,radius,true);
}

static INLINE void ozone_icon_outline(uint32_t *p, const ozone_point_t *v,
      unsigned count, double radius)
{
   unsigned i, j;
   for (i = 0, j = count - 1; i < count; j = i++)
      /* The previous segment supplies the start cap. */
      ozone_icon_segment(p,v[j].x,v[j].y,v[i].x,v[i].y,radius,false);
}

/* Sample a cubic contour directly in design space. Adjacent segments
 * share their endpoints, including the closing edge. */
static INLINE void ozone_icon_contour(uint32_t *p, const ozone_point_t *path,
      unsigned segments, bool mirror, bool erase)
{
   ozone_point_t v[96];
   unsigned i, j;
   if (segments > ARRAY_SIZE(v) / 12)
      return;
   for (i = 0; i < segments; i++, path += 3)
      for (j = 0; j < 12; j++)
      {
         double t = j / 12.0, u = 1 - t;
         double a = u*u*u, b = 3*u*u*t, c = 3*u*t*t, d = t*t*t;
         double x = a*path[0].x + b*path[1].x + c*path[2].x + d*path[3].x;
         v[i*12+j].x = mirror ? 64 - x : x;
         v[i*12+j].y = a*path[0].y + b*path[1].y + c*path[2].y + d*path[3].y;
      }
   ozone_icon_polygon(p,v,segments * 12,erase);
}


static uint32_t ozone_icon_color(uint32_t bits)
{
   bits = ((gfx_icon_samples(bits) * 255 + 16) >> 5) << 24;
   return bits | 0x00ffffffu;
}

static void ozone_icon_resolve(uint32_t *p)
{
   unsigned i;
#if defined(__LP64__) || defined(_WIN64)
   const unsigned group = 8;
#else
   const unsigned group = 4;
#endif
   for (i = 0; i < OZONE_ICON_SIZE * OZONE_ICON_SIZE; i += group)
   {
      unsigned j;
#if defined(__LP64__) || defined(_WIN64)
      /* Read pairs without assuming alignment beyond a single pixel. */
      uint64_t a, b, c, d;
      memcpy(&a, p + i, sizeof(a));
      memcpy(&b, p + i + 2, sizeof(b));
      memcpy(&c, p + i + 4, sizeof(c));
      memcpy(&d, p + i + 6, sizeof(d));
#else
      uint32_t a = p[i], b = p[i+1], c = p[i+2], d = p[i+3];
#endif
      /* Skip solid and empty groups. Keep transparent RGB white so
       * linear sampling cannot introduce a dark fringe. */
      if (!(a | b | c | d))
      {
         p[i] = p[i+1] = p[i+2] = p[i+3] = 0xffffffu;
         if (group == 8)
            p[i+4] = p[i+5] = p[i+6] = p[i+7] = 0xffffffu;
         continue;
      }
      if (!(~(a & b & c & d)))
         continue;
      for (j = i; j < i + group; j++)
         p[j] = ozone_icon_color(p[j]);
   }
}

/* Match both rounding steps of a full resolve followed by reduction.
 * Only mixed groups need their individual sample counts. */
static INLINE unsigned ozone_icon_alpha_sum(uint32_t a, uint32_t b,
      uint32_t c, uint32_t d)
{
   if (!(a | b | c | d))
      return 0;
   if ((a & b & c & d) == 0xffffffffu)
      return 4 * 255;
   return (ozone_icon_color(a) >> 24) + (ozone_icon_color(b) >> 24)
        + (ozone_icon_color(c) >> 24) + (ozone_icon_color(d) >> 24);
}

static INLINE uint32_t ozone_icon_row_bits(const uint32_t *p)
{
   return p[0] | p[1] | p[2] | p[3];
}

/* Resolve directly into the mask prefix or a strided atlas cell. A 4x
 * reduction averages all 16 alpha values before rounding, just once. */
static INLINE unsigned ozone_icon_resolve_into(uint32_t *p, unsigned limit,
      uint32_t *dst, unsigned stride)
{
   unsigned x, y;
   if (limit == OZONE_ICON_SIZE / 2)
   {
      for (y = 0; y < OZONE_ICON_SIZE; y += 2)
      {
         uint32_t *out = dst + (y / 2) * stride;
         const uint32_t *row = p + y * OZONE_ICON_SIZE;
         for (x = 0; x < OZONE_ICON_SIZE; x += 4)
         {
            const uint32_t *q = row + x;
            const uint32_t *r = q + OZONE_ICON_SIZE;
            unsigned sum;
#if defined(__LP64__) || defined(_WIN64)
            /* Check two pixels per load without requiring 64-bit alignment. */
            uint64_t a, b, c, d;
            memcpy(&a, q, sizeof(a));
            memcpy(&b, q + 2, sizeof(b));
            memcpy(&c, r, sizeof(c));
            memcpy(&d, r + 2, sizeof(d));
            if (!(a | b | c | d))
#else
            if (!(q[0] | q[1] | q[2] | q[3] | r[0] | r[1] | r[2] | r[3]))
#endif
            {
               out[0] = out[1] = 0xffffffu;
               out += 2;
               continue;
            }
            sum = ozone_icon_alpha_sum(q[0], q[1], r[0], r[1]);
            *out++ = 0xffffffu | (((sum + 2) >> 2) << 24);
            sum = ozone_icon_alpha_sum(q[2], q[3], r[2], r[3]);
            *out++ = 0xffffffu | (((sum + 2) >> 2) << 24);
         }
      }
      return limit;
   }
   if (limit == OZONE_ICON_SIZE / 4)
   {
      for (y = 0; y < OZONE_ICON_SIZE; y += 4)
      {
         uint32_t *out = dst + (y / 4) * stride;
         const uint32_t *row = p + y * OZONE_ICON_SIZE;
         for (x = 0; x < OZONE_ICON_SIZE; x += 4)
         {
            const uint32_t *block = row + x;
            unsigned i, sum = 0;
            /* Most of the canvas is transparent. Check all four rows
             * before counting samples in individual groups. */
            if (!(ozone_icon_row_bits(block) |
                  ozone_icon_row_bits(block + OZONE_ICON_SIZE) |
                  ozone_icon_row_bits(block + 2 * OZONE_ICON_SIZE) |
                  ozone_icon_row_bits(block + 3 * OZONE_ICON_SIZE)))
            {
               *out++ = 0xffffffu;
               continue;
            }
            for (i = 0; i < 4; i++)
            {
               const uint32_t *q = block + i * OZONE_ICON_SIZE;
               sum += ozone_icon_alpha_sum(q[0], q[1], q[2], q[3]);
            }
            *out++ = 0xffffffu | (((sum + 8) >> 4) << 24);
         }
      }
      return limit;
   }
   ozone_icon_resolve(p);
   if (dst != p)
      for (y = 0; y < OZONE_ICON_SIZE; y++)
         memcpy(dst + y * stride, p + y * OZONE_ICON_SIZE,
               OZONE_ICON_SIZE * sizeof(*p));
   return OZONE_ICON_SIZE;
}

static INLINE unsigned ozone_icon_resolve_size(uint32_t *p, unsigned limit)
{
   return ozone_icon_resolve_into(p, limit, p, limit);
}

#endif

#define OZ_BOX(x,y,w,h,r,e) ozone_icon_box(p,x,y,w,h,r,r,e)
#define OZ_DISC(x,y,r,e) OZ_BOX(x,y,r,r,r,e)
#define OZ_POLY(v,e) ozone_icon_polygon(p,v,sizeof(v)/sizeof((v)[0]),e)
#define OZ_CONTOUR(v,m,e) ozone_icon_contour(p,v,(ARRAY_SIZE(v)-1)/3,m,e)
