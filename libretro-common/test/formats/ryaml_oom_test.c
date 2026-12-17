/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/* YAML allocation failures, source borrowing and private size boundaries. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t allocation_count, failure_at, live_allocations;

static void *test_malloc(size_t size)
{
   void *p;
   if (++allocation_count == failure_at)
      return NULL;
   if (size > 1024 * 1024)
      return NULL;
   p = malloc(size);
   if (p)
      ++live_allocations;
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
   if (size > 1024 * 1024)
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
      assert(live_allocations);
      --live_allocations;
   }
   free(p);
}

#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define free test_free
#include "../../formats/yaml/ryaml.c"
#undef malloc
#undef calloc
#undef realloc
#undef free


static void test_allocations(void)
{
   char *doc = (char*)malloc(200000), *p;
   ryaml_t *y;
   size_t total, nth, len;
   const char *value;
   int i, j, node;
   assert(doc);
   p = doc;
   p += sprintf(p, "plain: shared\nquoted: \"shared\"\nblock: |-\n  one\n  two\n");
   for (i = 0; i < 600; i++)
      p += sprintf(p, "k%d: v\n", i);
   for (i = 0; i < 40; i++)
      p += sprintf(p, "a%d: &x%d \"line\\n\"\nb%d: *x%d\n", i, i, i, i);
   p += sprintf(p, "early: *x0\n");
   for (i = 0; i < 2; i++)
   {
      p += sprintf(p, "long%d: \"\\n", i);
      memset(p, 'x', 70000);
      p += 70000;
      p += sprintf(p, "\"\n");
   }
   for (i = 0; i < 40; i++)
   {
      for (j = 0; j < i * 2; j++)
         *p++ = ' ';
      p += sprintf(p, "nest:\n");
   }
   for (j = 0; j < 80; j++)
      *p++ = ' ';
   p += sprintf(p, "leaf: yes\n");
   p += sprintf(p, "after: done\n");
   assert(p - doc < 200000);
   allocation_count = 0;
   y = ryaml_parse(doc, (size_t)(p - doc));
   assert(y);
   total = allocation_count;
   /* Resolve an original anchor after growth and unwind to the root. */
   assert(ryaml_val_equals(y, ryaml_find_child(y, ryaml_root(y), "early"), "line\n"));
   assert(ryaml_val_equals(y, ryaml_find_child(y, ryaml_root(y), "after"), "done"));
   node = ryaml_find_child(y, ryaml_root(y), "plain");
   value = ryaml_val(y, node, &len);
   assert(len == 6 && value == strstr(doc, "shared"));
   node = ryaml_find_child(y, ryaml_root(y), "quoted");
   value = ryaml_val(y, node, &len);
   assert(len == 6 && value == strstr(doc, "\"shared\"") + 1);
   node = ryaml_find_child(y, ryaml_root(y), "long0");
   value = ryaml_val(y, node, &len);
   assert(value && len == 70001 && value[0] == '\n' && value[70000] == 'x');
   assert((uintptr_t)value - (uintptr_t)doc >= (size_t)(p - doc));
   ryaml_free(y);
   assert(!live_allocations);
   for (nth = 1; nth <= total; nth++)
   {
      allocation_count = 0;
      failure_at = nth;
      y = ryaml_parse(doc, (size_t)(p - doc));
      assert(!y);
      assert(!live_allocations);
   }
   failure_at = 0;
   free(doc);
   printf("ryaml: %lu allocation failures cleaned up\n", (unsigned long)total);
}

