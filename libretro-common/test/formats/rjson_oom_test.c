/* rjson_open_buffer must return NULL when its one allocation fails,
 * without first computing an address from the NULL result. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static int fail_next_malloc;

static void *test_malloc(size_t size)
{
   if (fail_next_malloc)
   {
      fail_next_malloc = 0;
      return NULL;
   }
   return malloc(size);
}

#define malloc test_malloc
#include "../../formats/json/rjson.c"
#undef malloc

int main(void)
{
   static const char text[] = "{\"a\":1}";
   rjson_t *json;

   fail_next_malloc = 1;
   assert(rjson_open_buffer(text, sizeof(text) - 1) == NULL);

   json = rjson_open_buffer(text, sizeof(text) - 1);
   assert(json);
   assert(rjson_next(json) == RJSON_OBJECT);
   rjson_free(json);

   puts("rjson_oom_test: ok");
   return 0;
}
