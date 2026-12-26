/* What retro_endianness.h says of the host's byte order, against memory.
 * Included after whatever a file does to the compiler's macros. */

#include <retro_endianness.h>

static int endianness_checks(const char *name)
{
   static const uint8_t bytes[8] = {
      0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef };
   const uint32_t hi = 0x01234567u;
   const uint32_t lo = 0x89abcdefu;
   uint64_t whole    = ((uint64_t)hi << 32) | lo;
   uint64_t turned   = ((uint64_t)0xefcdab89u << 32) | 0x67452301u;
   uint16_t v16;
   uint32_t v32;
   uint64_t v64;
   int big;
   int fails         = 0;

   memcpy(&v16, bytes, sizeof(v16));
   memcpy(&v32, bytes, sizeof(v32));
   memcpy(&v64, bytes, sizeof(v64));
   big = (v32 == hi);

#define ENDIAN_CHECK(cond) \
   do { \
      if (!(cond)) \
      { \
         printf("[FAILED] %s: %s\n", name, #cond); \
         fails++; \
      } \
   } while (0)

   ENDIAN_CHECK(is_little_endian() == !big);
   ENDIAN_CHECK(RETRO_IS_BIG_ENDIAN == big);
#ifdef MSB_FIRST
   ENDIAN_CHECK(big);
#else
   ENDIAN_CHECK(!big);
#endif
#ifdef LSB_FIRST
   ENDIAN_CHECK(!big);
#endif

   ENDIAN_CHECK(SWAP16(0x0123) == 0x2301);
   ENDIAN_CHECK(SWAP32(hi) == 0x67452301u);
   ENDIAN_CHECK(SWAP64(whole) == turned);

   ENDIAN_CHECK(retro_be_to_cpu16(v16) == 0x0123);
   ENDIAN_CHECK(retro_be_to_cpu32(v32) == hi);
   ENDIAN_CHECK(retro_be_to_cpu64(v64) == whole);
   ENDIAN_CHECK(retro_le_to_cpu16(v16) == 0x2301);
   ENDIAN_CHECK(retro_le_to_cpu32(v32) == 0x67452301u);
   ENDIAN_CHECK(retro_le_to_cpu64(v64) == turned);

   if (!fails)
      printf("[SUCCESS] %s: %s-endian\n", name, big ? "big" : "little");
   return fails;
}
