/* rjson_open_buffer must return NULL when its one allocation fails,
 * without first computing an address from the NULL result. */
#include <stdio.h>
#include <stdlib.h>

static int fail_next_allocation;
static size_t last_size, allocations;

static void *test_malloc(size_t size)
{
   if (fail_next_allocation)
   {
      fail_next_allocation = 0;
      return NULL;
   }
   allocations++;
   last_size = size;
   return malloc(size);
}

static void *test_realloc(void *ptr, size_t size)
{
   if (fail_next_allocation)
   {
      fail_next_allocation = 0;
      return NULL;
   }
   allocations++;
   return realloc(ptr, size);
}

#define realloc test_realloc
#define malloc test_malloc
#include "../../formats/json/rjson.c"
#undef malloc
#undef realloc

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

static int test_lent_escapes(void)
{
   char input[8192];
   rjson_t *json;
   char *value;
   size_t before, len;
   int ok;
   memset(input, 'x', sizeof(input));
   input[0] = input[sizeof(input) - 1] = '"';
   input[1024] = '\\';
   input[1025] = 'n';
   json = rjson_open_lent(input, sizeof(input));
   if (!json)
      return 0;
   before = allocations;
   ok = rjson_next(json) == RJSON_STRING;
   value = ok ? rjson_get_lent_string(json, &len) : NULL;
   ok = value == input + 1 && len == sizeof(input) - 3
         && rjson_next(json) == RJSON_DONE && before == allocations;
   rjson_free(json);
   return ok && value[1023] == '\n' && value[len - 1] == 'x' && !value[len];
}

static int test_formatted_growth(void)
{
   char input[4097];
   const char *out;
   int len, ok;
   size_t before;
   rjsonwriter_t *w = rjsonwriter_open_memory();
   if (!w)
      return 0;
   memset(input, 'x', sizeof(input) - 1);
   input[sizeof(input) - 1] = 0;
   rjsonwriter_raw(w, "prefix", 6);
   before = allocations;
   rjsonwriter_rawf(w, "%s", input);
   out = rjsonwriter_get_memory_buffer(w, &len);
   ok = allocations == before + 1 && out && len == 4102
         && !memcmp(out, "prefix", 6) && !strcmp(out + 6, input);
   rjsonwriter_rawf(w, "%s", input);
   out = rjsonwriter_get_memory_buffer(w, &len);
   ok = ok && allocations == before + 2 && out && len == 8198 && !memcmp(out + 6, input, 4096)
         && !strcmp(out + 4102, input);
   fail_next_allocation = 1;
   rjsonwriter_rawf(w, "%s", input);
   if (rjsonwriter_free(w) || fail_next_allocation || !ok)
      return 0;

   w = rjsonwriter_open_memory();
   if (!w)
      return 0;
   rjsonwriter_raw(w, input, 1024);
   fail_next_allocation = 1;
   rjsonwriter_rawf(w, "%s", input);
   ok = !fail_next_allocation && *rjsonwriter_get_error(w);
   return !rjsonwriter_free(w) && ok;
}

int main(void)
{
   static const char text[] = "{\"a\":1}";
   rjson_t *json;
   enum rjson_type type;

   fail_next_allocation = 1;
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

   if (!test_input_storage() || !test_lent_escapes() || !test_formatted_growth())
      return 1;
   puts("rjson_oom_test: ok");
   return 0;
}
