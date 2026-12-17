/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/* Exercise private size boundaries without allocating oversized buffers. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t requested;
static unsigned allocations;
static void *limits_realloc(void *ptr, size_t size)
{
   (void)ptr;
   allocations++;
   requested = size;
   return NULL;
}

#define realloc limits_realloc
#include "../../../formats/yaml/ryaml_writer.c"
#undef realloc

int main(void)
{
   ryaml_writer_t w;
   char buffer[8];
   memset(&w, 0, sizeof(w));
   memset(buffer, 'x', sizeof(buffer));
   w.buf = buffer;
   w.cap = sizeof(buffer);
   w.len = 4;
   ryw_put(&w, NULL, (size_t)-1 - 3);
   assert(w.err && !allocations && w.len == 4 && buffer[4] == 'x');

   /* A final exact-sized allocation replaces an overflowing doubling. */
   memset(&w, 0, sizeof(w));
   w.buf = buffer;
   w.cap = (size_t)-1 / 2 + 1;
   w.len = w.cap - 1;
   ryw_put(&w, NULL, 1);
   assert(w.err && allocations == 1 && requested == w.cap + 1);

   allocations = 0;
   memset(&w, 0, sizeof(w));
   w.stk_cap = INT_MAX / 2 + 1;
   w.sp = w.stk_cap - 1;
   assert(!ryw_push(&w, RYW_SEQ, RYW_ROOT, 0));
   assert(w.err && !allocations);

   /* Also cover the allocation-byte limit on 32-bit size_t targets. */
   if ((size_t)-1 / sizeof(struct ryw_frame) / 2 < INT_MAX / 2)
   {
      memset(&w, 0, sizeof(w));
      w.stk_cap = (int)((size_t)-1 / sizeof(struct ryw_frame) / 2 + 1);
      w.sp = w.stk_cap - 1;
      assert(!ryw_push(&w, RYW_SEQ, RYW_ROOT, 0));
      assert(w.err && !allocations);
   }
   puts("ryaml_writer limits: ok");
   return 0;
}
