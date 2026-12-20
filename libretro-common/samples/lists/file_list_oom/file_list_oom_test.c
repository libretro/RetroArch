/* Allocation failures must not publish entries or move existing ones. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned calls, fail_at, live;

static char *test_strdup(const char *s)
{
   size_t len;
   char *p;
   if (++calls == fail_at)
      return NULL;
   len = strlen(s) + 1;
   p = (char*)malloc(len);
   assert(p);
   memcpy(p, s, len);
   live++;
   return p;
}

static void *test_calloc(size_t count, size_t size)
{
   void *result;
   if (++calls == fail_at)
      return NULL;
   result = calloc(count, size);
   assert(result);
   live++;
   return result;
}

static void *test_malloc(size_t size)
{
   void *result;
   if (++calls == fail_at)
      return NULL;
   result = malloc(size);
   assert(result);
   live++;
   return result;
}

static void *test_realloc(void *p, size_t size)
{
   void *result;
   if (++calls == fail_at)
      return NULL;
   result = realloc(p, size);
   assert(result);
   if (!p)
      live++;
   return result;
}

static void test_free(void *p)
{
   if (p)
   {
      assert(live);
      live--;
   }
   free(p);
}

#define calloc test_calloc
#define malloc test_malloc
#define strdup test_strdup
#define realloc test_realloc
#define free test_free
#include "../../../lists/file_list.c"
#undef calloc
#undef malloc
#undef strdup
#undef realloc
#undef free

int main(void)
{
   unsigned fault, insert;
   for (insert = 0; insert < 2; insert++)
      for (fault = 1; fault <= 3; fault++)
      {
         file_list_t list;
         memset(&list, 0, sizeof(list));
         fail_at = 0;
         assert(file_list_append(&list, "original", "label", 0, 0, 0));
         calls = 0;
         fail_at = fault;
         if (insert)
            assert(!file_list_insert(&list, "new", "new label", 0, 0, 0, 0));
         else
            assert(!file_list_append(&list, "new", "new label", 0, 0, 0));
         fail_at = 0;
         assert(list.size == 1);
         assert(!strcmp(list.list[0].path, "original"));
         assert(!strcmp(list.list[0].label, "label"));
         assert(file_list_insert(&list, "retry", "ok", 0, 0, 0, 0));
         assert(list.size == 2);
         assert(!strcmp(list.list[1].path, "original"));
         assert(!file_list_insert(&list, "invalid", "index", 0, 0, 0, list.size + 1));
         file_list_deinitialize_internal(&list);
         assert(!live);
      }
   {
      file_list_t list;
      memset(&list, 0, sizeof(list));
      calls = 0;
      fail_at = 1;
      assert(!file_list_reserve(&list, 4));
      assert(!list.list && !list.capacity && !list.size && !live);
      fail_at = 0;
      calls = 0;
      assert(file_list_reserve(&list, 4));
      assert(calls == 1);
      assert(file_list_reserve(&list, 4));
      assert(calls == 1);
      assert(file_list_append(&list, "", "", 0, 0, 0));
      assert(file_list_append(&list, NULL, NULL, 0, 0, 0));
      assert(calls == 1);
      assert(list.list[0].path && !*list.list[0].path);
      assert(!list.list[1].path);
      file_list_deinitialize_internal(&list);
      assert(!live);
   }
   {
      file_list_t list;
      memset(&list, 0, sizeof(list));
      assert(file_list_reserve(&list, 2));
      calls = 0;
      fail_at = 1;
      assert(!file_list_set_strings(&list, 4096));
      assert(!list.strings);
      fail_at = 0;
      assert(file_list_set_strings(&list, 4096));
      /* A failed first block falls back to one separately owned name. */
      calls = 0;
      fail_at = 1;
      assert(file_list_append(&list, "fallback", "", 0, 0, 0));
      assert(!file_list_strings_has(list.strings, list.list[0].path));
      assert(!strcmp(list.list[0].path, "fallback"));
      fail_at = 0;
      assert(file_list_append(&list, "pooled", "", 0, 0, 0));
      assert(file_list_strings_has(list.strings, list.list[1].path));
      file_list_clear(&list);
      file_list_deinitialize(&list);
      assert(!live);
   }
   {
      file_list_t list;
      char *text;
      memset(&list, 0, sizeof(list));
      assert(file_list_append(&list, "", "", 0, 0, 0));
      text = file_list_alloc_alt(&list, 0, 3);
      assert(text && !text[3]);
      memcpy(text, "old", 3);
      calls = 0;
      fail_at = 1;
      assert(!file_list_alloc_alt(&list, 0, 5));
      assert(!file_list_alloc_alt(&list, 0, (size_t)-1));
      assert(!file_list_alloc_alt(&list, 1, 3));
      assert(!strcmp(list.list[0].alt, "old"));
      fail_at = 0;
      assert(file_list_set_strings(&list, 4096));
      calls = 0;
      fail_at = 1;
      text = file_list_alloc_alt(&list, 0, 8);
      assert(text && !text[8] && !file_list_strings_has(list.strings, text));
      fail_at = 0;
      text = file_list_alloc_alt(&list, 0, 8);
      assert(text && !text[8] && file_list_strings_has(list.strings, text));
      calls = 0;
      text = file_list_alloc_alt(&list, 0, 0);
      assert(text && !*text && !calls);
      file_list_deinitialize(&list);
      assert(!live);
   }
   puts("PASS: append/insert rollback, retry, empty strings, reserve reuse, string store fallback");
   return 0;
}
