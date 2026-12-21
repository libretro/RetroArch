/* Shared software pointer for MaterialUI, Ozone and XMB. */
#ifndef MENU_POINTER_H
#define MENU_POINTER_H

#include <stdint.h>

#define MENU_POINTER_SIZE 192

/* Keep the hotspot in the original 64-unit coordinate system.
 * Rasterise at 3x so large pointers retain a smooth outline. */
static void menu_pointer_layer(uint32_t *out, const double (*v)[2], int n,
                                  int white)
{
   int y, x, k, i, j, m;
   for (y = 90; y < 177; y++)
   {
      double area[60] = {0};
      /* All twelve subpixel samples lie strictly inside this row.
       * Keep only edges that can cross it, in original polygon order. */
      int active[12], count = 0, e;
      for (i = 0, j = n - 1; i < n; j = i++)
      {
         double a = v[i][1] * 3, b = v[j][1] * 3;
         if ((a > y || b > y) && (a < y + 1 || b < y + 1) && a != b)
            active[count++] = i;
      }
      if (!count)
         continue;
      for (k = 0; k < 12; k++)
      {
         double h = (y + (k + .5) / 12) / 3, edges[4];
         m = 0;
         for (e = 0; e < count; e++)
         {
            i = active[e];
            j = i ? i - 1 : n - 1;
            if ((v[i][1] > h) != (v[j][1] > h))
            {
               double p = v[i][0] +
                          (h - v[i][1]) * (v[j][0] - v[i][0]) / (v[j][1] - v[i][1]);
               int t = m++;
               p *= 3;
               while (t && edges[t - 1] > p)
               {
                  edges[t] = edges[t - 1];
                  t--;
               }
               edges[t] = p;
            }
         }
         for (i = 0; i < m; i += 2)
         {
            double left = edges[i], right = edges[i + 1];
            int end = (int)right;
            x = (int)left;
            if (x == end)
               area[x - 90] += right - left;
            else
            {
               /* Only the two ends of a span can be fractional. */
               area[x - 90] += x + 1 - left;
               for (x++; x < end; x++)
                  area[x - 90] += 1;
               area[end - 90] += right - end;
            }
         }
      }
      for (x = 90; x < 150; x++)
      {
         unsigned a = (unsigned)(area[x - 90] * 255 / 12 + .5);
         if (white)
         {
            /* Keep the interior pure white. Fade only on the outline
             * side of the fill boundary. */
            unsigned grey = a >= 128 ? 255 : a * 2;
            out[y * 192 + x] |= grey * 0x010101u;
         }
         else
            out[y * 192 + x] = a << 24;
      }
   }
}

static void menu_pointer_render(uint32_t *out)
{
   /* Parallel 45-degree edges and a constant-width stem. */
   static const double border[][2] = {{31, 31.6}, {31.65, 30.96}, {32.6, 31.2},
                                      {47.9, 46.5}, {47.7, 47.4}, {43.8, 49},
                                      {46.2, 54.8}, {45.8, 55.6}, {39, 58.4},
                                      {36.4, 52.1}, {31.8, 54}, {31, 53.5}};
   static const double fill[][2] = {{33, 33.83}, {45.5, 46.33}, {41.33, 48},
                                    {44, 54.33}, {40, 56}, {37.33, 49.67},
                                    {33, 51.5}};
   static const unsigned char weight[10] = {
      1, 3, 5, 7, 11, 15, 20, 24, 27, 30
   };
   int x, y, i;
   for (i = 0; i < 192 * 192; i++)
      out[i] = 0;
   menu_pointer_layer(out, border, 12, 0);
   menu_pointer_layer(out, fill, 7, 1);
   /* Blur alpha horizontally into one redundant greyscale channel.
    * Pair equal weights around the centre tap. Each pass has weight 256
    * and offsets the shadow by 9 texels. The last source column is 143,
    * so the last horizontal tap reaches column 161. */
   for (y = 90; y < 177; y++)
   {
      uint32_t *row = out + y * 192;
      int end = 144;
      /* Only nonempty spans and their 18-pixel tails need filtering. */
      x = 93;
      while (x < end && !row[x])
         x++;
      if (x == end)
         continue;
      while (!row[end - 1])
         end--;
      for (; x < end + 18; x++)
      {
         uint32_t *p = row + x;
         unsigned sum = weight[9] * (p[-9] >> 24);
         for (i = 0; i < 9; i++)
            sum += weight[i] * ((p[-i] >> 24) + (p[i - 18] >> 24));
         *p = (*p & 0xffffff00u) | ((sum + 128) >> 8);
      }
   }

   /* Work upwards to restore each row after its last use. Composite
    * a quarter-opacity black shadow behind the antialiased edge. */
   for (y = 191; y >= 90; y--)
      for (x = 93; x < 162; x++)
      {
         uint32_t *p = out + y * 192 + x;
         unsigned a = *p >> 24;
         unsigned sum = weight[9] * (p[-192 * 9] & 255);
         for (i = 0; i < 9; i++)
            sum += weight[i] * ((p[-192 * i] & 255) + (p[192 * (i - 18)] & 255));
         a += ((255 - a) * sum + 130560u) / 261120u;
         *p = (a << 24) | ((*p >> 8) & 255) * 0x010101u;
      }
}

#endif
