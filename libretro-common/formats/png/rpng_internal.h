/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rpng_internal.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef _RPNG_COMMON_H
#define _RPNG_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <filters.h>
#include <formats/rpng.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

static const uint8_t png_magic[8] = {
   0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
};

/* A run of compressed image data in a caller's buffer: payload offset
 * and length.  An APNG frame is a list of these, its IDAT/fdAT
 * payloads as they lie in the file. */
struct rpng_ext_span
{
   size_t off;
   size_t len;
};

#if defined(_WIN32) && !defined(_XBOX) && defined(HAVE_THREADS)
#define RPNG_WORKER_POOL
struct rpng_worker
{
   struct rpng_pool pool;
   rpng_t *idle;
};
struct rpng_worker *rpng_swap_worker_pool(struct rpng_worker *worker);
#endif

void  rpng_set_pool(rpng_t *rpng, struct rpng_pool *pool);
void *rpng_pool_take(struct rpng_pool *pool, int slot, size_t size);
void  rpng_pool_give(struct rpng_pool *pool, int slot, void *p,
      size_t size);

/* See rpng.c. */
bool rpng_add_idat_spans(rpng_t *rpng, const uint8_t *base,
      const struct rpng_ext_span *v, int n);

struct image_cms;

/* The transform to sRGB from the colour chunks before @buf's first
 * IDAT, NULL when there is none to make (image_cms_free it) */
struct image_cms *rpng_cms_from_png(const uint8_t *buf, size_t len);

/* Rows through @cms, borrowed until the decode ends, instead of what
 * the PNG's own chunks give; before the first rpng_process_image */
void rpng_lend_cms(rpng_t *rpng, const struct image_cms *cms);

bool rpng_chunk_ignored(const uint8_t *header);

int rpng_process_slice(rpng_t *r, const uint8_t *base, size_t off,
      uint32_t size, bool final, void **pixels, bool rgba);

struct png_ihdr
{
   uint32_t width;
   uint32_t height;
   uint8_t depth;
   uint8_t color_type;
   uint8_t compression;
   uint8_t filter;
   uint8_t interlace;
};

#endif
