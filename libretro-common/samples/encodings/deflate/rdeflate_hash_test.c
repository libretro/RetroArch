/* The CRC32C match-finder hash in encodings/encoding_deflate.c, as a
 * build without SSE4.2 (-march=core2) reaches it at run time:
 * rd_hash_crc() must give what the CRC32C of the three-byte key does,
 * computed here bit by bit, for each value of each key byte and for
 * random keys.
 *
 * Check the final partial match word on all architectures, including
 * builds without the runtime hash. */

#include <stdio.h>
#include <stdlib.h>

#include "../../../encodings/encoding_deflate.c"

/* CRC32C (Castagnoli, reflected) of the 32-bit little-endian word @v,
 * from @crc, with no pre- or post-inversion: what the crc32 instruction
 * computes */
static uint32_t crc32c_word(uint32_t crc, uint32_t v)
{
   int i;
   crc ^= v;
   for (i = 0; i < 32; i++)
      crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1u)));
   return crc;
}

/* Exercise every tail alignment at the input limit. Bytes in the
 * reserved word may agree with the candidate or differ arbitrarily. */
static int test_match_end(void)
{
   struct rdeflate *s = (struct rdeflate*)rdeflate_new(6, 15);
   uint32_t len, i;
   int ok = 1;
   if (!s)
      return 0;
   s->nice = RD_MAX_MATCH;
   memset(s->win, 0x55, sizeof(s->win));
   for (len = RD_MIN_MATCH; len <= RD_MAX_MATCH && ok; len++)
   {
      uint32_t pos = RD_WIN_CAP - len;
      uint32_t dist = 0;
      int32_t first = (int32_t)pos - 512;
      for (i = len - 1; i <= len + 1; i++)
      {
         uint32_t got;
         uint32_t want = i < len ? i : len;
         if (want < RD_MIN_MATCH)
            want = 0;
         s->win[pos + i] ^= 1;
         got = rd_longest_match(s, pos, first, len, RD_MIN_MATCH - 1, &dist, 0);
         if (got != rd_longest_match(s, pos, first, len, RD_MIN_MATCH - 1, &dist, 1))
            ok = 0;
         s->win[pos + i] ^= 1;
         if (got != want || (got && dist != 512))
         {
            printf("FAIL: match length %u, mismatch %u, got %u\n",
                  (unsigned)len, (unsigned)i, (unsigned)got);
            ok = 0;
            break;
         }
      }
   }
   rdeflate_free(s);
   return ok;
}

int main(void)
{
#if defined(RD_CRC32_HASH_RUNTIME)
   uint32_t seed = 0x12345678u;
   unsigned i, fails = 0;

#endif
   if (!test_match_end())
      return 1;
#if defined(RD_CRC32_HASH_RUNTIME)
   if (!(cpu_features_get() & RETRO_SIMD_SSE42))
   {
      printf("rdeflate_hash: no SSE4.2 on this CPU, nothing to check\n");
      return 0;
   }

   for (i = 0; i < 200000; i++)
   {
      /* rd_key3() reads a whole word, as the window's 8-byte margin
       * lets it; the fourth byte is noise it has to mask off */
      uint8_t  p[4];
      uint32_t k, want, got;
      seed = seed * 1664525u + 1013904223u;
      p[0] = (uint8_t)(seed >> 8);
      p[1] = (uint8_t)(seed >> 16);
      p[2] = (uint8_t)(seed >> 24);
      p[3] = (uint8_t)seed;
      if (i < 256)
      {
         /* every value of each byte on its own */
         p[0] = (uint8_t)i;
         p[1] = p[2] = (uint8_t)(i * 7);
      }
      k    = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
      want = crc32c_word(0, k) & RD_HASH_MASK;
      got  = rd_hash_crc(p);
      if (got != want && fails++ < 5)
         printf("FAIL: key %02x %02x %02x hashes to %04x, CRC32C says %04x\n",
               p[0], p[1], p[2], (unsigned)got, (unsigned)want);
   }
   if (fails)
   {
      printf("rdeflate_hash: %u of 200000 keys wrong\n", fails);
      return 1;
   }
   printf("rdeflate_hash: 200000 keys hash as CRC32C\n");
#else
   printf("rdeflate_hash: no runtime CRC32 hash in this build, nothing to check\n");
#endif
   return 0;
}
