#ifndef MENU_ICON_RASTER_H
#define MENU_ICON_RASTER_H

#include <string.h>

#define OZONE_ICON_SIZE MENU_ART_SIZE
#define OZONE_ICON_X_SCALE (OZONE_ICON_SIZE * 4 / 64)
#define OZONE_ICON_Y_SCALE (OZONE_ICON_SIZE * 8 / 64)

typedef struct ozone_point
{
   double x, y;
} ozone_point_t;

static void ozone_icon_span(uint32_t *pixels, int y, double a, double b,
      bool erase, uint32_t mask)
{
   int x = MAX(0, (int)(a * OZONE_ICON_X_SCALE + 0.5));
   int end = MIN(OZONE_ICON_SIZE * 4, (int)(b * OZONE_ICON_X_SCALE + 0.5));
   uint32_t *row = pixels + (y >> 3) * OZONE_ICON_SIZE;
   int first, last;
   uint32_t left, right;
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
   left = mask & (0x11111111u * ((15u << (x & 3)) & 15u));
   right = mask & (0x11111111u * (15u >> (3 - ((end - 1) & 3))));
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

/* Rounded boxes, capsules and ellipses share a horizontal span. */
static void ozone_icon_box(uint32_t *pixels, double cx, double cy,
      double w, double h, double rx, double ry, bool erase)
{
   int y = MAX(0, (int)((cy - h) * OZONE_ICON_Y_SCALE + 0.5));
   int end = MIN(OZONE_ICON_SIZE * 8, (int)((cy + h) * OZONE_ICON_Y_SCALE + 0.5));
   /* Reflect only when the clipped sample interval is exactly centred.
    * Both halves then have identical distances on the binary grid. */
   bool mirror = y + end == cy * (2 * OZONE_ICON_Y_SCALE);
   for (; y < end; y++)
   {
      double dy = fabs((y + 0.5) / OZONE_ICON_Y_SCALE - cy) - (h - ry);
      if (dy > 0 && ry > 0)
      {
         double d = dy / ry;
         double extent = w - rx * (1 - sqrt(MAX(0.0, 1 - d * d)));
         if (mirror && y + 1 < end)
         {
            end--;
            ozone_icon_span(pixels, end, cx - extent, cx + extent, erase,
                  15u << (4 * (end & 7)));
         }
         ozone_icon_span(pixels, y, cx - extent, cx + extent, erase,
               15u << (4 * (y & 7)));
      }
      else if (!(y & 7) && y + 8 <= end &&
            (ry <= 0 || (y + 7.5) / OZONE_ICON_Y_SCALE - cy <= h - ry))
      {
         ozone_icon_span(pixels, y, cx - w, cx + w, erase, 0xffffffffu);
         y += 7;
      }
      else
         ozone_icon_span(pixels, y, cx - w, cx + w, erase,
               15u << (4 * (y & 7)));
   }
}

static void ozone_icon_polygon(uint32_t *pixels, const ozone_point_t *v,
      unsigned count, bool erase)
{
   unsigned i, j, n = 0;
   uint8_t active[96];
   double edges[96];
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
      for (i = 0; i < n; i++)
      {
         unsigned k = i;
         unsigned a = active[i];
         unsigned b = a ? a - 1 : count - 1;
         double x = v[a].x + (h - v[a].y) * (v[b].x - v[a].x) /
               (v[b].y - v[a].y);
         while (k && edges[k - 1] > x)
         {
            edges[k] = edges[k - 1];
            k--;
         }
         edges[k] = x;
      }
      for (i = 0; i < n; i += 2)
         ozone_icon_span(pixels, y, edges[i], edges[i + 1], erase,
               15u << (4 * (y & 7)));
   }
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

static void ozone_icon_stroke(uint32_t *p, double x, double y,
      double u, double v, double radius)
{
   ozone_icon_segment(p,x,y,u,v,radius,true);
}

static void ozone_icon_outline(uint32_t *p, const ozone_point_t *v,
      unsigned count, double radius)
{
   unsigned i, j;
   for (i = 0, j = count - 1; i < count; j = i++)
      /* The previous segment supplies the start cap. */
      ozone_icon_segment(p,v[j].x,v[j].y,v[i].x,v[i].y,radius,false);
}

/* Sample a cubic contour directly in design space. Adjacent segments
 * share their endpoints, including the closing edge. */
static void ozone_icon_contour(uint32_t *p, const ozone_point_t *path,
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


static void ozone_icon_resolve(uint32_t *p)
{
   unsigned i;
   /* Skip groups of four solid or empty pixels. RGB stays white even at zero alpha
    * so linear sampling cannot introduce a dark fringe. */
   for (i = 0; i < OZONE_ICON_SIZE * OZONE_ICON_SIZE; i += 4)
   {
      unsigned j;
      if (!(p[i] | p[i+1] | p[i+2] | p[i+3]))
      {
         p[i] = p[i+1] = p[i+2] = p[i+3] = 0xffffffu;
         continue;
      }
      if ((p[i] & p[i+1] & p[i+2] & p[i+3]) == 0xffffffffu)
         continue;
      for (j = i; j < i+4; j++)
      {
         uint32_t bits = p[j];
         bits -= (bits >> 1) & 0x55555555u;
         bits = (bits & 0x33333333u) + ((bits >> 2) & 0x33333333u);
         bits = ((bits + (bits >> 4)) & 0x0f0f0f0fu) * 0x01010101u;
         bits = ((((bits >> 24) * 255 + 16) >> 5) << 24);
         p[j] = bits | 0x00ffffffu;
      }
   }
}

#endif

#define OZ_BOX(x,y,w,h,r,e) ozone_icon_box(p,x,y,w,h,r,r,e)
#define OZ_DISC(x,y,r,e) OZ_BOX(x,y,r,r,r,e)
#define OZ_POLY(v,e) ozone_icon_polygon(p,v,sizeof(v)/sizeof((v)[0]),e)
#define OZ_CONTOUR(v,m,e) ozone_icon_contour(p,v,(ARRAY_SIZE(v)-1)/3,m,e)
