/* Shared software pointer for MaterialUI and Ozone. */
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
      for (k = 0; k < 12; k++)
      {
         double h = (y + (k + .5) / 12) / 3, edges[4];
         m = 0;
         for (i = 0, j = n - 1; i < n; j = i++)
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
         for (i = 0; i < m; i += 2)
            for (x = (int)edges[i]; x < edges[i + 1]; x++)
               area[x - 90] += (edges[i + 1] < x + 1 ? edges[i + 1] : x + 1) -
                               (edges[i] > x ? edges[i] : x);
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
   static const unsigned char weight[19] = {
      1, 3, 5, 7, 11, 15, 20, 24, 27, 30, 27, 24, 20, 15, 11, 7, 5, 3, 1
   };
   int x, y, i;
   for (i = 0; i < 192 * 192; i++)
      out[i] = 0;
   menu_pointer_layer(out, border, 12, 0);
   menu_pointer_layer(out, fill, 7, 1);
   /* Blur alpha horizontally into one redundant greyscale channel.
    * Each pass has weight 256 and offsets the shadow by 9 texels. */
   for (y = 90; y < 177; y++)
      for (x = 93; x < 165; x++)
      {
         uint32_t *p = out + y * 192 + x;
         unsigned sum = 0;
         for (i = 0; i < 19; i++)
            sum += weight[i] * (p[-i] >> 24);
         *p = (*p & 0xffffff00u) | ((sum + 128) >> 8);
      }

   /* Work upwards to restore each row after its last use. Composite
    * a quarter-opacity black shadow behind the antialiased edge. */
   for (y = 191; y >= 90; y--)
      for (x = 93; x < 165; x++)
      {
         uint32_t *p = out + y * 192 + x;
         unsigned a = *p >> 24;
         if (a < 255)
         {
            unsigned sum = 0;
            for (i = 0; i < 19; i++)
               sum += weight[i] * (p[-192 * i] & 255);
            a += ((255 - a) * sum + 130560u) / 261120u;
         }
         *p = (a << 24) | ((*p >> 8) & 255) * 0x010101u;
      }
}

#endif