static void test_limits(void)
{
   ryaml_t y;
   struct ryaml_parser ps;
   size_t before = allocation_count;
   size_t line = 123, column = 456;
   const char anchor[] = "&a";
   memset(&y, 0, sizeof(y));
   memset(&ps, 0, sizeof(ps));
   ps.y = &y;
   ps.doc = anchor;
   assert(!ryaml_parse_ex(anchor, (size_t)-1, &line, &column));
   assert(line == 123 && column == 456 && allocation_count == before);
   if ((size_t)-1 > UINT32_MAX)
      assert(!ryaml_parse(anchor, (size_t)UINT32_MAX + 1));
   assert(!ryaml_parse(anchor, (size_t)INT32_MAX + 1));
   assert(!ryaml_parse(anchor, (size_t)PTRDIFF_MAX + 1));
   assert(allocation_count == before);
   assert(!ryaml_arena_alloc(&y, (size_t)-1));
   assert(!y.chunks && allocation_count == before);

   y.count = y.cap = INT32_MAX;
   assert(ryaml_node_new(&ps, RYAML_NONE, RYAML_TYPE_SCALAR, anchor) == RYAML_NONE);
   assert(ps.err && allocation_count == before && y.count == INT32_MAX);
   ps.err = 0;
   y.count = y.cap = (size_t)-1 / sizeof(struct ryaml_node) / 2 + 1;
   assert(ryaml_node_new(&ps, RYAML_NONE, RYAML_TYPE_SCALAR, anchor) == RYAML_NONE);
   assert(ps.err && allocation_count == before);

   ps.err = 0;
   ps.stk_cap = INT_MAX / 2 + 1;
   ps.sp = ps.stk_cap - 1;
   assert(!ryaml_push(&ps, 0, 0));
   assert(ps.err && allocation_count == before);
   if ((size_t)-1 / sizeof(struct ryaml_frame) / 2 < INT_MAX / 2)
   {
      ps.err = 0;
      ps.stk_cap = (int)((size_t)-1 / sizeof(struct ryaml_frame) / 2 + 1);
      ps.sp = ps.stk_cap - 1;
      assert(!ryaml_push(&ps, 0, 0));
      assert(ps.err && allocation_count == before);
   }

   ps.err = 0;
   ps.anc_count = ps.anc_cap = INT_MAX / 2 + 1;
   assert(!ryaml_anchor(&ps, 0, anchor, anchor + 2));
   assert(ps.err && allocation_count == before);
   if ((size_t)-1 / sizeof(struct ryaml_anchor) / 2 < INT_MAX / 2)
   {
      ps.err = 0;
      ps.anc_count = ps.anc_cap = (int)((size_t)-1 / sizeof(struct ryaml_anchor) / 2 + 1);
      assert(!ryaml_anchor(&ps, 0, anchor, anchor + 2));
      assert(ps.err && allocation_count == before);
   }
}

static void test_indentation(void)
{
   static const char *invalid[] = {
      "a: |0\n  x\n", "a: |10\n  x\n", "a: >2147483648\n  x\n",
      "a: |999999999999999999999\n  x\n"
   };
   const char header[] = "|9";
   char valid[64];
   struct ryaml_parser ps;
   const char *out;
   uint32_t len;
   size_t i;
   for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
   {
      ryaml_t *y = ryaml_parse(invalid[i], strlen(invalid[i]));
      assert(!y);
      ryaml_free(y);
      assert(!live_allocations);
   }
   for (i = 1; i <= 9; i++)
   {
      ryaml_t *y;
      sprintf(valid, "a: |%d-\n%*sx\n", (int)i, (int)i, "");
      y = ryaml_parse(valid, strlen(valid));
      assert(y && ryaml_val_equals(y, ryaml_find_child(y, ryaml_root(y), "a"), "x"));
      ryaml_free(y);
      sprintf(valid, "a: >-%d\n%*sx\n", (int)i, (int)i, "");
      y = ryaml_parse(valid, strlen(valid));
      assert(y && ryaml_val_equals(y, ryaml_find_child(y, ryaml_root(y), "a"), "x"));
      ryaml_free(y);
      assert(!live_allocations);
   }
   memset(&ps, 0, sizeof(ps));
   ps.end = header + 2;
   assert(!ryaml_block_scalar(&ps, header, header + 2, INT_MAX, &out, &len));
   assert(ps.err && !live_allocations);
}

int main(void)
{
   static const char input[] = "top:\n  name: &a shared\n  copy: *a\n";
   ryaml_t *y = ryaml_parse(input, sizeof(input) - 1);
   int top;
   assert(y);
   top = ryaml_find_child(y, ryaml_root(y), "top");
   assert(ryaml_val_equals(y, ryaml_find_child(y, top, "copy"), "shared"));
   /* Only the document and its node array need heap storage. */
   assert(allocation_count == 2);
   ryaml_free(y);
   assert(!live_allocations);
   test_allocations();
   test_limits();
   test_indentation();
   puts("ryaml_oom_test: all passed");
   return 0;
}
