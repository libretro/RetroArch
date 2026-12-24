/* Single-symbol scanner for borrowed image and camera buffers. */
#include "rqr_internal.h"

#define QR_FINDERS 16

struct qr_frame
{
   const rqr_image_t *image;
   int step, threshold;
};

struct qr_finder
{
   double x, y, span;
   int votes;
};

struct qr_map
{
   const struct qr_frame *frame;
   int n;
   double x, y, ux, uy, vx, vy;
};

static double qr_abs(double x)
{
   return x < 0 ? -x : x;
}

static int qr_luma(const struct qr_frame *f, int x, int y)
{
   const rqr_image_t *im = f->image;
   const uint8_t *p = im->pixels + y*im->pitch + x*f->step;
   if (!f->step)
      return (p[x >> 3] & (128u >> (x & 7))) ? 255 : 0;
   if (f->step == 1)
      return *p;
   if (im->format == RQR_BGR24 || im->format == RQR_BGRA32)
      return (29*p[0] + 150*p[1] + 77*p[2]) >> 8;
   if (im->format == RQR_ARGB32)
      p++;
   return (77*p[0] + 150*p[1] + 29*p[2]) >> 8;
}

static int qr_frame_init(struct qr_frame *f, const rqr_image_t *im)
{
   static const int steps[] = {1, 3, 3, 4, 4, 4, 0};
   int lo = 255, hi = 0;
   unsigned x, y, dx, dy;
   size_t row;
   if (!im || !im->pixels || (unsigned)im->format > RQR_MONO1 ||
         im->width < 21 || im->height < 21 ||
         im->width > 65535 || im->height > 65535)
      return 0;
   f->image = im;
   f->step  = steps[im->format];
   row = f->step ? im->width * f->step : (im->width + 7) / 8;
   if (im->pitch < row || im->size < row ||
         (im->size-row)/im->pitch < im->height-1)
      return 0;

   /* Packed rows already have a fixed black/white threshold. */
   if (!f->step)
   {
      f->threshold = 127;
      return 1;
   }

   /* Bound threshold estimation on large camera frames. */
   dx = im->width/512 + 1;
   dy = im->height/512 + 1;
   for (y = 0; y < im->height; y += dy)
      for (x = 0; x < im->width; x += dx)
      {
         int l = qr_luma(f, x, y);
         if (l > hi)
            hi = l;
         if (l < lo)
            lo = l;
         if (lo == 0 && hi == 255)
         {
            f->threshold = 127;
            return 1;
         }
      }
   f->threshold = (lo+hi)/2;
   return hi-lo >= 24;
}

/* Return the total finder width for a dark/light 1:1:3:1:1 run. */
static int qr_ratio(const int *runs)
{
   int i, total = 0;
   for (i = 0; i < 5; i++)
      total += runs[i];
   for (i = 0; i < 5; i++)
   {
      int unit = i == 2 ? 3 : 1;
      int delta = 7*runs[i] - unit*total;
      if (!runs[i] || 2*delta > unit*total || -2*delta > unit*total)
         return 0;
   }
   return total;
}

/* Recenter on a perpendicular scan through the dark core. Coordinates
 * use pixel edges so a single-pixel module has its center at x + 0.5. */
static int qr_cross(const struct qr_frame *f, int x, int y, int vertical,
      int span, double *center)
{
   int runs[5] = {0};
   int limit = vertical ? (int)f->image->height : (int)f->image->width;
   int start = vertical ? y : x;
   int side, middle = 0, total;
   if (qr_luma(f, x, y) > f->threshold)
      return 0;
   for (side = -1; side <= 1; side += 2)
   {
      int at = start + (side > 0);
      int k;
      for (k = 0; k < 3; k++)
      {
         int *run = &runs[2 + k*side];
         while (at >= 0 && at < limit &&
               (qr_luma(f, vertical ? x : at, vertical ? at : y)
                <= f->threshold) == (k != 1))
         {
            if (++*run > span)
               return 0;
            at += side;
         }
         if (!k && side < 0)
            middle = at+1;
      }
   }
   total = qr_ratio(runs);
   if (total*2 < span || total > 2*span)
      return 0;
   *center = middle + runs[2]*0.5;
   return total;
}

static void qr_vote(struct qr_finder *list, int *count,
      double x, double y, double span)
{
   int i;
   for (i = 0; i < *count; i++)
   {
      struct qr_finder *p = list+i;
      if (qr_abs(x-p->x) < span/3 && qr_abs(y-p->y) < span/3)
      {
         p->votes++;
         p->x    += (x-p->x)/p->votes;
         p->y    += (y-p->y)/p->votes;
         p->span += (span-p->span)/p->votes;
         return;
      }
   }
   /* Dense payloads contain accidental crosses. Keep space for a
    * finder near the bottom of the frame even after the list fills. */
   if (*count == QR_FINDERS)
   {
      int j;
      i = -1;
      for (j = 0; j < *count; j++)
      {
         /* Leave crosses on adjacent scan lines time to accumulate. */
         if (qr_abs(list[j].y-y) < list[j].span/2)
            continue;
         if (i < 0 || list[j].votes < list[i].votes)
            i = j;
      }
      if (i < 0)
         return;
   }
   else
      (*count)++;
   list[i].x = x;
   list[i].y = y;
   list[i].span = span;
   list[i].votes = 1;
}

