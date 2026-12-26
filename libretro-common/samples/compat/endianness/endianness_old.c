/* The checks with a compiler as GCC was before 4.3: without
 * __BYTE_ORDER__ and the two names it is compared with, which came with
 * 4.6, and without __builtin_bswap64. System headers go first, as they
 * are written for the real one. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>

#undef __BYTE_ORDER__
#undef __ORDER_BIG_ENDIAN__
#undef __ORDER_LITTLE_ENDIAN__
#undef __ORDER_PDP_ENDIAN__
#undef __clang__
#ifdef __GNUC__
#undef __GNUC__
#undef __GNUC_MINOR__
#define __GNUC__ 4
#define __GNUC_MINOR__ 0
#endif

#include "endianness_checks.h"

int endianness_checks_old(void)
{
   return endianness_checks("before GCC 4.3");
}
