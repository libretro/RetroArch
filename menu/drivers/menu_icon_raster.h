#ifndef MENU_ICON_RASTER_H
#define MENU_ICON_RASTER_H
#define OZONE_ICON_SIZE MENU_ART_SIZE
#define OZONE_ICON_X_SCALE (OZONE_ICON_SIZE * 4 / 64)
#define OZONE_ICON_Y_SCALE (OZONE_ICON_SIZE * 8 / 64)

typedef struct ozone_point
{
   double x, y;
} ozone_point_t;

static void ozone_icon_span(uint32_t *pixels, int y, double a, double b,
      bool erase)
{
   int x = (int)(a * OZONE_ICON_X_SCALE + 0.5);
   int end = (int)(b * OZONE_ICON_X_SCALE + 0.5);
   uint32_t *row = pixels + (y >> 3) * OZONE_ICON_SIZE;
   unsigned shift = (y & 7) * 4;
   if (x < 0)
      x = 0;
   if (end > (OZONE_ICON_SIZE * 4))
      end = (OZONE_ICON_SIZE * 4);
   while (x < end)
   {
      int next = MIN((x | 3) + 1, end);
      unsigned bits = ((1u << (next - x)) - 1) << (shift + (x & 3));
      if (erase)
         row[x >> 2] &= ~bits;
      else
         row[x >> 2] |= bits;
      x = next;
   }
}

/* Rounded boxes, capsules and ellipses share a horizontal span. */
static void ozone_icon_box(uint32_t *pixels, double cx, double cy,
      double w, double h, double rx, double ry, bool erase)
{
   int y = MAX(0, (int)((cy - h) * OZONE_ICON_Y_SCALE + 0.5));
   int end = MIN(OZONE_ICON_SIZE * 8, (int)((cy + h) * OZONE_ICON_Y_SCALE + 0.5));
   for (; y < end; y++)
   {
      double dy = fabs((y + 0.5) / OZONE_ICON_Y_SCALE - cy) - (h - ry);
      double extent = w;
      if (dy > 0 && ry > 0)
      {
         double d = dy / ry;
         extent -= rx * (1 - sqrt(MAX(0.0, 1 - d * d)));
      }
      ozone_icon_span(pixels, y, cx - extent, cx + extent, erase);
   }
}

static void ozone_icon_polygon(uint32_t *pixels, const ozone_point_t *v,
      unsigned count, bool erase)
{
   unsigned i, j;
   double lo = 64, hi = 0;
   int y, end;
   if (count > 96)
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
      double edges[96];
      unsigned n = 0;
      for (i = 0, j = count - 1; i < count; j = i++)
      {
         double x;
         unsigned k;
         if ((v[i].y > h) == (v[j].y > h))
            continue;
         x = v[i].x + (h - v[i].y) * (v[j].x - v[i].x) /
               (v[j].y - v[i].y);
         k = n++;
         while (k && edges[k - 1] > x)
         {
            edges[k] = edges[k - 1];
            k--;
         }
         edges[k] = x;
      }
      for (i = 0; i < n; i += 2)
         ozone_icon_span(pixels, y, edges[i], edges[i + 1], erase);
   }
}


static void ozone_icon_stroke(uint32_t *p, double x, double y,
      double u, double v, double radius)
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
   ozone_icon_box(p,x,y,radius,radius,radius,radius,false);
   ozone_icon_box(p,u,v,radius,radius,radius,radius,false);
}

static void ozone_icon_outline(uint32_t *p, const ozone_point_t *v,
      unsigned count, double radius)
{
   unsigned i, j;
   for (i = 0, j = count - 1; i < count; j = i++)
      ozone_icon_stroke(p,v[j].x,v[j].y,v[i].x,v[i].y,radius);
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
   /* Resolve only partial pixels. RGB stays white even at zero alpha
    * so linear sampling cannot introduce a dark fringe. */
   for (i = 0; i < OZONE_ICON_SIZE * OZONE_ICON_SIZE; i++)
   {
      uint32_t bits = p[i];
      if (bits && bits != 0xffffffffu)
      {
         bits -= (bits >> 1) & 0x55555555u;
         bits = (bits & 0x33333333u) + ((bits >> 2) & 0x33333333u);
         bits = ((bits + (bits >> 4)) & 0x0f0f0f0fu) * 0x01010101u;
         bits = ((((bits >> 24) * 255 + 16) >> 5) << 24);
      }
      p[i] = bits | 0x00ffffffu;
   }
}

#endif

#define OZ_BOX(x,y,w,h,r,e) ozone_icon_box(p,x,y,w,h,r,r,e)
#define OZ_DISC(x,y,r,e) OZ_BOX(x,y,r,r,r,e)
#define OZ_POLY(v,e) ozone_icon_polygon(p,v,sizeof(v)/sizeof((v)[0]),e)
#define OZ_CONTOUR(v,m,e) ozone_icon_contour(p,v,(ARRAY_SIZE(v)-1)/3,m,e)
