/* FLV codec 2 (Sorenson Spark) picture prefix. */
#ifndef RSPARK_H
#define RSPARK_H
static int rspark_size(const uint8_t *p, size_t n, unsigned *w, unsigned *h)
{
   static const unsigned preset[][2] = {
      {352,288}, {176,144}, {128,96}, {320,240}, {160,120}
   };
   unsigned code;
   if (n < 6 || p[0] || p[1] || (p[2] & 0xf8) != 0x80)
      return 0;
   code = ((p[3] & 3) << 1) | (p[4] >> 7);
   if (code == 7) return 0;
   if (code == 0)
   {
      if (n < 8) return 0;
      *w = ((p[4] & 127) << 1) | (p[5] >> 7);
      *h = ((p[5] & 127) << 1) | (p[6] >> 7);
   }
   else if (code == 1)
   {
      if (n < 10) return 0;
      *w = ((p[4] & 127) << 9) | (p[5] << 1) | (p[6] >> 7);
      *h = ((p[6] & 127) << 9) | (p[7] << 1) | (p[8] >> 7);
   }
   else
   {
      *w = preset[code - 2][0];
      *h = preset[code - 2][1];
   }
   return *w && *h;
}
#endif
