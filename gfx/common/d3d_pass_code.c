/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#define CINTERFACE

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>
#include <encodings/crc32.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "d3d_pass_code.h"
#include "d3dcompiler_common.h"
#include "../video_shader_parse.h"

enum d3d_pass_code_state
{
   D3D_PASS_CODE_MAKING = 0,
   D3D_PASS_CODE_MADE,
   D3D_PASS_CODE_FAILED
};

struct d3d_pass_code_entry
{
   struct d3d_pass_code_entry *next;
   d3d_pass_code_t             code;   /* in one of the two below */
   D3DBlob                     blob;   /* compiled now */
   video_shader_cache_view_t   view;   /* compiled before */
   enum d3d_pass_code_state    state;  /* under the set's lock */
   char                        key[33];
};

#ifdef HAVE_THREADS
#define D3D_PASS_CODES_LOCK(c)   slock_lock((c)->lock)
#define D3D_PASS_CODES_UNLOCK(c) slock_unlock((c)->lock)
#else
#define D3D_PASS_CODES_LOCK(c)   ((void)0)
#define D3D_PASS_CODES_UNLOCK(c) ((void)0)
#endif

bool d3d_pass_codes_init(d3d_pass_codes_t *codes)
{
   memset(codes, 0, sizeof(*codes));
   retro_atomic_int_init(&codes->dropped, 0);
   codes->cache = video_shader_cache_root();
#ifdef HAVE_THREADS
   codes->lock = slock_new();
   codes->cond = scond_new();
   if (!codes->lock || !codes->cond)
   {
      d3d_pass_codes_free(codes);
      return false;
   }
#endif
   return true;
}

void d3d_pass_codes_drop(d3d_pass_codes_t *codes)
{
   retro_atomic_store_release_int(&codes->dropped, 1);
}

void d3d_pass_codes_free(d3d_pass_codes_t *codes)
{
   struct d3d_pass_code_entry *e = codes->head;
   while (e)
   {
      struct d3d_pass_code_entry *next = e->next;
      if (e->blob)
         e->blob->lpVtbl->Release(e->blob);
      video_shader_cache_unmap(&e->view);
      free(e);
      e = next;
   }
   codes->head  = NULL;
   free(codes->cache);
   codes->cache = NULL;
#ifdef HAVE_THREADS
   if (codes->lock)
      slock_free(codes->lock);
   if (codes->cond)
      scond_free(codes->cond);
   codes->lock = NULL;
   codes->cond = NULL;
#endif
}

/* Names the bytecode of @src: by the source, what it is compiled for and
 * the very compiler, so that another one's output is never taken for
 * this one's. @cg: its entry point, for a source in Cg's syntax. */
static void d3d_pass_code_key(const char *src, size_t len,
      const char *cg, const char *target, char *s, size_t s_len)
{
   const uint8_t *p   = (const uint8_t*)src;
   const uint8_t *end = p + len;
   uint32_t fnv       = 2166136261u;
#ifdef DEBUG
   const uint32_t debug = 1; /* d3d_compile() asks for debug code then */
#else
   const uint32_t debug = 0;
#endif
   uint32_t id        = encoding_crc32(d3d_compiler_id() ^ debug,
         (const uint8_t*)target, strlen(target));
   if (cg)
      id              = encoding_crc32(id, (const uint8_t*)cg, strlen(cg));
   while (p < end)
      fnv = (fnv ^ *p++) * 16777619u;
   snprintf(s, s_len, "%08x%08x%08x%08x", (unsigned)id,
         (unsigned)encoding_crc32(0, (const uint8_t*)src, len),
         (unsigned)fnv, (unsigned)len);
}

/* An entry of the cache is the bytecode and the sum of its bytes after it.
 * The bytecode's size, or 0 where the entry is not whole: the runtime
 * turns away one that was damaged, and the pass would never build. */
static size_t d3d_pass_code_check(const uint8_t *data, int64_t len)
{
   uint32_t sum;
   if (len <= (int64_t)sizeof(sum))
      return 0;
   len -= sizeof(sum);
   memcpy(&sum, data + len, sizeof(sum));
   return encoding_crc32(0, data, (size_t)len) == sum ? (size_t)len : 0;
}

