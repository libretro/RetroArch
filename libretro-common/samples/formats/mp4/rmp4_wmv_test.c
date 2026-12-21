/* Offline WMV3-in-ASF regression. MIT license. */
#include <stdio.h>
#include <string.h>
#include "../../../formats/mp4/rmp4_wmv.h"

static int decode(rmp4_wmv *v, const uint8_t *payload, size_t n,
      const uint8_t **frame)
{
   uint8_t packet[64] = {0x82,0,0,8,0x5d,0,0,0,0,0,0,0,
                          1,1,0,0,0,0,8};
   rmp4_track t;
   memset(&t, 0, sizeof(t));
   t.asf_stream = 1;
   t.asf_packet_size = 27 + n;
   packet[19] = (uint8_t)n;
   memcpy(packet+27, payload, n);
   return rmp4_wmv_decode(v, &t, packet, 27+n, frame);
}

int main(void)
{
   static const uint8_t config[] = {0x4e,0xc1,0x12,1};
   /* One 16x16 I macroblock with a +1 DC differential on Y0,
    * followed by a P picture with a single Norm-2 skip bit. */
   static const uint8_t intra[] = {0,8,0x12,0xe0};
   static const uint8_t skip[]  = {0x24,0x54,0};
   /* Zero motion, Y0 coded with one positive residual at index zero. */
   static const uint8_t residual[] = {0x24,0x50,2,7,0xf0};
   static const uint8_t variable[] = {0x4e,0x39,0x1a,1};
   /* Mixed motion, one skipped 4-MV macroblock. */
   static const uint8_t mixed[] = {0x24,0x2a,0xa0,0};
   /* Positive DC on the top half, left half or top-left quarter of Y0. */
   static const uint8_t split[][6] = {
      {0x24,0x50,1,3,0x7f,0xf0},
      {0x24,0x50,1,3,0x5f,0xc0},
      {0x24,0x50,1,3,0x15,0xf8}
   };
   unsigned i, j;
   const uint8_t *frame;
   uint8_t saved[384];
   rmp4_wmv *v = rmp4_wmv_open(16, 16, config, sizeof(config));
   if (!v || decode(v, skip, sizeof(skip), &frame) != -1)
      return 1;
   if (decode(v, intra, sizeof(intra), &frame) != 1)
      return 2;
   for (i = 0; i < sizeof(saved); i++)
      if (frame[i] != (i < 256 ? 145 : 144))
         return 3;
   memcpy(saved, frame, sizeof(saved));
   if (decode(v, skip, sizeof(skip), &frame) != 1 ||
       memcmp(saved, frame, sizeof(saved)))
      return 4;
   if (decode(v, intra, sizeof(intra)-1, &frame) != -1 ||
       decode(v, skip, sizeof(skip), &frame) != -1 ||
       decode(v, intra, sizeof(intra), &frame) != 1 ||
       memcmp(saved, frame, sizeof(saved)))
      return 5;
   if (decode(v, residual, sizeof(residual), &frame) != 1)
      return 6;
   for (i = 0; i < sizeof(saved); i++)
      if (frame[i] != saved[i] + (i < 128 && (i % 16) < 8))
         return 7;
   rmp4_wmv_free(v);
   /* The visible height ends halfway through the last macroblock. */
   v = rmp4_wmv_open(16, 8, variable, sizeof(variable));
   if (!v || decode(v, intra, sizeof(intra), &frame) != 1)
      return 8;
   memcpy(saved, frame, sizeof(saved));
   if (decode(v, mixed, sizeof(mixed), &frame) != 1 ||
       memcmp(saved, frame, sizeof(saved)))
      return 9;
   for (j = 0; j < 3; j++)
   {
      if (decode(v, split[j], sizeof(split[j]), &frame) != 1)
         return 10;
      for (i = 0; i < sizeof(saved); i++)
      {
         if (i / 16 < (j == 1 ? 8 : 4) && i % 16 < (j == 0 ? 8 : 4))
            saved[i] += 2;
         if (frame[i] != saved[i])
            return 11;
      }
   }
   rmp4_wmv_free(v);
   puts("WMV3 I/P decoding and truncated picture recovery passed");
   return 0;
}
