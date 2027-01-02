/* Decode a small H.264 stream every way the decoder runs and compare all
 * its output with a hash of what it should be: on one thread, on a pool,
 * and saved and loaded into a new decoder after every picture. For the
 * tests that carry their streams; each access unit starts with a
 * delimiter. */
#ifndef RH264_STREAM_CHECK_H
#define RH264_STREAM_CHECK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <formats/rh264.h>
#ifdef HAVE_THREADS
#include <rthreads/tpool.h>
#endif

typedef struct
{
   const char *name;
   const uint8_t *data;
   size_t size;
   int frames;
   uint32_t hi, lo;      /* FNV-1a of the whole output */
} stream_t;

typedef struct
{
   uint64_t hash;
   int frames;
   int saves;            /* times there was a state to give */
   int posted;           /* pictures that went to the pool */
} result_t;

static void add(result_t *r, unsigned byte)
{
   r->hash = (r->hash ^ byte) * (((uint64_t)1 << 40) + 0x1b3);
}

static void take(const rh264_video *v, result_t *r)
{
   int p;
   int deep = rh264_video_bit_depth(v) > 8;
   for (p = 0; p < 3; p++)
   {
      int stride, w, h, x, y;
      const uint8_t *d = rh264_video_plane(v, p, &stride, &w, &h);
      for (y = 0; d && y < h; y++)
         for (x = 0; x < w; x++)
         {
            size_t at  = (size_t)y * stride + x;
            unsigned s = deep ? ((const uint16_t*)d)[at] : d[at];
            add(r, s & 0xff);
            if (deep)
               add(r, s >> 8);
         }
   }
   r->frames++;
}

/* Save into a new decoder; NULL when that fails. Between the two fields
 * of a pair there is nothing to save yet. */
static rh264_video *reload(rh264_video *v, result_t *r)
{
   size_t size    = rh264_video_state_size(v);
   void *state    = size ? malloc(size) : NULL;
   rh264_video *n = state ? rh264_video_open() : NULL;
   if (!size)
      return v;
   r->saves++;
   if (n && (rh264_video_save_state(v, state, size) != size
            || rh264_video_load_state(n, state, size) != 0))
   {
      rh264_video_close(n);
      n = NULL;
   }
   free(state);
   rh264_video_close(v);
   return n;
}

static void clear(result_t *r)
{
   r->hash   = ((uint64_t)0xcbf29ce4u << 32) | 0x84222325u;
   r->frames = 0;
   r->saves  = 0;
   r->posted = 0;
}

/* One access unit at a time, adding to what @r has. */
static int decode(const stream_t *s, void *pool, int threads, int states,
      result_t *r)
{
   size_t at = 0, i;
   rh264_video *v = rh264_video_open();
   if (v && threads > 1)
      rh264_video_set_thread_pool(v, pool, threads);
   for (i = 1; v && i <= s->size; i++)
   {
      int got;
      if (i < s->size && !(i + 3 < s->size && !s->data[i] && !s->data[i + 1]
               && s->data[i + 2] == 1 && (s->data[i + 3] & 31) == 9))
         continue;
      got = rh264_video_decode(v, s->data + at, i - at);
      if (got < 0)
      {
         rh264_video_close(v);
         return -1;
      }
      if (got == 1)
         take(v, r);
      at = i;
      if (states)
         v = reload(v, r);
   }
   if (!v)
      return -1;
   while (rh264_video_drain(v) == 0)
      take(v, r);
   if (threads > 1)
      rh264_video_stats(v, &r->posted, NULL, NULL, NULL, NULL, NULL);
   rh264_video_close(v);
   return 0;
}

static int check(const stream_t *s, const char *how, void *pool, int threads,
      int states)
{
   result_t r;
   int ok;
   clear(&r);
   ok = decode(s, pool, threads, states, &r) == 0
         && r.frames == s->frames && (!states || r.saves * 3 >= r.frames)
         && r.hash == (((uint64_t)s->hi << 32) | s->lo);
   printf("  %-16s %-12s %s\n", s->name, how, ok ? "ok" : "FAIL");
   return !ok;
}

/* All the streams as one, which changes its size, its format and how many
 * references it holds on the way: no picture may be lost at the seams. */
static int check_joined(const stream_t *s, size_t n, void *pool)
{
   size_t i, at = 0;
   int fails  = 0;
   stream_t all;
   result_t want;
   uint8_t *data;
   memset(&all, 0, sizeof(all));
   clear(&want);
   for (i = 0; i < n; i++)
   {
      all.size += s[i].size;
      if (decode(&s[i], NULL, 1, 0, &want) != 0)
         return 1;
   }
   if (!(data = (uint8_t*)malloc(all.size)))
      return 1;
   for (i = 0; i < n; i++)
   {
      memcpy(data + at, s[i].data, s[i].size);
      at += s[i].size;
   }
   all.name   = "all in one";
   all.data   = data;
   all.frames = want.frames;
   all.hi     = (uint32_t)(want.hash >> 32);
   all.lo     = (uint32_t)want.hash;
   fails += check(&all, "one thread", NULL, 1, 0);
   fails += check(&all, "savestates", NULL, 1, 1);
   if (pool)
      fails += check(&all, "pool of 4", pool, 4, 0);
   free(data);
   return fails;
}

/* All of a test's streams; returns the process's exit code. */
static int check_all(const char *test, const stream_t *s, size_t n)
{
   size_t i;
   int fails = 0;
   void *pool = NULL;
#ifdef HAVE_THREADS
   int k;
   pool = tpool_create(4);
#endif
   for (i = 0; i < n; i++)
   {
      fails += check(&s[i], "one thread", NULL, 1, 0);
      fails += check(&s[i], "savestates", NULL, 1, 1);
#ifdef HAVE_THREADS
      /* more than once: the pictures meet at other points each time */
      for (k = 0; k < 4; k++)
         fails += check(&s[i], "pool of 4", pool, 4, 0);
      /* every row late, for whoever reads one too early to be seen */
      rh264_video_set_publish_delay(200);
      for (k = 0; k < 2; k++)
         fails += check(&s[i], "late rows", pool, 4, 0);
      rh264_video_set_publish_delay(0);
#endif
   }
   fails += check_joined(s, n, pool);
#ifdef HAVE_THREADS
   tpool_destroy((tpool_t*)pool);
#endif
   printf("%s: %s (%d failures)\n", test, fails ? "FAIL" : "PASS", fails);
   return fails != 0;
}

#endif
