/* rjson_open_buffer must return NULL when its one allocation fails,
 * without first computing an address from the NULL result. */
#include <stdio.h>
#include <stdlib.h>

static int fail_next_malloc;
static size_t last_size;

static void *test_malloc(size_t size)
{
   if (fail_next_malloc)
   {
      fail_next_malloc = 0;
      return NULL;
   }
   last_size = size;
   return malloc(size);
}

#define malloc test_malloc
#include "../../formats/json/rjson.c"
#undef malloc

static int test_input_storage(void)
{
   char input[515];
   const char *cursor[2];
   rjson_t *json;
   size_t lent_size;
   int ok;

   /* The closing quote falls in the next block for both refill sizes. */
   memset(input, 'x', sizeof(input));
   input[0] = input[sizeof(input) - 1] = '"';
   json = rjson_open_buffer(input, sizeof(input));
   if (!json)
      return 0;
   ok = rjson_next(json) == RJSON_STRING && rjson_next(json) == RJSON_DONE;
   rjson_free(json);
   if (!ok)
      return 0;

   cursor[0] = input;
   cursor[1] = input + sizeof(input);
   json = rjson_open_user(_rjson_buffer_io, cursor, 16);
   if (!json)
      return 0;
   ok = rjson_next(json) == RJSON_STRING && rjson_next(json) == RJSON_DONE;
   rjson_free(json);
   if (!ok)
      return 0;

   json = rjson_open_lent(input, sizeof(input));
   if (!json)
      return 0;
   lent_size = last_size;
   ok = !json->input_buf && rjson_next(json) == RJSON_STRING
         && rjson_next(json) == RJSON_DONE;
   rjson_free(json);
   return ok && lent_size == sizeof(rjson_t);
}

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

   if (!test_input_storage())
      return 1;
   puts("rjson_oom_test: ok");
   return 0;
}