static void d3d_pass_code_store(const d3d_pass_codes_t *codes,
      const struct d3d_pass_code_entry *e)
{
   uint32_t sum;
   size_t   len = e->code.len;
   uint8_t *buf = (uint8_t*)malloc(len + sizeof(sum));
   if (!buf)
      return;
   sum = encoding_crc32(0, (const uint8_t*)e->code.data, len);
   memcpy(buf, e->code.data, len);
   memcpy(buf + len, &sum, sizeof(sum));
   video_shader_cache_write_in(VIDEO_SHADER_CACHE_DXBC, codes->cache,
         e->key, buf, len + sizeof(sum));
   free(buf);
}

static bool d3d_pass_code_make(d3d_pass_codes_t *codes,
      struct d3d_pass_code_entry *e,
      const char *src, size_t len, const char *name, const char *cg,
      const char *target)
{
   char stage[PATH_MAX_LENGTH];
   if (     codes->cache
         && video_shader_cache_map_in(VIDEO_SHADER_CACHE_DXBC, codes->cache,
            e->key, &e->view))
   {
      if ((e->code.len = d3d_pass_code_check(e->view.data, e->view.len)))
      {
         e->code.data = e->view.data;
         return true;
      }
      video_shader_cache_unmap(&e->view);
   }
   /* The compiler's messages say which stage of the pass they are about */
   snprintf(stage, sizeof(stage), "%s.%cs.hlsl", name ? name : "", target[0]);
   if (     !(cg
            ? d3d_compile_cg(src, len, stage, cg, target, &e->blob,
               &codes->dropped)
            : d3d_compile_for(src, len, stage, "main", target, &e->blob,
               &codes->dropped))
         || !e->blob)
      return false;
   e->code.data = e->blob->lpVtbl->GetBufferPointer(e->blob);
   e->code.len  = e->blob->lpVtbl->GetBufferSize(e->blob);
   return true;
}

static bool d3d_pass_code_find(d3d_pass_codes_t *codes, const char *src,
      const char *name, const char *cg, const char *target,
      d3d_pass_code_t *out)
{
   char key[33];
   size_t len;
   struct d3d_pass_code_entry *e;
   bool made;

   out->data = NULL;
   out->len  = 0;
   if (!src)
      return false;
#ifdef HAVE_THREADS
   if (!codes->lock)
      return false;
#endif
   len       = strlen(src);
   d3d_pass_code_key(src, len, cg, target, key, sizeof(key));

   D3D_PASS_CODES_LOCK(codes);
   for (e = codes->head; e; e = e->next)
      if (!memcmp(e->key, key, sizeof(key)))
         break;
   if (e)
   {
#ifdef HAVE_THREADS
      while (e->state == D3D_PASS_CODE_MAKING)
         scond_wait(codes->cond, codes->lock);
#endif
      made = e->state == D3D_PASS_CODE_MADE;
      D3D_PASS_CODES_UNLOCK(codes);
   }
   else
   {
      if (!(e = (struct d3d_pass_code_entry*)calloc(1, sizeof(*e))))
      {
         D3D_PASS_CODES_UNLOCK(codes);
         return false;
      }
      memcpy(e->key, key, sizeof(key));
      e->next     = codes->head;
      codes->head = e;
      D3D_PASS_CODES_UNLOCK(codes);

      made        = d3d_pass_code_make(codes, e, src, len, name, cg, target);

      D3D_PASS_CODES_LOCK(codes);
      e->state    = made ? D3D_PASS_CODE_MADE : D3D_PASS_CODE_FAILED;
#ifdef HAVE_THREADS
      scond_broadcast(codes->cond);
#endif
      D3D_PASS_CODES_UNLOCK(codes);

      /* Nobody waits for the file to be written */
      if (made && e->blob && codes->cache)
         d3d_pass_code_store(codes, e);
   }
   if (made)
      *out = e->code;
   return made;
}

bool d3d_pass_code_get(d3d_pass_codes_t *codes, const char *src,
      const char *name, const char *target, d3d_pass_code_t *out)
{
   return d3d_pass_code_find(codes, src, name, NULL, target, out);
}

bool d3d_pass_code_get_cg(d3d_pass_codes_t *codes, const char *src,
      const char *name, const char *entry, const char *target,
      d3d_pass_code_t *out)
{
   return d3d_pass_code_find(codes, src, name, entry, target, out);
}
