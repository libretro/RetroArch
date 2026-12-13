/* rjson_open_buffer must return NULL when its one allocation fails,
 * without first computing an address from the NULL result. */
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
   enum rjson_type type;

   fail_next_malloc = 1;
   json             = rjson_open_buffer(text, sizeof(text) - 1);
   if (json)
   {
      fprintf(stderr, "rjson_oom_test: open succeeded without memory\n");
      return 1;
   }

   if (!(json = rjson_open_buffer(text, sizeof(text) - 1)))
   {
      fprintf(stderr, "rjson_oom_test: open failed\n");
      return 1;
   }
   type = rjson_next(json);
   rjson_free(json);
   if (type != RJSON_OBJECT)
   {
      fprintf(stderr, "rjson_oom_test: expected an object\n");
      return 1;
   }

   puts("rjson_oom_test: ok");
   return 0;
}
