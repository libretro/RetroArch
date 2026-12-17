/* Allocation failures must release owned input without reading a partial tree. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t allocation_count, failure_at, live_allocations, input_frees;
static void *owned_input;

static void *test_malloc(size_t size)
{
   void *p;
   if (++allocation_count == failure_at)
      return NULL;
   p = malloc(size);
   if (p)
   {
      ++live_allocations;
      memset(p, 0xa5, size);
   }
   return p;
}

static void *test_calloc(size_t count, size_t size)
{
   void *p;
   if (++allocation_count == failure_at)
      return NULL;
   p = calloc(count, size);
   if (p)
      ++live_allocations;
   return p;
}

static void *test_realloc(void *old, size_t size)
{
   void *p;
   int was_null = old == NULL;
   if (++allocation_count == failure_at)
      return NULL;
   p = realloc(old, size);
   if (p && was_null)
      ++live_allocations;
   return p;
}

static void test_free(void *p)
{
   if (p)
   {
      if (p == owned_input)
         ++input_frees;
      else
      {
         assert(live_allocations);
         --live_allocations;
      }
   }
   free(p);
}

#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define free test_free
#include "../../formats/xml/rxml.c"
#undef malloc
#undef calloc
#undef realloc
#undef free

static void exercise(size_t nth, int incremental, size_t padding)
{
   static const char short_xml[] =
      "<root a='x&amp;y'><child>one</child><child><![CDATA[two]]></child></root>";
   static const char start[] = "<root a='x&amp;y'>prefix&amp;";
   static const char end[] = "&#x21;</root>";
   size_t len = padding ? sizeof(start) - 1 + padding + sizeof(end) - 1
                        : sizeof(short_xml) - 1;
   char *xml;
   rxml_document_t *doc = NULL;
   rxml_parse_error_t error;
   rxml_parse_t *parse;
   int state;
   owned_input = xml = (char*)malloc(len + 1);
   assert(owned_input);
   if (!padding)
      memcpy(xml, short_xml, sizeof(short_xml));
   else
   {
      memcpy(xml, start, sizeof(start) - 1);
      memset(xml + sizeof(start) - 1, 'z', padding);
      memcpy(xml + sizeof(start) - 1 + padding, end, sizeof(end));
   }
   allocation_count = live_allocations = input_frees = 0;
   failure_at = nth;
   if (incremental)
   {
      parse = rxml_parse_begin_owned((char*)owned_input,
            len, RXML_OPT_STRICT_EOF);
      if (parse)
      {
         do { state = rxml_parse_step(parse, 3); } while (!state);
         doc = rxml_parse_end(parse);
      }
   }
   else
      doc = rxml_load_document_owned_opts((char*)owned_input,
            len, RXML_OPT_STRICT_EOF, &error);
   if (!nth)
   {
      assert(doc);
      assert(!strcmp(rxml_node_attrib(rxml_root_node(doc), "a"), "x&y"));
      assert(!strcmp(rxml_root_node(doc)->name, "root"));
      if (padding)
      {
         assert(!strncmp(rxml_root_node(doc)->data, "prefix&", 7));
         assert(strlen(rxml_root_node(doc)->data) == padding + 8);
         assert(rxml_root_node(doc)->data[padding + 7] == '!');
      }
      else
         assert(allocation_count == (size_t)(3 + incremental));
   }
   rxml_free_document(doc);
   assert(!live_allocations);
   assert(input_frees == 1);
}

int main(void)
{
   size_t nth;
   for (nth = 0; nth <= 32; ++nth)
   {
      exercise(nth, 0, 0);
      exercise(nth, 1, 0);
      exercise(nth, 0, 120);
      exercise(nth, 1, 120);
      exercise(nth, 0, 8192);
      exercise(nth, 1, 8192);
   }
   puts("rxml owned allocation failures: PASS");
   return 0;
}
