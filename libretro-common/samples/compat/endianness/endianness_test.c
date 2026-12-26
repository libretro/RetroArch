/* retro_endianness.h finds the byte order the host has, whether or not
 * the compiler has __BYTE_ORDER__, and its swaps are right. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "endianness_checks.h"

int endianness_checks_old(void);

int main(void)
{
   int fails = endianness_checks("this compiler");
   fails    += endianness_checks_old();
   return fails ? EXIT_FAILURE : EXIT_SUCCESS;
}