static int qr_find(const struct qr_frame *f, struct qr_finder *list)
{
   int y, count = 0;
   int width = (int)f->image->width;
   for (y = 0; y < (int)f->image->height; y += 2)
   {
      int runs[5] = {0};
      int x, dark = 0;
      for (x = 0; x <= width; x++)
      {
         int next = x < width && qr_luma(f, x, y) <= f->threshold;
         if (next != dark)
         {
            int span = dark && runs[0] ? qr_ratio(runs) : 0;
            if (span)
            {
               double cx = x-runs[4]-runs[3]-runs[2]*0.5;
               double cy;
               int h = qr_cross(f, (int)cx, y, 1, span, &cy);
               if (h)
               {
                  int w = qr_cross(f, (int)cx, (int)cy, 0, span, &cx);
                  if (w)
                     qr_vote(list, &count, cx, cy, (w+h)*0.5);
               }
            }
            runs[0] = runs[1];
            runs[1] = runs[2];
            runs[2] = runs[3];
            runs[3] = runs[4];
            runs[4] = 0;
            dark = next;
         }
         runs[4]++;
      }
   }
   return count;
}

static int qr_sample(const void *ctx, int pos)
{
   const struct qr_map *m = (const struct qr_map*)ctx;
   int u = pos%m->n - 3, v = pos/m->n - 3;
   double x = m->x + u*m->ux + v*m->vx;
   double y = m->y + u*m->uy + v*m->vy;
   if (x < 0 || y < 0 || x >= m->frame->image->width ||
         y >= m->frame->image->height)
      return 0;
   return qr_luma(m->frame, (int)x, (int)y) <= m->frame->threshold;
}

static int qr_timing(const struct qr_map *m)
{
   int i, bad = 0;
   for (i = 8; i < m->n-8; i++)
   {
      bad += qr_sample(m, 6*m->n+i) != !(i%2);
      bad += qr_sample(m, i*m->n+6) != !(i%2);
   }
   return bad <= (m->n-16)/2;
}

/* A horizontal scan through a rotated square crosses a longer chord.
 * Project each arm onto its dominant axis to undo that enlargement. */
static double qr_arm(double x, double y)
{
   double a = qr_abs(x), b = qr_abs(y);
   return (x*x+y*y)/(a > b ? a : b);
}

static bool qr_try(const struct qr_frame *f, const struct qr_finder *a,
      const struct qr_finder *b, const struct qr_finder *c, rqr_result_t *out)
{
   static const int adjust[] = {0, -1, 1, -2, 2};
   struct qr_map map;
   struct rqr_source src;
   double ux = b->x-a->x, uy = b->y-a->y;
   double vx = c->x-a->x, vy = c->y-a->y;
   double area = ux*vy-uy*vx;
   double uu = ux*ux+uy*uy, vv = vx*vx+vy*vy;
   double span = (a->span+b->span+c->span)/3;
   double modules;
   int i, version;
   if (area <= 0 || qr_abs(ux*vx+uy*vy) > area*0.25 ||
         uu > 2*vv || vv > 2*uu || uu < span*span || vv < span*span)
      return false;
   modules = (qr_arm(ux, uy)+qr_arm(vx, vy))*3.5/span;
   version = (int)((modules-10)/4 + 0.5);
   map.frame = f;
   map.x = a->x;
   map.y = a->y;
   src.read = qr_sample;
   src.ctx = &map;
   for (i = 0; i < 5; i++)
   {
      int v = version + adjust[i];
      if (v < 1 || v > 40)
         continue;
      map.n = 17 + 4*v;
      map.ux = ux/(map.n-7);
      map.uy = uy/(map.n-7);
      map.vx = vx/(map.n-7);
      map.vy = vy/(map.n-7);
      if (qr_timing(&map) && rqr_decode_source(&src, map.n, out))
         return true;
   }
   return false;
}

bool rqr_scan(const rqr_image_t *image, rqr_result_t *result)
{
   struct qr_frame frame;
   struct qr_finder list[QR_FINDERS];
   int count, i, j, k;
   if (!result)
      return false;
   result->length = 0;
   if (!qr_frame_init(&frame, image))
      return false;
   count = qr_find(&frame, list);
   for (i = 0; i < count; i++)
      for (j = 0; j < count; j++)
         for (k = 0; k < count; k++)
            if (i != j && i != k && j != k &&
                  qr_try(&frame, list+i, list+j, list+k, result))
               return true;
   return false;
}
