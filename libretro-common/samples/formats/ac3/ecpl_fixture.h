/* Synthetic Annex E stereo frames, created from the published syntax.
 * No third-party media. High SNR offsets select the 16-bit quantizer;
 * the table test independently verifies that allocation. Multiples of 32
 * keep the equivalent ordinary-coupling oracle exact even in FFmpeg
 * versions that round coupling products to 24-bit fixed point. */
#ifndef RAC3_ECPL_FIXTURE_H
#define RAC3_ECPL_FIXTURE_H
#define ECPL_TEST_BYTES 2048
static void ecpl_test_put(uint8_t *frame, unsigned *bit, unsigned value, unsigned count)
{
   while (count--)
   {
      frame[*bit / 8] |= (uint8_t)(((value >> count) & 1u) << (7 - *bit % 8));
      (*bit)++;
   }
}
static void ecpl_test_packet(uint8_t *frame, unsigned block_code, unsigned seed,
      unsigned reserved, unsigned mode, unsigned amplitude, unsigned dither)
{
   static const unsigned blocks[4] = {1,2,3,6};
   unsigned bit = 0, blk, band, group, ch, bin, crc = 0, i;
   unsigned start = mode == 2 ? 13 : mode == 3 ? 25 : 37;
   unsigned bands = mode == 2 ? 7 : mode == 3 ? 5 : 3;
   memset(frame, 0, ECPL_TEST_BYTES);
#define ECPL_TEST_P(v,n) ecpl_test_put(frame, &bit, (v), (n))
   ECPL_TEST_P(0x0b77,16); ECPL_TEST_P(0,2); ECPL_TEST_P(0,3);
   ECPL_TEST_P(ECPL_TEST_BYTES/2-1,11);
   ECPL_TEST_P(0,2); ECPL_TEST_P(block_code,2); ECPL_TEST_P(2,3);
   ECPL_TEST_P(0,1); ECPL_TEST_P(16,5); ECPL_TEST_P(31,5); ECPL_TEST_P(0,1);
   ECPL_TEST_P(0,1); ECPL_TEST_P(0,1); /* mixing/informational metadata */
   if (block_code != 3) ECPL_TEST_P(0,1); /* convsync */
   ECPL_TEST_P(0,1); /* addbsi */
   if (block_code == 3) { ECPL_TEST_P(1,1); ECPL_TEST_P(0,1); } /* expstre/AHT */
   ECPL_TEST_P(0,2); /* frame SNR offsets */
   ECPL_TEST_P(0,1); ECPL_TEST_P(0,1); ECPL_TEST_P(1,1); /* transproc/blksw/dither syntax */
   ECPL_TEST_P(0,1); ECPL_TEST_P(0,1); ECPL_TEST_P(0,1); ECPL_TEST_P(0,1); ECPL_TEST_P(0,1);
   ECPL_TEST_P(1,1); /* coupling in block zero; later strategies reuse */
   for (blk = 1; blk < blocks[block_code]; blk++) ECPL_TEST_P(0,1);
   for (blk = 0; blk < blocks[block_code]; blk++)
      for (ch = 0; ch < 3; ch++) ECPL_TEST_P(blk ? 0 : 1,2);
   if (block_code != 3) ECPL_TEST_P(0,1); /* converter exponents */
   else { ECPL_TEST_P(0,5); ECPL_TEST_P(0,5); }
   ECPL_TEST_P(dither ? 0 : 63,6); ECPL_TEST_P(dither ? 0 : 15,4);
   if (block_code) ECPL_TEST_P(0,1); /* block start info */
   for (blk = 0; blk < blocks[block_code]; blk++)
   {
      ECPL_TEST_P(dither,1); ECPL_TEST_P(dither,1); ECPL_TEST_P(0,1); /* dither[2]/dynrng */
      if (blk) ECPL_TEST_P(0,1); /* reuse SPX strategy */
      else ECPL_TEST_P(0,1); /* no SPX */
      if (!blk)
      {
         ECPL_TEST_P(mode ? 1 : 0,1);
         if (!mode) ECPL_TEST_P(0,1); /* ordinary phase flags disabled */
         ECPL_TEST_P(mode == 1 ? 2 : mode == 3 ? 1 : 0,4); ECPL_TEST_P(0,4);
         ECPL_TEST_P(0,1); /* default banding */
      }
      if (mode) ECPL_TEST_P(reserved & 1,1);
      for (ch = 0; ch < 2; ch++)
      {
         if (blk) ECPL_TEST_P(0,1);
         if (mode && ch && blk) ECPL_TEST_P(0,1);
         if (!blk)
         {
            if (!mode) ECPL_TEST_P(0,2); /* master coupling coordinate */
            for (band = 0; band < bands; band++)
            {
               if (mode) ECPL_TEST_P(amplitude,5);
               else
               {
                  static const unsigned mantissa[4] = {27,23,19,16};
                  unsigned e = amplitude == 31 ? 15 : amplitude == 0 ? 2 : 3 + (amplitude-1)/4;
                  unsigned m = amplitude == 31 || amplitude == 0 ? 0 : mantissa[(amplitude-1)%4] - 16;
                  ECPL_TEST_P(e,4); ECPL_TEST_P(m,4);
               }
            }
            if (mode && ch) for (band = 0; band < bands; band++) ECPL_TEST_P(reserved * 31 + band,9);
         }
         if (mode && ch) ECPL_TEST_P(reserved & 1,1);
      }
      if (!blk) for (band = 0; band < (start == 37 ? 2u : start == 25 ? 1u : 0u); band++) ECPL_TEST_P(0,1);
      if (blk) ECPL_TEST_P(0,1); /* rematrix strategy reuse */
      if (!blk)
      {
         ECPL_TEST_P(dither ? 4 : 0,4);
         for (group = 0; group < (73-start)/3; group++) ECPL_TEST_P(62,7);
         for (ch = 0; ch < 2; ch++)
         {
            ECPL_TEST_P(dither ? 8 : 0,4);
            for (group = 0; group < (start-1)/3; group++) ECPL_TEST_P(62,7);
            ECPL_TEST_P(0,2);
         }
      }
      ECPL_TEST_P(0,1); /* converter SNR */
      if (blk) ECPL_TEST_P(0,1); /* coupling leak reuse */
      else { ECPL_TEST_P(0,3); ECPL_TEST_P(0,3); }
      if (!dither) for (ch = 0; ch < 2; ch++)
      {
         for (bin = 0; bin < start; bin++) ECPL_TEST_P(0,16);
         if (!ch) for (bin = start; bin < 73; bin++)
         {
            int value = ((int)((bin * 13 + seed * 17 + blk * 7) % 61) - 30) * 32;
            ECPL_TEST_P((unsigned)value & 65535,16);
         }
      }
   }
#undef ECPL_TEST_P
   for (i = 2; i < ECPL_TEST_BYTES-2; i++)
   {
      crc ^= (unsigned)frame[i] << 8;
      for (bit = 0; bit < 8; bit++) crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x8005 : 0)) & 65535;
   }
   frame[ECPL_TEST_BYTES-2] = (uint8_t)(crc >> 8);
   frame[ECPL_TEST_BYTES-1] = (uint8_t)crc;
}
#endif
