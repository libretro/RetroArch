/* start_code_find() against the definition: every string of up to nine
 * bytes of 0, 1, 2 and 3, from every offset, and long ones of noise. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/start_code.h>

static size_t plain(const uint8_t *data, size_t from, size_t len)
{
   for (; from + 3 <= len; from++)
      if (!data[from] && !data[from + 1] && data[from + 2] == 1)
         return from;
   return len;
}

int main(void)
{
   size_t len, from, i;
   unsigned n;
   for (len = 0; len <= 9; len++)
      for (n = 0; n < 1u << (2 * len); n++)
      {
         /* As long as it says, for a sanitizer to see a read past it */
         uint8_t *data = (uint8_t*)malloc(len ? len : 1);
         if (!data)
            return 1;
         for (i = 0; i < len; i++)
            data[i] = (uint8_t)((n >> (2 * i)) & 3);
         for (from = 0; from <= len; from++)
            if (start_code_find(data, from, len) != plain(data, from, len))
            {
               printf("FAIL: length %u, string %x, from %u\n",
                     (unsigned)len, n, (unsigned)from);
               return 1;
            }
         free(data);
      }
   for (n = 0; n < 2000; n++)
   {
      uint8_t data[700];
      for (i = 0; i < sizeof(data); i++)
         data[i] = rand() % 3 ? (uint8_t)(rand() >> 7) : 0;
      for (from = 0; from < sizeof(data); from += 3)
         if (start_code_find(data, from, sizeof(data))
               != plain(data, from, sizeof(data)))
         {
            printf("FAIL: noise %u, from %u\n", n, (unsigned)from);
            return 1;
         }
   }
   printf("[pass] start codes found where they are\n");
   return 0;
}
