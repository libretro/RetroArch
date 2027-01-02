/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>

#include <compat/strl.h>
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include <retro_timers.h>
#endif
#include <features/features_cpu.h>
#include <memalign.h>
#include <gfx/video_frame.h>

#ifdef _3DS
#include <3ds/types.h>
#include <3ds/allocator/linear.h> /* linearMemAlign() */
#endif

#include "video_driver.h"
#include "video_display_server.h"
#include "video_thread_wrapper.h"
#include "gfx_menu_mask.h"
#include "../record/record_driver.h"
#include "../record/record_fit.h"
#include "gfx_instrument.h"
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
#include "gfx_music_gpu.h"
#endif

/* Float <-> bits for the overlay alpha atomics. */
static INLINE int video_thread_float_bits(float f)
{
   int b;
   memcpy(&b, &f, sizeof(b));
   return b;
}
static INLINE float video_thread_bits_float(int b)
{
   float f;
   memcpy(&f, &b, sizeof(f));
   return f;
}

/* The viewport the video thread just took from the driver, and the rate
 * that came back with it. Video thread only, and that is the whole of
 * the serialisation: no other thread writes either one. */
static void video_thread_publish_vp(thread_video_t *thr,
      const struct video_viewport *vp)
{
   retro_atomic_int_t *s = thr->vp_pub;
   int seq               = retro_atomic_load_relaxed_int(&thr->vp_seq);

   retro_atomic_store_relaxed_int(&thr->vp_seq, seq + 1);
   retro_atomic_thread_fence_release();
   retro_atomic_store_relaxed_int(&s[VIDEO_THREAD_VP_POS],
         (int)vp->pos);
   retro_atomic_store_relaxed_int(&s[VIDEO_THREAD_VP_WH],
         (int)vp->dims);
   retro_atomic_store_relaxed_int(&s[VIDEO_THREAD_VP_FULL_WH],
         (int)vp->full_dims);
   retro_atomic_thread_fence_release();
   retro_atomic_store_release_int(&thr->vp_seq, seq + 2);
}

static void video_thread_read_vp(thread_video_t *thr,
      struct video_viewport *vp)
{
   retro_atomic_int_t *s = thr->vp_pub;
   for (;;)
   {
      unsigned wh;
      unsigned full;
      int s1 = retro_atomic_load_acquire_int(&thr->vp_seq);
      if (s1 & 1)
         continue;
      wh              = (unsigned)retro_atomic_load_relaxed_int(
            &s[VIDEO_THREAD_VP_WH]);
      full            = (unsigned)retro_atomic_load_relaxed_int(
            &s[VIDEO_THREAD_VP_FULL_WH]);
      vp->pos         = (unsigned)retro_atomic_load_relaxed_int(
            &s[VIDEO_THREAD_VP_POS]);
      vp->dims        = wh;
      vp->full_dims   = full;
      retro_atomic_thread_fence_acquire();
      if (retro_atomic_load_relaxed_int(&thr->vp_seq) == s1)
         break;
   }
}
#ifdef HAVE_GFX_WIDGETS
#include "gfx_widgets.h"
#endif
#include "font_driver.h"
#ifdef HAVE_VIDEO_FILTER
#include "video_filter.h"
#endif

#include "../retroarch.h"
#include "../runloop.h"
#include "../verbosity.h"
#include "../frontend/thread_elevation.h"

#include <retro_assert.h>

#include "video_thread_hw.h"

#include <retro_environment.h>
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
/* gfx/common/win32_common.c */
void win32_window_release_kept(void);
void win32_window_reveal(void);
#endif

/* The reply carries one command's answer, so at most one thread may
 * wait for it; see the note in video_thread_wrapper.h. Every reply
 * wait is bracketed by these; only the poster slot's owner waits, so
 * the counter needs no atomics. */
#ifdef DEBUG
#define VIDEO_THREAD_CMD_WAIT_ENTER(thr) \
   do { \
      uintptr_t self_ = sthread_get_current_thread_id(); \
      retro_assert(   (thr)->reply_waiters == 0 \
                   || (thr)->reply_waiter  == self_); \
      (thr)->reply_waiter = self_; \
      (thr)->reply_waiters++; \
   } while (0)
#else
/* Release builds pay nothing; the fields exist unconditionally only so
 * that the struct layout does not vary with the build type. */
#define VIDEO_THREAD_CMD_WAIT_ENTER(thr) do { } while (0)
#endif
#ifdef DEBUG
#define VIDEO_THREAD_CMD_WAIT_LEAVE(thr) \
   do { (thr)->reply_waiters--; } while (0)
#else
#define VIDEO_THREAD_CMD_WAIT_LEAVE(thr) do { } while (0)
#endif

/* An instant on cpu_features_get_time_usec()'s clock: the frame's own
 * reading moved on to now - no clock read where the perf counter is
 * cheap */
#define VIDEO_THREAD_NOW(info) ((info)->frame_time \
      + CPU_FEATURES_MARK_TO_USEC(CPU_FEATURES_MARK() - (info)->frame_mark))

/* How old the video thread's clock reading may get before its "now"
 * is read again rather than told from it: what a mark's rate is off by
 * over this long is far under a microsecond */
#define VIDEO_THREAD_VT_ANCHOR_USEC 250000

/* Video thread: an instant on cpu_features_get_time_usec()'s clock,
 * told from the thread's last reading and a mark; read, and kept as
 * the reading, when that one is old or its mark's span is not known. */
static retro_time_t video_thread_vt_now(thread_video_t *thr)
{
   retro_perf_tick_t marks = CPU_FEATURES_MARK() - thr->vt_mark;
   retro_time_t span       = CPU_FEATURES_MARK_TO_USEC(marks);
   /* No span is the reading's own microsecond where the rate is known */
   if (span > 0 ? span < VIDEO_THREAD_VT_ANCHOR_USEC
         : (thr->vt_usec_marks && marks <= thr->vt_usec_marks))
      return thr->vt_time + span;
   thr->vt_time       = cpu_features_get_time_usec();
   thr->vt_mark       = CPU_FEATURES_MARK_WITH(thr->vt_time);
   thr->vt_usec_marks = CPU_FEATURES_USEC_TO_MARK(1);
   return thr->vt_time;
}

/* Main thread, in the handover of a frame: the same from the frame's
 * own reading, a frame's time old at most. */
static retro_time_t video_thread_frame_now(const video_frame_info_t *info)
{
   retro_time_t span = CPU_FEATURES_MARK_TO_USEC(
         CPU_FEATURES_MARK() - info->frame_mark);
   return span > 0 ? info->frame_time + span : cpu_features_get_time_usec();
}

/* The frame ring's word: the sole synchronisation between the push and
 * the video thread's claim and completion. Every reader of the ring
 * loads it once and derives tail, pending and busy from the copy. */
static INLINE int video_thread_ring_load(thread_video_t *thr)
{
   return retro_atomic_load_acquire_int(&thr->frame.state);
}

/* One round of waiting for the ring to move on from 'state': parks on
 * frame.ring unless the word has already changed, for at most
 * timeout_us (negative: no bound). A caller loops on its own
 * predicate; whichever thread moves the word notifies. */
static VIDEO_NOINLINE void video_thread_ring_sleep(thread_video_t *thr, int state,
      int64_t timeout_us)
{
   int key = retro_eventcount_prepare_wait(&thr->frame.ring);
   if (retro_atomic_load_acquire_int(&thr->frame.state) != state)
   {
      retro_eventcount_cancel_wait(&thr->frame.ring);
      return;
   }
   if (timeout_us < 0)
      retro_eventcount_commit_wait(&thr->frame.ring, key);
   else
      retro_eventcount_commit_wait_timeout(&thr->frame.ring, key, timeout_us);
}

/* The hold's round of waiting: as video_thread_ring_sleep(), bounded,
 * but parked at once. The hold waits for a time it already knows, and a
 * ring wake only gives it a reason to look again (a re-aim), so the
 * eventcount's spin before the kernel would only burn the main thread's
 * CPU every frame. */
static void video_thread_ring_sleep_until(thread_video_t *thr, int state,
      int64_t deadline_us, int64_t remaining_us)
{
   int key = retro_eventcount_prepare_wait(&thr->frame.ring);
   if (retro_atomic_load_acquire_int(&thr->frame.state) != state)
   {
      retro_eventcount_cancel_wait(&thr->frame.ring);
      return;
   }
   retro_eventcount_commit_wait_until(&thr->frame.ring, key,
         deadline_us, remaining_us);
}

/* Main thread: waits until no frame is queued or being rendered. On the
 * main thread of an Apple build the wait is sliced so the worker's
 * marshalled main-thread jobs can run in between, as the reply waits
 * do; a wait of one tick, and otherwise unbounded. */
static bool video_thread_is_self(thread_video_t *thr);

static VIDEO_NOINLINE void video_thread_ring_drain(thread_video_t *thr)
{
   /* The claimed frame completes only once the video thread has the
    * one GL context: a caller holding it gives it up for the wait. */
   bool held = video_thread_hw_ctx_held(thr)
      && !video_thread_is_self(thr)
      && video_thread_hw_ctx_release(thr, false);
   for (;;)
   {
      int st = video_thread_ring_load(thr);
      if (     !VIDEO_THREAD_RING_PENDING_OF(st)
            && !VIDEO_THREAD_RING_BUSY_OF(st))
         break;
#ifdef __APPLE__
      video_thread_ring_sleep(thr, st, 1000);
      video_thread_main_pump();
#else
      video_thread_ring_sleep(thr, st, -1);
#endif
   }
   if (held)
      video_thread_hw_ctx_take(thr, false);
}

typedef struct video_thread_tex_retire video_thread_tex_retire_t;
/* A texture the frontend released, waiting for the video thread to free
 * it: the thread that holds the GPU context is the only one that may,
 * and only once every frame that could still name it has been drawn. */
struct video_thread_tex_retire
{
   mpsc_stack_node_t node;   /* first: the list link is the node */
   uintptr_t id;
   video_thread_async_load_t *job;
#ifdef HAVE_VIDEO_FILTER
   /* Or a software filter and its output buffer, when set */
   void *filter;
   void *filter_buf;
#endif
};

struct video_thread_rec;

typedef struct video_thread_private
{
   thread_video_t base;
   struct video_thread_rec *rec;
   struct video_thread_rec *rec_retired;
   struct video_thread_rec *rec_slot[2];
   /* Worker only. Keep the last panel through inline redraws even
    * after both queue slots have gone back to the producer. */
   char *retained_stats;
   size_t retained_stats_len;
   char stats_spare[VIDEO_STAT_TEXT_SIZE];
   video_views_redraw_t retained_views;
   unsigned retained_dims;
#ifdef HAVE_VIDEO_FILTER
   /* The frame_pixels_id the filter's buffer holds filtered, 0 for
    * none, and the state_serial it was filtered under */
   uint32_t filtered_id;
   unsigned filtered_serial;
#endif
   bool retained_valid;
   retro_atomic_int_t consumed_replay;
   const void *stock_pixels;
   unsigned stock_dims;
   size_t stock_pitch;
   unsigned stock_replay;
   struct
   {
      uint8_t *data;
      size_t size;
      bool active;
   } packed[2];
   struct
   {
      video_frame_memory_t map;
      retro_atomic_int_t ready;
   } mapping[VIDEO_THREAD_FRAME_MEM];
   struct
   {
      video_frame_memory_t map;
      uintptr_t id;
      unsigned align;
      bool cached;
      retro_atomic_int_t ready;
   } mapping_pending[VIDEO_THREAD_FRAME_MEM_DRIVER];
   unsigned mapping_mask;
   size_t mapping_pitch;
   video_poke_interface_t mapping_poke;
   bool mapping_poke_ready;
#ifdef RETRO_ATOMIC_LOCK_FREE
   /* Allow a release in flight and one queued behind it. */
   video_thread_tex_retire_t retire_node[2];
   retro_atomic_int_t retire_busy[2];
#endif
} video_thread_private_t;

static video_thread_tex_retire_t *video_thread_retire_alloc(thread_video_t *thr)
{
#ifdef RETRO_ATOMIC_LOCK_FREE
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(priv->retire_node); i++)
      if (retro_atomic_cas_int(&priv->retire_busy[i], 0, 1))
         return &priv->retire_node[i];
#else
   (void)thr;
#endif
   return (video_thread_tex_retire_t*)malloc(sizeof(video_thread_tex_retire_t));
}

static void video_thread_retire_free(thread_video_t *thr,
      video_thread_tex_retire_t *node)
{
#ifdef RETRO_ATOMIC_LOCK_FREE
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(priv->retire_node); i++)
      if (node == &priv->retire_node[i])
      {
         retro_atomic_store_release_int(&priv->retire_busy[i], 0);
         return;
      }
#else
   (void)thr;
#endif
   free(node);
}

/* Host memory: cache-line aligned, and from the linear heap on 3DS. */
static uint8_t *video_thread_host_alloc(size_t size)
{
   uint8_t *p;
#ifdef _3DS
   p = (uint8_t*)linearMemAlign(size, 0x80);
#else
   p = (uint8_t*)memalign_alloc(64, size);
#endif
   if (p)
      memset(p, 0x80, size);
   return p;
}

static void video_thread_host_free(uint8_t *p)
{
   if (!p)
      return;
#ifdef _3DS
   linearFree(p);
#else
   memalign_free(p);
#endif
}

static INLINE bool video_thread_mem_held(thread_video_t *thr, int i)
{
   return i == thr->frame.slot[0].mem || i == thr->frame.slot[1].mem
       || i == thr->frame.spare_mem;
}

#define VIDEO_THREAD_STOCK_CONSUMED INT_MIN

/* Main thread: whether frame buffer @i may be written now. One held
 * twice is read through each holder: never written; nor is one with no
 * room for a frame (hw_token_slots). */
static INLINE bool video_thread_mem_writable(thread_video_t *thr, int i)
{
   int loan = retro_atomic_load_acquire_int(&thr->frame.stock_loan);
   return i >= 0 && thr->frame.mem[i].size >= thr->frame.buffer_size
      && !retro_atomic_load_acquire_int(&thr->frame.mem[i].busy)
      && loan != i + 1 && loan != -(i + 1)
      && (i == thr->frame.slot[0].mem) + (i == thr->frame.slot[1].mem)
         + (i == thr->frame.spare_mem) < 2;
}

/* A host loan can end at its last visible pixel. Keep its original
 * backing in the ring for cached redraws and give the worker a full
 * pitched extent in scratch owned by the same slot. */
static uint8_t *video_thread_packed_buffer(thread_video_t *thr,
      unsigned slot, size_t size)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   if (size > priv->packed[slot].size)
   {
      uint8_t *data = video_thread_host_alloc(size);
      if (!data)
         return NULL;
      video_thread_host_free(priv->packed[slot].data);
      priv->packed[slot].data = data;
      priv->packed[slot].size = size;
   }
   return priv->packed[slot].data;
}

#define VIDEO_THREAD_TAKE_CACHED  1 /* prefer cached storage for CPU reads */
#define VIDEO_THREAD_TAKE_DRIVER  2 /* prefer direct GPU uploads */

/* Producer only. The worker can claim the offered stock loan or
 * release it, but only this thread can offer a different buffer. */
static int video_thread_mem_writable_for(thread_video_t *thr, int cur, int take)
{
   int i = 0, host = -1, empty = -1, uncached = -1;
   unsigned held;
   int loan;
   bool ok = video_thread_mem_writable(thr, cur);
   if (ok && (take != VIDEO_THREAD_TAKE_CACHED || thr->frame.mem[cur].cached))
   {
      if (thr->frame.mem[cur].id)
         return cur;
      /* A writable host slot only yields to a driver buffer. */
      while (i < VIDEO_THREAD_FRAME_MEM && !thr->frame.mem[i].id)
         i++;
      if (i == VIDEO_THREAD_FRAME_MEM)
         return cur;
      host = cur;
   }

   /* Bit zero represents -1. Held buffers are never candidates,
    * even when both slots refer to the same frame. */
   held = (1U << (thr->frame.slot[0].mem + 1))
      | (1U << (thr->frame.slot[1].mem + 1))
      | (1U << (thr->frame.spare_mem + 1));
   loan = retro_atomic_load_acquire_int(&thr->frame.stock_loan);
   for (; i < VIDEO_THREAD_FRAME_MEM; i++)
   {
      if (!thr->frame.mem[i].ptr)
      {
         if (empty < 0)
            empty = i;
         continue;
      }
      if (     (held & (2U << i))
            || thr->frame.mem[i].size < thr->frame.buffer_size
            || loan == i + 1 || loan == -(i + 1)
            || retro_atomic_load_acquire_int(&thr->frame.mem[i].busy))
         continue;
      if (thr->frame.mem[i].id)
      {
         if (take != VIDEO_THREAD_TAKE_CACHED || thr->frame.mem[i].cached)
            return i;
         if (uncached < 0)
            uncached = i;
      }
      else if (host < 0)
         host = i;
   }
   if (host >= 0)
      return host;
   if (     empty >= 0
         && (thr->frame.mem[empty].ptr =
            video_thread_host_alloc(thr->frame.buffer_size)))
   {
      thr->frame.mem[empty].size   = thr->frame.buffer_size;
      thr->frame.mem[empty].id     = 0;
      thr->frame.mem[empty].cached = true;
      return empty;
   }
   return ok ? cur : uncached;
}

static bool video_thread_mapping_valid(thread_video_t *thr,
      const video_frame_memory_t *map)
{
   size_t row;
   unsigned bpp = map->format == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F ? 8
      : (map->format == RETRO_PIXEL_FORMAT_RGB565
            || map->format == RETRO_PIXEL_FORMAT_0RGB1555 ? 2
      : (map->format == RETRO_PIXEL_FORMAT_XRGB8888
            || map->format == RETRO_PIXEL_FORMAT_XRGB2101010
            || map->format == RETRO_PIXEL_FORMAT_HDR10_2101010 ? 4 : 0));
   if (!map->data || ((uintptr_t)map->data & 15)
         || map->size < thr->frame.buffer_size
         || map->pitch != (size_t)(unsigned)map->pitch)
      return false;
   if (!map->pitch)
      return bpp || map->format == RETRO_PIXEL_FORMAT_UNKNOWN;
   if (!bpp || !map->width || !map->height || map->width > (size_t)-1 / bpp)
      return false;
   row = (size_t)map->width * bpp;
   return row <= map->pitch && row <= map->size
      && (size_t)(map->height - 1) <= (map->size - row) / map->pitch;
}

/* Cold: the producer is parked while initial mappings are installed. */
static bool video_thread_mapping_create(thread_video_t *thr, unsigned i)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   video_frame_memory_t *map = &priv->mapping[i].map;
   if (!thr->frame.mem_poke->frame_mem_map(thr->driver_data,
            thr->frame.mem[i].id, map) || !video_thread_mapping_valid(thr, map))
      return false;
   if (priv->mapping_mask && map->pitch != priv->mapping_pitch)
   {
      thr->frame.pitch_align = (unsigned)priv->mapping_pitch;
      return false;
   }
   priv->mapping_pitch = map->pitch;
   priv->mapping_mask |= 1u << i;
   thr->frame.mem[i].ptr = (uint8_t*)map->data;
   retro_atomic_store_relaxed_int(&priv->mapping[i].ready, 0);
   return true;
}

/* The mapping is published separately; only the producer changes mem[].ptr. */
static bool video_thread_mapping_publish(thread_video_t *thr, unsigned i)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   video_frame_memory_t *map = &priv->mapping[i].map;
   if (!thr->frame.mem_poke->frame_mem_map(thr->driver_data,
            thr->frame.mem[i].id, map) || !video_thread_mapping_valid(thr, map)
         || map->pitch != priv->mapping_pitch)
      return false;
   if (map->data == thr->frame.mem[i].ptr)
      retro_atomic_store_release_int(&thr->frame.mem[i].busy, 0);
   else
      retro_atomic_store_release_int(&priv->mapping[i].ready, 1);
   return true;
}

static void video_thread_mapping_forget(thread_video_t *thr, unsigned i)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   priv->mapping_mask &= ~(1u << i);
   if (!priv->mapping_mask)
   {
      priv->mapping_pitch = 0;
   }
   retro_atomic_store_relaxed_int(&priv->mapping[i].ready, 0);
}

/* Shader commands may prepare mappings without parking the producer. */
static void video_thread_mapping_prepare(thread_video_t *thr)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   const video_poke_interface_t *poke = thr->frame.mem_poke;
   unsigned i;
   if (     thr->frame.hw_token_slots
         || !poke || !poke->frame_mem_map || !poke->frame_mem_alloc
         || !poke->frame_mem_free || !poke->frame_mem_ready)
      return;
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM_DRIVER; i++)
   {
      uintptr_t id = 0;
      unsigned align = 1;
      bool cached = false;
      void *ptr;
      if (retro_atomic_load_acquire_int(&priv->mapping_pending[i].ready))
         continue;
      ptr = poke->frame_mem_alloc(thr->driver_data, thr->frame.buffer_size,
            &id, &cached, &align);
      if (!ptr)
         break;
      if (!poke->frame_mem_map(thr->driver_data, id,
               &priv->mapping_pending[i].map)
            || !video_thread_mapping_valid(thr, &priv->mapping_pending[i].map))
      {
         poke->frame_mem_free(thr->driver_data, id);
         break;
      }
      priv->mapping_pending[i].id = id;
      priv->mapping_pending[i].align = align;
      priv->mapping_pending[i].cached = cached;
      retro_atomic_store_release_int(&priv->mapping_pending[i].ready, 1);
   }
}

static void video_thread_mapping_pending_free(thread_video_t *thr)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   unsigned i;
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM_DRIVER; i++)
      if (retro_atomic_load_relaxed_int(&priv->mapping_pending[i].ready))
      {
         thr->frame.mem_poke->frame_mem_free(thr->driver_data,
               priv->mapping_pending[i].id);
         priv->mapping_pending[i].id = 0;
         retro_atomic_store_relaxed_int(&priv->mapping_pending[i].ready, 0);
      }
}

static void video_thread_mapping_install(thread_video_t *thr)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   unsigned n, i;
   for (n = 0; n < VIDEO_THREAD_FRAME_MEM_DRIVER; n++)
   {
      video_frame_memory_t *map;
      if (!retro_atomic_load_acquire_int(&priv->mapping_pending[n].ready))
         continue;
      map = &priv->mapping_pending[n].map;
      if (!video_thread_mapping_valid(thr, map)
            || (priv->mapping_mask && map->pitch != priv->mapping_pitch))
         continue;
      for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
         if (!thr->frame.mem[i].ptr)
            break;
      if (i == VIDEO_THREAD_FRAME_MEM)
         break;
      if (!priv->mapping_mask)
      {
         priv->mapping_pitch = map->pitch;
         thr->frame.pitch_align = priv->mapping_pending[n].align;
      }
      priv->mapping[i].map = *map;
      thr->frame.mem[i].ptr = (uint8_t*)map->data;
      thr->frame.mem[i].size = thr->frame.buffer_size;
      thr->frame.mem[i].id = priv->mapping_pending[n].id;
      thr->frame.mem[i].cached = priv->mapping_pending[n].cached;
      priv->mapping_mask |= 1u << i;
      priv->mapping_pending[n].id = 0;
      retro_atomic_store_release_int(&priv->mapping_pending[n].ready, 0);
   }
}

static void video_thread_mapping_refresh(thread_video_t *thr)
{
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   unsigned i, s;
   video_thread_mapping_install(thr);
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      if ((priv->mapping_mask & (1u << i))
            && retro_atomic_load_acquire_int(&priv->mapping[i].ready))
      {
         thr->frame.mem[i].ptr = (uint8_t*)priv->mapping[i].map.data;
         for (s = 0; s < 2; s++)
            if (thr->frame.slot[s].mem == (int)i)
               thr->frame.slot[s].buffer = thr->frame.mem[i].ptr;
         if (thr->frame.spare_mem == (int)i)
            thr->frame.spare = thr->frame.mem[i].ptr;
         retro_atomic_store_release_int(&priv->mapping[i].ready, 0);
         retro_atomic_store_release_int(&thr->frame.mem[i].busy, 0);
      }
}

/* Main thread: the spare, taken when a loan needs one, moved into the
 * driver's frame memory where it can be, and away from a buffer a frame
 * in flight still reads. Any frame buffer fits a slot, since a push
 * swaps the spare into one. */
static bool video_thread_spare_take(thread_video_t *thr, int take)
{
   int i = video_thread_mem_writable_for(thr, thr->frame.spare_mem, take);
   if (i < 0)
   {
      thr->frame.spare_mem = -1;
      thr->frame.spare     = NULL;
      return false;
   }
   thr->frame.spare_mem = i;
   thr->frame.spare     = thr->frame.mem[i].ptr;
   return true;
}

/* Main thread: slot @s's buffer, moved as the spare is; false when it
 * is read by a frame in flight and there is none to move to */
static VIDEO_NOINLINE bool video_thread_slot_writable(thread_video_t *thr,
      unsigned s, int take)
{
   int i = video_thread_mem_writable_for(thr, thr->frame.slot[s].mem, take);
   if (i < 0)
      return false;
   thr->frame.slot[s].mem    = i;
   thr->frame.slot[s].buffer = thr->frame.mem[i].ptr;
   return true;
}

/* Initial slots name entries zero and one. The driver has first
 * choice of those entries. Back only the missing slots on the host. */
static bool video_thread_bind_initial_slots(thread_video_t *thr)
{
   unsigned i;
   size_t size = thr->frame.hw_token_slots
      ? VIDEO_THREAD_FRAME_MEM_TOKEN : thr->frame.buffer_size;
   for (i = 0; i < 2; i++)
   {
      int m = thr->frame.slot[i].mem;
      if (!thr->frame.mem[m].ptr)
      {
         if (!(thr->frame.mem[m].ptr = video_thread_host_alloc(size)))
            return false;
         thr->frame.mem[m].size   = size;
         thr->frame.mem[m].cached = true;
      }
      thr->frame.slot[i].buffer = thr->frame.mem[m].ptr;
   }
   return true;
}

/* Video thread: the busy frame buffers the driver has finished reading
 * go back to the main thread */
static void video_thread_mem_poll(thread_video_t *thr)
{
   unsigned m = thr->frame.mem_busy;
   while (m)
   {
      unsigned i = 0;
      while (!(m & (1u << i)))
         i++;
      m &= ~(1u << i);
      if (thr->frame.mem_poke->frame_mem_ready(thr->driver_data,
               thr->frame.mem[i].id))
      {
         thr->frame.mem_busy &= ~(1u << i);
         retro_atomic_store_release_int(&thr->frame.mem[i].busy, 0);
      }
   }
}

static void video_thread_mem_poll_mapped(thread_video_t *thr)
{
   unsigned m = thr->frame.mem_busy;
   while (m)
   {
      unsigned i = 0;
      while (!(m & (1u << i)))
         i++;
      m &= ~(1u << i);
      if (thr->frame.mem_poke->frame_mem_ready(thr->driver_data,
               thr->frame.mem[i].id))
      {
         if (!video_thread_mapping_publish(thr, i))
            continue;
         thr->frame.mem_busy &= ~(1u << i);
      }
   }
}

static void video_thread_mem_release(thread_video_t *thr, int i)
{
   video_thread_mapping_forget(thr, (unsigned)i);
   thr->frame.mem_poke->frame_mem_free(thr->driver_data,
         thr->frame.mem[i].id);
   thr->frame.mem_busy      &= ~(1u << i);
   retro_atomic_store_release_int(&thr->frame.mem[i].busy, 0);
   thr->frame.mem[i].ptr     = NULL;
   thr->frame.mem[i].size    = 0;
   thr->frame.mem[i].id      = 0;
}

/* Video thread, the main thread waiting on it: the slots move into the
 * driver's frame memory, so a frame the push copied in, or the core
 * rendered into, goes up from where it lies. What is too small for the
 * slots goes first. Host fallbacks stay available across format changes. */
static void video_thread_mem_provision(thread_video_t *thr)
{
   const video_poke_interface_t *poke = thr->frame.mem_poke;
   unsigned have = 0;
   int i, s;

   if (     thr->frame.hw_token_slots
         || !thr->driver_data || !poke || !poke->frame_mem_alloc
         || !poke->frame_mem_ready || !poke->frame_mem_free)
      return;
   if (poke->frame_mem_map)
      video_thread_mapping_pending_free(thr);
   thr->frame.rep.mem = -1;

   for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
   {
      if (!thr->frame.mem[i].id)
         continue;
      if (     thr->frame.mem[i].size >= thr->frame.buffer_size
            || video_thread_mem_held(thr, i))
         have++;
      else
         video_thread_mem_release(thr, i);
   }
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM
         && have < VIDEO_THREAD_FRAME_MEM_DRIVER; i++)
   {
      uintptr_t id = 0;
      bool cached  = false;
      void *p;
      if (thr->frame.mem[i].ptr)
         continue;
      if (!(p = poke->frame_mem_alloc(thr->driver_data,
                  thr->frame.buffer_size, &id, &cached,
                  &thr->frame.pitch_align)))
         break;
      thr->frame.mem[i].ptr    = (uint8_t*)p;
      thr->frame.mem[i].size   = thr->frame.buffer_size;
      thr->frame.mem[i].id     = id;
      thr->frame.mem[i].cached = cached;
      if (poke->frame_mem_map && !video_thread_mapping_create(thr, (unsigned)i))
      {
         video_thread_mem_release(thr, i);
         break;
      }
      have++;
   }
   /* A slot lent to the core stays where the core is writing */
   for (s = 0; s < 2; s++)
   {
      if (     thr->frame.mem[thr->frame.slot[s].mem].id
            || s == thr->frame.lent)
         continue;
      for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
         if (     thr->frame.mem[i].id
               && thr->frame.mem[i].size >= thr->frame.buffer_size
               && !video_thread_mem_held(thr, i))
         {
            thr->frame.slot[s].mem    = i;
            thr->frame.slot[s].buffer = thr->frame.mem[i].ptr;
            break;
         }
   }
}

/* CMD_FREE is the last command. No slot needs replacement storage. */
static void video_thread_mem_unprovision(thread_video_t *thr)
{
   int i;
   video_thread_mapping_pending_free(thr);
   thr->frame.rep.mem = -1;
   thr->frame.spare_mem = -1;
   thr->frame.spare     = NULL;
   for (i = 0; i < 2; i++)
   {
      thr->frame.slot[i].mem    = -1;
      thr->frame.slot[i].buffer = NULL;
   }
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      if (thr->frame.mem[i].id)
         video_thread_mem_release(thr, i);
}

static void *video_thread_init_never_call(const video_info_t *video)
{
   (void)video;
   RARCH_ERR("Sanity check fail! Threaded mustn't be reinit.\n");
   abort();
   return NULL;
}

/* The async lists. On the volatile atomic backend, which has no pointer
 * atomics, a push and a take are made under 'lock' instead. */
#define VIDEO_THREAD_ASYNC_NEXT(n) \
   ((video_thread_async_load_t*)(n)->link.next)

static void video_thread_async_push(thread_video_t *thr, mpsc_stack_t *list,
      video_thread_async_load_t *n)
{
#ifndef RETRO_ATOMIC_HAS_PTR
   slock_lock(thr->lock);
#endif
   mpsc_stack_push(list, &n->link);
#ifndef RETRO_ATOMIC_HAS_PTR
   slock_unlock(thr->lock);
#endif
}

/* The whole list, oldest first. */
static video_thread_async_load_t *video_thread_async_take(
      thread_video_t *thr, mpsc_stack_t *list)
{
   mpsc_stack_node_t *l;
   mpsc_stack_node_t *oldest = NULL;
   if (mpsc_stack_empty(list))
      return NULL;
#ifndef RETRO_ATOMIC_HAS_PTR
   slock_lock(thr->lock);
#endif
   l = mpsc_stack_drain(list);
#ifndef RETRO_ATOMIC_HAS_PTR
   slock_unlock(thr->lock);
#endif
   while (l)
   {
      mpsc_stack_node_t *next = l->next;
      l->next = oldest;
      oldest  = l;
      l       = next;
   }
   return (video_thread_async_load_t*)oldest;
}

/* thread -> user */
static void video_thread_reply(thread_video_t *thr, const thread_packet_t *pkt)
{
   if (thr->inline_reply)
   {
      if (thr->inline_reply != pkt)
         *thr->inline_reply = *pkt;
      return;
   }

   /* The mailbox is this thread's until the reply is published, and
    * the command is taken down before it is: the poster may send its
    * next one the moment it sees the reply. */
   thr->cmd_data  = *pkt;
   retro_atomic_store_relaxed_int(&thr->send_cmd, CMD_VIDEO_NONE);
   retro_atomic_store_release_int(&thr->reply_cmd, pkt->type);
   retro_eventcount_notify(&thr->reply_ec);
}

/* user -> thread. The poster slot is held: the mailbox is ours until
 * the command is published. */
static void video_thread_send_packet(thread_video_t *thr,
      const thread_packet_t *pkt)
{
   thr->cmd_data  = *pkt;
   retro_atomic_store_relaxed_int(&thr->reply_cmd, CMD_VIDEO_NONE);
   /* Counted from the send, not from the wait that follows it: the
    * video thread may take the command and ask for a call on this
    * thread before this thread has reached its wait. */
   retro_atomic_fetch_add_int(&thr->waiter_call.waiters, 1);
   /* Published last: the video thread tests it, then reads cmd_data */
   retro_atomic_store_release_int(&thr->send_cmd, pkt->type);

   retro_eventcount_notify(&thr->work);
}

/* As video_thread_send_packet(), but drops the packet and reports
 * failure once the worker takes no more commands (CMD_FREE). The
 * poster slot is held, and CMD_FREE is a command sent under it, so
 * the worker cannot stop between the test and the send. */
static bool video_thread_send_packet_if_running(thread_video_t *thr,
      const thread_packet_t *pkt)
{
   if (!retro_atomic_load_acquire_int(&thr->worker_running))
      return false;
   video_thread_send_packet(thr, pkt);
   return true;
}

/* Commits a wait prepared on @ec. A main-thread waiter on Apple comes
 * up every millisecond to drain the cocoa main-thread trampoline, so
 * work the worker marshals back via cocoa_main_thread_sync() runs and
 * the handshake does not deadlock (the worker blocks on the main
 * thread while the main thread blocks on the reply). Pumping only the
 * trampoline's private mode keeps draw observers, timers and input
 * sources from running reentrantly under the wait. */
static void video_thread_commit_wait(retro_eventcount_t *ec, int key)
{
#ifdef __APPLE__
   if (sthread_is_main_thread())
   {
      void cocoa_main_thread_pump(void);
      retro_eventcount_commit_wait_timeout(ec, key, 1000);
      cocoa_main_thread_pump();
      return;
   }
#endif
   retro_eventcount_commit_wait(ec, key);
}

/* True when the caller is the video thread itself. A marshalled call
 * that reaches the wrapper from inside driver->frame() - the menu
 * drivers do this with set_viewport - must go to the driver directly:
 * sending a command from the thread that answers commands waits on
 * itself forever. */
static bool video_thread_is_self(thread_video_t *thr)
{
   return thr->thread
       && sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id();
}

static bool video_thread_reply_ready(thread_video_t *thr,
      const thread_packet_t *pkt)
{
   return    retro_atomic_load_acquire_int(&thr->reply_cmd) == (int)pkt->type
          || retro_atomic_load_acquire_int(&thr->waiter_call.pending);
}

/* user -> thread */
static void video_thread_wait_reply(thread_video_t *thr, thread_packet_t *pkt)
{
   VIDEO_THREAD_CMD_WAIT_ENTER(thr);
   for (;;)
   {
      int key;
      if (retro_atomic_load_acquire_int(&thr->reply_cmd) == (int)pkt->type)
         break;
      if (retro_atomic_load_acquire_int(&thr->waiter_call.pending))
      {
         /* The video thread needs this thread: run its call here, and
          * tell it. */
         retro_atomic_store_relaxed_int(&thr->waiter_call.pending, 0);
         thr->waiter_call.fn(thr->waiter_call.data);
         retro_atomic_store_release_int(&thr->waiter_call.done, 1);
         retro_eventcount_notify(&thr->reply_ec);
         continue;
      }
      key = retro_eventcount_prepare_wait(&thr->reply_ec);
      if (video_thread_reply_ready(thr, pkt))
      {
         retro_eventcount_cancel_wait(&thr->reply_ec);
         continue;
      }
      video_thread_commit_wait(&thr->reply_ec, key);
   }
   retro_atomic_fetch_sub_int(&thr->waiter_call.waiters, 1);
   VIDEO_THREAD_CMD_WAIT_LEAVE(thr);

   *pkt               = thr->cmd_data;
   thr->cmd_data.type = CMD_VIDEO_NONE;
}

/* user -> thread: take the poster slot. Waits while another thread's
 * command is in flight, until its reply has been consumed.
 *
 * A main-thread waiter pumps the cocoa trampoline here as it does in
 * video_thread_wait_reply(): the slot holder's command may itself be
 * blocked in cocoa_main_thread_sync() waiting on the main thread, so a
 * plain wait here would close the cycle.
 *
 * The slot is counted rather than exclusive so that a re-entry from the
 * owning thread does not deadlock on itself. That is the only thing the
 * depth buys: a command posted from inside the trampoline while the
 * worker is blocked in cocoa_main_thread_sync() has nobody to service
 * it and overwrites the mailbox under the outstanding command, which is
 * the same failure this slot exists to prevent. Nested posting is a bug
 * in the caller, not a supported path. */
static void video_thread_user_acquire(thread_video_t *thr)
{
   uintptr_t self = sthread_get_current_thread_id();

   /* Only this thread ever stores its own id here. */
   if ((uintptr_t)retro_atomic_load_acquire_size(&thr->user_owner) != self)
   {
      for (;;)
      {
         int key;
         if (retro_atomic_cas_int(&thr->user_busy, 0, 1))
            break;
         key = retro_eventcount_prepare_wait(&thr->user_ec);
         if (!retro_atomic_load_acquire_int(&thr->user_busy))
         {
            retro_eventcount_cancel_wait(&thr->user_ec);
            continue;
         }
         video_thread_commit_wait(&thr->user_ec, key);
      }
      retro_atomic_store_release_size(&thr->user_owner, (size_t)self);
   }
   thr->user_depth++;
}

static void video_thread_user_release(thread_video_t *thr)
{
   if (--thr->user_depth == 0)
   {
      retro_atomic_store_release_size(&thr->user_owner, 0);
      retro_atomic_store_release_int(&thr->user_busy, 0);
      retro_eventcount_notify(&thr->user_ec);
   }
}

/* user -> thread */
static bool video_thread_handle_packet(thread_video_t *thr,
      thread_packet_t *pkt);

static void video_thread_tex_retire_run(thread_video_t *thr,
      video_thread_tex_retire_t *list);
static void video_thread_lend_forget(thread_video_t *thr, uintptr_t id);

/* The producer owns the unpublished slot until commit. Do not call out
 * or reenter the queue while filling it. */
static thread_packet_t *video_thread_defer_begin(thread_video_t *thr,
      int *head, int *tail)
{
   if (     !thr->thread
         || sthread_get_thread_id(thr->thread)
            == sthread_get_current_thread_id())
      return NULL;

   if (     !thr->deferred
         || !retro_atomic_load_acquire_int(&thr->worker_running))
      return NULL;

   *head = retro_atomic_load_acquire_int(&thr->deferred_head);
   *tail = retro_atomic_load_acquire_int(&thr->deferred_tail);
   if (*head - *tail >= VIDEO_THREAD_DEFERRED_MAX)
      return NULL;

   return &thr->deferred[*head & (VIDEO_THREAD_DEFERRED_MAX - 1)];
}

static void video_thread_defer_commit(thread_video_t *thr, int head, int tail)
{
   retro_atomic_store_release_int(&thr->deferred_head, head + 1);

   /* A nonempty ring cannot sleep before draining this packet. */
   if (head == tail)
      retro_eventcount_notify(&thr->work);
}

/* The consumer owns each packet and its reply until slot retirement. */
static void video_thread_run_deferred(thread_video_t *thr)
{
   thread_packet_t *saved_reply;
   int head, tail;

   if (!thr->deferred)
      return;

   /* The empty check is one load of the producer's index: no lock, and
    * nothing copied, on a pass with nothing queued. */
   tail = retro_atomic_load_acquire_int(&thr->deferred_tail);
   if ((head = retro_atomic_load_acquire_int(&thr->deferred_head)) == tail)
      return;

   saved_reply       = thr->inline_reply;
   /* Run where they lie: the producer cannot reuse a slot before tail
    * says it is free, which is after the packet has run. */
   for (; tail != head; tail++)
   {
      thread_packet_t *pkt =
            &thr->deferred[tail & (VIDEO_THREAD_DEFERRED_MAX - 1)];
      thr->inline_reply = pkt;
      video_thread_handle_packet(thr, pkt);
      retro_atomic_store_release_int(&thr->deferred_tail, tail + 1);
   }
   thr->inline_reply = saved_reply;
}

static void video_thread_send_and_wait_user_to_thread(thread_video_t *thr, thread_packet_t *pkt)
{
   GFX_INSTR_INC(GFX_INSTR_WRAPPER_CMD);
   /* On the video thread already - a wrapper entry point reached from
    * inside driver->frame(), as the menu drivers do with set_viewport -
    * the command runs here and now. Sending it would wait for a reply
    * from the only thread that could give one. The reply lands in the
    * caller's packet, leaving the mailbox to whatever the main thread
    * may have sent meanwhile. */
   if (video_thread_is_self(thr))
   {
      /* Saved and put back, not cleared: this can be reached from
       * inside another packet's handler, and leaving NULL behind would
       * send that one's reply to the mailbox - where it would answer,
       * or cancel, whatever the main thread is waiting on. */
      thread_packet_t *saved_reply = thr->inline_reply;
      thr->inline_reply            = pkt;
      video_thread_handle_packet(thr, pkt);
      thr->inline_reply            = saved_reply;
      return;
   }

   {
      /* The video thread may need the one context to answer; a main
       * thread holding it would wait for a reply that waits for it. */
      bool held = video_thread_hw_ctx_release(thr, false);
      video_thread_user_acquire(thr);
      video_thread_send_packet(thr, pkt);
      video_thread_wait_reply(thr, pkt);
      video_thread_user_release(thr);
      if (held)
         video_thread_hw_ctx_take(thr, false);
   }
}

void video_thread_main_pump(void)
{
#ifdef __APPLE__
   void cocoa_main_thread_pump(void);
   cocoa_main_thread_pump();
#endif
}

/* The wrapper instance, captured on the main thread at init and
 * cleared at free: the entry points below are callable from the
 * video thread itself (fonts and textures live there under the
 * wrapper), and they reach the wrapper through this capture, never
 * through the video singleton's getter. Pointer-stable for exactly
 * the window in which the video thread exists. */
static thread_video_t *video_thread_thr_capture;

/* The core's thread takes the one context around the core's work and
 * gives it up between, so the video thread can draw while the core is
 * not running (the menu over a paused core). No-ops without a ring
 * that hands off. */
void video_thread_core_context_take(void)
{
   thread_video_t *thr = video_thread_thr_capture;
   if (thr)
      video_thread_hw_ctx_take(thr, false);
}

void video_thread_core_context_release(void)
{
   thread_video_t *thr = video_thread_thr_capture;
   if (thr)
      video_thread_hw_ctx_release(thr, false);
}


/* The instance video_thread_free() is tearing down, for the length of
 * its CMD_FREE. The capture is cleared before that command is sent,
 * but the command is where the driver and the hardware ring are freed,
 * and both hand work back to the main thread from inside it - the ring
 * gives up the core's GL context there, which only the thread holding
 * it can do. With only the capture to go by, that call found no
 * wrapper and was dropped without a word: the context stayed current
 * on the main thread, and the video thread's own teardown then tried
 * to take it - fatal on GLX (BadAccess), a failed wglMakeCurrent and a
 * context that cannot be deleted on WGL. */
static thread_video_t *video_thread_thr_freeing;

void video_thread_call_on_waiter(void (*fn)(void *data), void *data)
{
   thread_video_t *thr = video_thread_thr_capture;
   if (!fn)
      return;
   if (!thr)
      thr = video_thread_thr_freeing;
   /* No wrapper at all: the call is the caller's to make, as it is in
    * a build without threads. Never dropped. */
   if (!thr)
   {
      fn(data);
      return;
   }
   if (!video_driver_thread_wrapper_active() || !video_thread_is_self(thr))
   {
      fn(data);
      return;
   }
   /* A command in flight has a poster that waits for its reply, which
    * only this thread gives: it stays in its wait until then. */
   if (!retro_atomic_load_acquire_int(&thr->waiter_call.waiters))
   {
      /* No one to hand it to: the call runs here, as it always did. */
      fn(data);
      return;
   }
   thr->waiter_call.fn      = fn;
   thr->waiter_call.data    = data;
   retro_atomic_store_relaxed_int(&thr->waiter_call.done, 0);
   retro_atomic_store_release_int(&thr->waiter_call.pending, 1);
   retro_eventcount_notify(&thr->reply_ec);
   for (;;)
   {
      int key;
      if (retro_atomic_load_acquire_int(&thr->waiter_call.done))
         break;
      key = retro_eventcount_prepare_wait(&thr->reply_ec);
      if (retro_atomic_load_acquire_int(&thr->waiter_call.done))
      {
         retro_eventcount_cancel_wait(&thr->reply_ec);
         break;
      }
      retro_eventcount_commit_wait(&thr->reply_ec, key);
   }
}

#ifdef HAVE_MENU
static void video_thread_menu_mem_update(thread_video_t *thr)
{
   const video_poke_interface_t *poke = thr->poke;
   unsigned i;
   unsigned align;
   unsigned dims = (unsigned)retro_atomic_load_acquire_int(
         &thr->texture.request_dims);
   size_t width = VIDEO_SCALE_W(dims);
   size_t height = VIDEO_SCALE_H(dims);
   size_t need;
   size_t row_pitch;

   if (!thr->driver_data || !poke || !poke->menu_mem_alloc
         || !poke->frame_mem_ready || !poke->frame_mem_free)
      return;
   if (!width || !height || width > (size_t)-1 / height / 4)
      return;
   align = poke->menu_mem_pitch_align ? poke->menu_mem_pitch_align : 1;
   if (     (align & (align - 1))
         || width * 4 > (size_t)-1 - (align - 1))
      return;
   row_pitch = (width * 4 + align - 1) & ~((size_t)align - 1);
   if (row_pitch > (size_t)-1 / height)
      return;
   need = row_pitch * height;
   if (thr->texture.refused_size != need)
      thr->texture.refused_size = 0;
   for (i = 0; i < VIDEO_THREAD_MENU_MEM; i++)
   {
      struct video_thread_menu_mem *m = &thr->texture.mem[i];
      int state = retro_atomic_load_acquire_int(&m->state);
      if (state == VIDEO_THREAD_MENU_GPU)
      {
         if (!poke->frame_mem_ready(thr->driver_data, m->id))
            continue;
         retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_READY);
         state = VIDEO_THREAD_MENU_READY;
      }
      if (state != VIDEO_THREAD_MENU_EMPTY && state != VIDEO_THREAD_MENU_READY)
         continue;
      if (!retro_atomic_cas_int(&m->state, state, VIDEO_THREAD_MENU_BUILD))
         continue;
      if (m->size < need && thr->texture.refused_size != need)
      {
         if (m->ptr)
            poke->frame_mem_free(thr->driver_data, m->id);
         m->id = 0;
         m->ptr = poke->menu_mem_alloc(thr->driver_data, need, &m->id);
         m->size = m->ptr ? need : 0;
         if (!m->ptr)
            thr->texture.refused_size = need;
      }
      m->pitch_align = align;
      retro_atomic_store_release_int(&m->state, m->ptr
            ? VIDEO_THREAD_MENU_READY : VIDEO_THREAD_MENU_EMPTY);
   }
}

/* CMD_FREE runs with the producer parked. */
static void video_thread_menu_mem_free(thread_video_t *thr)
{
   unsigned i;
   for (i = 0; i < VIDEO_THREAD_MENU_MEM; i++)
   {
      struct video_thread_menu_mem *m = &thr->texture.mem[i];
      if (m->ptr)
         thr->poke->frame_mem_free(thr->driver_data, m->id);
      m->ptr = NULL;
      m->size = 0;
      m->id = 0;
      retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_EMPTY);
   }
   for (i = 0; i < 3; i++)
      thr->texture.slot[i].mem = 0;
   retro_atomic_store_release_int(&thr->texture.request_dims, 0);
}
#endif

static void thread_update_driver_state(thread_video_t *thr)
{
   if (retro_atomic_load_acquire_int(&thr->aspect_ratio_pending))
   {
      int aspect = retro_atomic_exchange_int(&thr->aspect_ratio_pending, 0);
      if (thr->driver_data && thr->poke && thr->poke->set_aspect_ratio)
         thr->poke->set_aspect_ratio(thr->driver_data, (unsigned)(aspect - 1));
   }
#ifdef HAVE_MENU
   {
      struct video_thread_menu_texture *t;
      int enable;
      video_thread_menu_mem_update(thr);
      t = (struct video_thread_menu_texture*)
         retro_triple_buffer_take(&thr->texture.frames);
      enable = retro_atomic_load_acquire_int(&thr->texture.enable);
      if (t && thr->driver_data && thr->poke && thr->poke->set_texture_frame)
      {
         const void *pixels = t->frame;
         if (t->mem)
         {
            struct video_thread_menu_mem *m = &thr->texture.mem[t->mem - 1];
            pixels = m->ptr;
            retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_GPU);
            t->mem = 0;
         }
         thr->poke->set_texture_frame(thr->driver_data,
               pixels, t->rgb32, t->dims, t->alpha);
      }
      if (thr->driver_data && thr->poke && thr->poke->set_texture_enable)
         thr->poke->set_texture_enable(thr->driver_data,
               (enable & VIDEO_THREAD_TEXTURE_ENABLE) != 0,
               (enable & VIDEO_THREAD_TEXTURE_FULL_SCREEN) != 0);
   }
#endif

#ifdef HAVE_OVERLAY
   /* Clear first, then read: see alpha in the header. Not while a
    * page is queued: the flag waits for it. */
   if (     !retro_atomic_load_acquire_int(&thr->overlay_pending)
         && retro_atomic_fetch_and_int(&thr->alpha_update, 0))
   {
      if (     thr->driver_data && thr->overlay && thr->overlay->set_alpha
            && thr->alpha)
      {
         int i;
         /* Only an image whose alpha changed is set: a driver may pay
          * per set (D3D10/11/12 map the sprite buffer for each). */
         for (i = 0; i < (int)thr->alpha_mods; i++)
         {
            int bits = retro_atomic_load_relaxed_int(&thr->alpha->mod[i]);
            if (!thr->alpha_reset && thr->alpha->applied[i] == bits)
               continue;
            thr->alpha->applied[i] = bits;
            thr->overlay->set_alpha(thr->driver_data, i,
                  video_thread_bits_float(bits));
         }
         thr->alpha_reset = false;
      }
   }
#endif

   if (retro_atomic_exchange_int(&thr->apply_state_changes, 0))
   {
      if (thr->driver_data && thr->poke && thr->poke->apply_state_changes)
         thr->poke->apply_state_changes(thr->driver_data);
   }
}

static void video_thread_views_apply(thread_video_t *thr, unsigned count)
{
   thr->views_count       = count;
   thr->views_shrink_left = 0;
   if (thr->driver_data && thr->poke && thr->poke->set_view_count)
      thr->poke->set_view_count(thr->driver_data, count);
}

/* A frame queued before the count shrank draws with its own map's
 * views, as it would unthreaded, so the driver takes a smaller count
 * after the frames older than the command. The main thread pushes them
 * and is waiting in the send: they are the one claimed and the ones
 * pending. A grow parses the shader preset, which needs the main
 * thread waiting, so it applies now. */
static void video_thread_set_view_count(thread_video_t *thr,
      unsigned count)
{
   const video_views_redraw_t *held =
      &((video_thread_private_t*)thr)->retained_views;
   int st         = video_thread_ring_load(thr);
   unsigned older = VIDEO_THREAD_RING_BUSY_OF(st)
      + VIDEO_THREAD_RING_PENDING_OF(st);
   if (count < thr->views_count
         && (older || (held->presented && held->core.num_views > count)))
   {
      thr->views_shrink_to   = count;
      thr->views_shrink_left = older ? older : 1;
   }
   else
      video_thread_views_apply(thr, count);
}

/* The caller owns the packet until reply or deferred-slot retirement.
 * Returns true when video_thread_loop should quit. */
static bool video_thread_handle_packet(
      thread_video_t *thr,
      thread_packet_t *pkt)
{
   switch (pkt->type)
   {
      case CMD_INIT:
         if (thr->driver && thr->driver->init)
         {
            thr->driver_data = thr->driver->init(&thr->info);
            video_driver_release_kept_windows();
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
            /* and a main window kept on this thread that init did not
             * take: a driver of another kind (SDL) never takes it, and
             * its own keep replaces the hook that would let it go. Not
             * when a failed init kept its window and so held the thread:
             * stopping it would join this one. */
            if (!video_thread_host_is_held())
               win32_window_release_kept();
#endif
            if (thr->driver_data && thr->driver->poke_interface)
               thr->driver->poke_interface(thr->driver_data,
                     &thr->frame.mem_poke);
            video_thread_mem_provision(thr);
            if (thr->driver_data && thr->driver->viewport_info)
            {
               struct video_viewport vp;
               vp.pos  = VIDEO_POS_PACK(0, 0);
               vp.dims = vp.full_dims = 0;
               thr->driver->viewport_info(thr->driver_data, &vp);
               video_thread_publish_vp(thr, &vp);
            }
#ifdef HAVE_OVERLAY
            /* Taken here, on the thread that reads it: the frame path
             * and the overlay commands both run on this one, and a
             * driver hands back a table of its own that outlives the
             * call. Taking it from the main thread instead is a write
             * against those reads with nothing between them. */
            thr->overlay = NULL;
            if (thr->driver_data && thr->driver->overlay_interface)
               thr->driver->overlay_interface(thr->driver_data,
                     &thr->overlay);
#endif
            /* Drivers that have handed the OSD font lifecycle up get
             * it created here rather than in video_driver.c, because
             * this runs on the video thread that owns the graphics
             * context. Unmigrated drivers still do it themselves,
             * also from here, inside their own init(). */
            if (     thr->driver_data
                  && thr->driver->font_backend)
               font_driver_init_osd(thr->driver_data, &thr->info,
                     true, thr->driver->font_backend);
         }
         else
            thr->driver_data = NULL;
         pkt->data.b = thr->driver_data && video_thread_bind_initial_slots(thr);
         video_thread_reply(thr, pkt);
         break;

      case CMD_FREE:
         video_thread_movie_discard(&thr->frame.slot[0].movie);
         video_thread_movie_discard(&thr->frame.slot[1].movie);
         /* Before the driver goes: the font owns GPU objects created
          * against it, and this is the thread they belong to. */
         if (     thr->driver
               && thr->driver->font_backend)
            font_driver_free_osd_for(thr->driver_data);
         /* No frame will age what this thread retired */
         font_driver_free_pending(true);
         /* Textures unloaded since the last frame are still waiting
          * for a frame that will never come. The driver does not know
          * them - a loaded texture is the caller's handle, not a
          * driver object - so it would not take them with it: they
          * go through the driver now, on its thread, while it is
          * still here. No frame is in flight: this is the last
          * command, after the ring drained. */
         {
            unsigned i;
            video_thread_tex_retire_t *l;
            for (i = 0; i < 2; i++)
            {
               l                             = (video_thread_tex_retire_t*)
                  thr->frame.slot[i].tex_retire;
               thr->frame.slot[i].tex_retire = NULL;
               video_thread_tex_retire_run(thr, l);
            }
            l = (video_thread_tex_retire_t*)mpsc_stack_drain(&thr->tex_retire);
            video_thread_tex_retire_run(thr, l);
         }
         /* Uploads not delivered yet hold a texture of this driver's
          * that nobody will ever unload: their done() is answered with
          * 0 after the join, so the texture goes back to the driver
          * here. A load's new texture, and an update's, run or not:
          * its poster lets go of its texture only in that done(). */
         {
            unsigned i;
            for (i = 0; i < 2; i++)
            {
               /* Taken off the list and put back in the same order,
                * for the teardown after the join */
               mpsc_stack_t *list = i ? &thr->async.in : &thr->async.out;
               video_thread_async_load_t *n = video_thread_async_take(thr,
                     list);
               while (n)
               {
                  video_thread_async_load_t *next =
                     VIDEO_THREAD_ASYNC_NEXT(n);
                  if (     (   n->kind == VIDEO_THREAD_ASYNC_UPDATE
                            || (!i && (   n->kind == VIDEO_THREAD_ASYNC_LOAD
                                       || n->kind == VIDEO_THREAD_ASYNC_COVERAGE
                                       || n->made)))
                        && n->handle
                        && thr->poke && thr->poke->unload_texture
                        && thr->driver_data)
                     thr->poke->unload_texture(thr->driver_data, false,
                           n->handle);
                  n->handle = 0;
                  video_thread_async_push(thr, list, n);
                  n = next;
               }
            }
         }
         /* The lent memory goes with the driver, as does its frame
          * memory */
         video_thread_lend_forget(thr, 0);
         video_thread_mem_unprovision(thr);
#ifdef HAVE_MENU
         video_thread_menu_mem_free(thr);
#endif
         /* The hardware ring's fences belong to the device. */
         video_thread_hw_free(thr);
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
         gfx_music_gpu_lost();
#endif
         if (thr->driver_data && thr->driver && thr->driver->free)
            thr->driver->free(thr->driver_data);
         thr->driver_data = NULL;
         /* The last command this thread takes */
         retro_atomic_store_release_int(&thr->worker_running, 0);
         video_thread_reply(thr, pkt);
         return true;

      case CMD_SET_ROTATION:
         if (thr->driver_data && thr->driver && thr->driver->set_rotation)
            thr->driver->set_rotation(thr->driver_data, pkt->data.i);
         video_thread_reply(thr, pkt);
         break;

      case CMD_SET_VIEWPORT:
         if (thr->driver_data && thr->driver && thr->driver->set_viewport)
            thr->driver->set_viewport(thr->driver_data,
                  pkt->data.set_viewport.dims,
                  pkt->data.set_viewport.force_full,
                  pkt->data.set_viewport.allow_rotate);
         video_thread_reply(thr, pkt);
         break;

      case CMD_SET_NONBLOCK:
         /* The swapchain lives on this thread; swap interval and
          * adaptive vsync are its settings and have to be applied here. */
         if (thr->driver_data && thr->driver && thr->driver->set_nonblock_state)
            thr->driver->set_nonblock_state(thr->driver_data,
                  pkt->data.nonblock.nonblock,
                  pkt->data.nonblock.adaptive_vsync,
                  pkt->data.nonblock.swap_interval);
         video_thread_reply(thr, pkt);
         break;

      case CMD_READ_VIEWPORT:
      case CMD_READ_VIEWPORT_HDR:
         if (thr->driver_data && thr->driver && thr->driver->viewport_info
               && (pkt->type == CMD_READ_VIEWPORT_HDR
                  ? thr->driver->read_viewport_hdr != NULL
                  : thr->driver->read_viewport != NULL))
         {
            struct video_viewport vp;

            vp.pos         = VIDEO_POS_PACK(0, 0);
            vp.dims        = 0;
            vp.full_dims   = 0;

            thr->driver->viewport_info(thr->driver_data, &vp);
            if (     vp.pos == (unsigned)retro_atomic_load_acquire_int(
                        &thr->read_vp[VIDEO_THREAD_VP_POS])
                  && vp.dims == (unsigned)retro_atomic_load_acquire_int(
                        &thr->read_vp[VIDEO_THREAD_VP_WH])
                  && vp.full_dims == (unsigned)retro_atomic_load_acquire_int(
                        &thr->read_vp[VIDEO_THREAD_VP_FULL_WH]))
            {
               /* We can read safely
                *
                * read_viewport() in GL driver calls
                * 'cached frame render' to be able to read from
                * back buffer.
                *
                * This means frame() callback in threaded wrapper will
                * be called from this thread, causing a timeout, and
                * no frame to be rendered.
                *
                * video_thread_frame() sees that it is on this thread
                * and renders straight through. */
               if (pkt->type == CMD_READ_VIEWPORT_HDR)
                  pkt->data.b = thr->driver->read_viewport_hdr(thr->driver_data,
                        pkt->data.hdr_viewport.buffer, thr->is_idle,
                        pkt->data.hdr_viewport.metadata);
               else
                  pkt->data.b = thr->driver->read_viewport(thr->driver_data,
                        (uint8_t*)pkt->data.v, thr->is_idle);
            }
            else
            {
               /* Viewport dimensions changed right after main
                * thread read the async value. Cannot read safely. */
               pkt->data.b = false;
            }
         }
         else
            pkt->data.b = false;
         video_thread_reply(thr, pkt);
         break;

      case CMD_SET_SHADER:
         if (thr->driver_data && thr->driver && thr->driver->set_shader)
            pkt->data.b = thr->driver->set_shader(thr->driver_data,
               pkt->data.set_shader.type, pkt->data.set_shader.path);
         else
            pkt->data.b = false;
         if (pkt->data.b)
            video_thread_mapping_prepare(thr);
         video_thread_reply(thr, pkt);
         break;

      case CMD_SET_SHADER_OFF:
         if (thr->driver_data && thr->driver && thr->driver->set_shader)
         {
            if (thr->driver->set_shader(thr->driver_data,
                     pkt->data.set_shader.type, NULL))
               video_thread_mapping_prepare(thr);
            else
               RARCH_ERR("[Video] Could not turn the shader off.\n");
         }
         retro_atomic_fetch_add_int(&thr->shader_offs, -1);
         video_thread_reply(thr, pkt);
         break;

      case CMD_SHADER_LOAD_BEGIN:
         {
            shader_load_deferred_t *d = (shader_load_deferred_t*)pkt->data.v;
            if (!d->lent && !d->begin_offers_away)
               video_driver_shader_deferred_take(d, true);
            pkt->data.b = thr->driver_data && thr->driver
               && thr->driver->shader_load_begin
               && thr->driver->shader_load_begin(thr->driver_data, d);
            if (d->lent || d->begin == SHADER_LOAD_BEGIN_POSTED)
            {
               /* posted: the answer is the state this publishes */
               d->state = pkt->data.b
                  ? SHADER_LOAD_COMPILING : SHADER_LOAD_FAILED;
               retro_atomic_store_release_int(&d->busy, 0);
            }
         }
         video_thread_reply(thr, pkt);
         break;

      case CMD_SHADER_LOAD_STEP:
         {
            shader_load_deferred_t *d = (shader_load_deferred_t*)pkt->data.v;
            /* The main thread asked for the load to end: the writes the
             * driver's step reads as that are made here, on its thread. */
            bool cancel = retro_atomic_load_acquire_int(&d->cancel) != 0;
            /* a main load's cancel beside a screen preset's load */
            bool skip_offers = cancel && d->offers_away;
            if (cancel && retro_atomic_load_acquire_int(&d->builds))
            {
               /* a step posted ahead of the cancel: tasks still build into
                * what it would free, and the main thread asks again once
                * they are through */
               pkt->data.b = true;
               retro_atomic_store_release_int(&d->busy, 0);
               video_thread_reply(thr, pkt);
               break;
            }
            if (     cancel
                  && (     d->lent
                        || d->begin == SHADER_LOAD_BEGIN_POSTED
                        || d->next)
                  && d->state != SHADER_LOAD_COMPILING)
            {
               /* ended before its cancel: nothing left to end */
               pkt->data.b = false;
               retro_atomic_store_release_int(&d->busy, 0);
               video_thread_reply(thr, pkt);
               break;
            }
            if (cancel)
            {
               d->current_pass = d->total_passes;
               d->state        = SHADER_LOAD_FAILED;
            }
            if (!skip_offers)
               video_driver_shader_deferred_take(d, false);
            if (thr->driver_data && thr->driver && thr->driver->shader_load_step)
               pkt->data.b = thr->driver->shader_load_step(thr->driver_data, d);
            else
            {
               d->state   = SHADER_LOAD_FAILED;
               pkt->data.b = false;
            }
            if (!pkt->data.b && !skip_offers)
               video_driver_shader_deferred_take(d, true);
            if (d->state == SHADER_LOAD_DONE)
               video_thread_mapping_prepare(thr);
            /* publishes the step's writes to the main thread's tick */
            retro_atomic_store_release_int(&d->busy, 0);
         }
         video_thread_reply(thr, pkt);
         break;

      case CMD_SUPPRESS_SCREENSAVER:
         /* The inhibit belongs to the window, and the window to this
          * thread. */
         if (thr->driver_data && thr->driver && thr->driver->suppress_screensaver)
            pkt->data.b = thr->driver->suppress_screensaver(thr->driver_data,
                  pkt->data.b);
         else
            pkt->data.b = false;
         video_thread_reply(thr, pkt);
         break;

#ifdef HAVE_OVERLAY
      case CMD_OVERLAY_ENABLE:
         if (thr->driver_data && thr->overlay && thr->overlay->enable)
            thr->overlay->enable(thr->driver_data, pkt->data.b);
         video_thread_reply(thr, pkt);
         break;

      case CMD_OVERLAY_LOAD:
      case CMD_OVERLAY_LOAD_TEXTURES:
         {
            unsigned num = pkt->data.image.num;
            bool queued  = pkt->data.image.queued;
            bool ok;

            if (!thr->driver_data || !thr->overlay)
               ok = false;
            else if (pkt->type == CMD_OVERLAY_LOAD_TEXTURES)
               ok = thr->overlay->load_textures
                  && thr->overlay->load_textures(thr->driver_data,
                        pkt->data.image.textures, num);
            else
               ok = thr->overlay->load
                  && thr->overlay->load(thr->driver_data,
                        pkt->data.image.data, num);

            /* The block the page needs, from here on the apply's */
            if (pkt->data.image.alpha)
            {
               free(thr->alpha);
               thr->alpha = pkt->data.image.alpha;
            }
            thr->overlay_count = ok ? num : 0;
            thr->alpha_mods    = thr->alpha && ok
               ? (num < thr->alpha->cap ? num : thr->alpha->cap) : 0;
            /* Whatever the driver holds now, it is not alpha_applied. */
            thr->alpha_reset = true;

            retro_atomic_store_release_int(&thr->overlay_answer, ok);
            if (queued)
            {
               /* After the answer: a reader that sees none pending
                * sees it. Nothing of the copy is read past here. */
               retro_atomic_fetch_add_int(&thr->overlay_pending, -1);
               break;
            }
            pkt->data.b = ok;

         }
         video_thread_reply(thr, pkt);
         break;

      case CMD_OVERLAY_TEX_GEOM:
         if (     thr->driver_data && thr->overlay && thr->overlay->tex_geom
               && pkt->data.rect.index < thr->overlay_count)
            thr->overlay->tex_geom(thr->driver_data,
                  pkt->data.rect.index,
                  pkt->data.rect.x,
                  pkt->data.rect.y,
                  pkt->data.rect.w,
                  pkt->data.rect.h);
         video_thread_reply(thr, pkt);
         break;

      case CMD_OVERLAY_TINT:
         if (thr->driver_data && thr->overlay && thr->overlay->set_tint
               && pkt->data.tint.index < thr->overlay_count)
            thr->overlay->set_tint(thr->driver_data, pkt->data.tint.index,
                  pkt->data.tint.rgb);
         video_thread_reply(thr, pkt);
         break;

      case CMD_OVERLAY_VERTEX_GEOM:
         if (     thr->driver_data && thr->overlay
               && thr->overlay->vertex_geom
               && pkt->data.rect.index < thr->overlay_count)
         {
            if (pkt->data.rect.radians && thr->overlay->vertex_rotate)
               thr->overlay->vertex_rotate(thr->driver_data,
                     pkt->data.rect.index, pkt->data.rect.x, pkt->data.rect.y,
                     pkt->data.rect.w, pkt->data.rect.h, pkt->data.rect.radians);
            else
               thr->overlay->vertex_geom(thr->driver_data,
                     pkt->data.rect.index, pkt->data.rect.x, pkt->data.rect.y,
                     pkt->data.rect.w, pkt->data.rect.h);
         }
         video_thread_reply(thr, pkt);
         break;

      case CMD_OVERLAY_FULL_SCREEN:
         if (thr->driver_data && thr->overlay && thr->overlay->secondary_display)
            thr->overlay->secondary_display(thr->driver_data, pkt->data.overlay_page.secondary);
         if (thr->driver_data && thr->overlay && thr->overlay->full_screen)
            thr->overlay->full_screen(thr->driver_data, pkt->data.overlay_page.full_screen);
         video_thread_reply(thr, pkt);
         break;
#endif

      case CMD_POKE_SET_VIDEO_MODE:
         if (thr->driver_data && thr->poke && thr->poke->set_video_mode)
            thr->poke->set_video_mode(thr->driver_data,
                  pkt->data.new_mode.dims,
                  pkt->data.new_mode.fullscreen);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_FILTERING:
         if (thr->driver_data && thr->poke && thr->poke->set_filtering)
            thr->poke->set_filtering(thr->driver_data,
                  pkt->data.filtering.index,
                  pkt->data.filtering.smooth,
                  pkt->data.filtering.ctx_scaling);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_FRAME_FORMAT:
         pkt->data.frame_format.ret =
               thr->driver_data && thr->poke && thr->poke->set_frame_format
            && thr->poke->set_frame_format(thr->driver_data,
                  pkt->data.frame_format.rgb32,
                  pkt->data.frame_format.input_scale);
         /* The slots may have grown into host memory: back into the
          * driver's, at the new size */
         video_thread_mem_provision(thr);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_VIEW_COUNT:
         video_thread_set_view_count(thr, (unsigned)pkt->data.i);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_GROW_VIEW_COUNT:
         thr->views_count       = (unsigned)pkt->data.i;
         thr->views_shrink_left = 0;
         thr->poke->grow_view_count(thr->driver_data, thr->views_count);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_HW_CONTEXT_DESTROYING:
         if (     thr->driver_data && thr->poke
               && thr->poke->hw_context_destroying)
            thr->poke->hw_context_destroying(thr->driver_data);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_HW_CONTEXT_DESTROYED:
         if (     thr->driver_data && thr->poke
               && thr->poke->hw_context_destroyed)
            thr->poke->hw_context_destroyed(thr->driver_data);
         video_thread_reply(thr, pkt);
         break;

      case CMD_FONT_INIT:
         if (pkt->data.font_init.method)
            pkt->data.font_init.return_value = pkt->data.font_init.method(
               pkt->data.font_init.font_driver,
               pkt->data.font_init.font_handle,
               pkt->data.font_init.video_data,
               pkt->data.font_init.font_path,
               pkt->data.font_init.font_size,
               pkt->data.font_init.backend,
               pkt->data.font_init.is_threaded
            );
         video_thread_reply(thr, pkt);
         break;

      case CMD_CUSTOM_COMMAND:
         if (pkt->data.custom_command.method)
         {
            /* The user thread is blocked in video_thread_wait_reply for
             * the whole of this call. On some platforms that waiter is a
             * higher-priority (e.g. main/UI) thread while this worker runs
             * at a lower scheduling class, so the wait is a priority
             * inversion; slock/scond do not propagate priority. Lift this
             * thread for the duration of the synchronous work (no-op where
             * unsupported), covering the heavy GPU uploads the custom
             * command path carries (texture/font resource commands). */
            void *qos_override = sthread_priority_override_begin();
            pkt->data.custom_command.return_value =
               pkt->data.custom_command.method(pkt->data.custom_command.data);
            sthread_priority_override_end(qos_override);
         }
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SHOW_MOUSE:
         if (thr->driver_data && thr->poke && thr->poke->show_mouse)
            thr->poke->show_mouse(thr->driver_data, pkt->data.b);
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_GRAB_MOUSE_TOGGLE:
         if (thr->driver_data && thr->poke && thr->poke->grab_mouse_toggle)
            thr->poke->grab_mouse_toggle(thr->driver_data);
         video_thread_reply(thr, pkt);
         break;

      case CMD_VIDEO_NONE:
         /* Never reply on no command. Possible deadlock if
          * thread sends command right after frame update. */
         break;

      case CMD_POKE_SET_HDR_MENU_NITS:
         if (thr->driver_data && thr->poke && thr->poke->set_hdr_menu_nits)
            thr->poke->set_hdr_menu_nits(
               thr->driver_data,
               pkt->data.hdr.menu_nits
            );
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_HDR_PAPER_WHITE_NITS:
         if (thr->driver_data &&
               thr->poke && thr->poke->set_hdr_paper_white_nits)
            thr->poke->set_hdr_paper_white_nits(
               thr->driver_data,
               pkt->data.hdr.paper_white_nits
            );
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_HDR_EXPAND_GAMUT:
         if (thr->driver_data && thr->poke && thr->poke->set_hdr_expand_gamut)
            thr->poke->set_hdr_expand_gamut(
               thr->driver_data,
               pkt->data.hdr.expand_gamut
            );
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_HDR_SCANLINES:
         if (thr->driver_data && thr->poke && thr->poke->set_hdr_scanlines)
            thr->poke->set_hdr_scanlines(
               thr->driver_data,
               pkt->data.hdr.scanlines
            );
         video_thread_reply(thr, pkt);
         break;

      case CMD_POKE_SET_HDR_SUBPIXEL_LAYOUT:
         if (thr->driver_data && thr->poke && thr->poke->set_hdr_subpixel_layout)
            thr->poke->set_hdr_subpixel_layout(
               thr->driver_data,
               pkt->data.hdr.subpixel_layout
            );

         video_thread_reply(thr, pkt);
         break;

      default:
         video_thread_reply(thr, pkt);
         break;
   }

   return false;
}

/* A 64-bit value across two int-wide slots, low half first. */
static void video_thread_stat_put64(retro_atomic_int_t *s, int lo, uint64_t v)
{
   retro_atomic_store_relaxed_int(&s[lo],     (int)(uint32_t)v);
   retro_atomic_store_relaxed_int(&s[lo + 1], (int)(uint32_t)(v >> 32));
}

static uint64_t video_thread_stat_get64(retro_atomic_int_t *s, int lo)
{
   uint32_t l = (uint32_t)retro_atomic_load_relaxed_int(&s[lo]);
   uint32_t h = (uint32_t)retro_atomic_load_relaxed_int(&s[lo + 1]);
   return ((uint64_t)h << 32) | l;
}

/* Publishes the statistics snapshot the overlay reads, and the
 * presenter's inputs display pacing takes from the same snapshot.
 * Video thread only, which is what keeps two publishes from
 * overlapping; it precedes the ring release, so a ring waiter that
 * sees the slot free has seen this snapshot. The two the main thread
 * feeds - core_time and display_pacing - are taken from the words it
 * publishes them in, at one frame's lag. */
static void video_thread_publish_stats(thread_video_t *thr)
{
   /* Even between publishes: this is publish seq / 2, into its copy */
   int seq               = retro_atomic_load_relaxed_int(&thr->stats_seq);
   retro_atomic_int_t *s = thr->stats[((unsigned)seq >> 1) & 1];
   int flags             =
        (thr->present_repeat       ? VIDEO_THREAD_STAT_F_PRESENT_REPEAT : 0)
      | (thr->phase_from_display   ? VIDEO_THREAD_STAT_F_PHASE_DISPLAY  : 0)
      | (thr->present_immediate    ? VIDEO_THREAD_STAT_F_PRESENT_IMMEDIATE : 0)
      | (thr->latency_from_display ? VIDEO_THREAD_STAT_F_LAT_DISPLAY    : 0)
      | (retro_atomic_load_relaxed_int(&thr->display_pacing_pub)
                                   ? VIDEO_THREAD_STAT_F_DISPLAY_PACING : 0);

   /* present_last() on the main thread answers with this */
   retro_atomic_store_release_int(&thr->repeat_group,
         thr->present_repeat ? (int)thr->present_group : 0);

   retro_atomic_store_relaxed_int(&thr->stats_seq,
         (int)((unsigned)seq + 1u));
   retro_atomic_thread_fence_release();
   retro_atomic_store_relaxed_int(&s[VIDEO_THREAD_STAT_FLAGS], flags);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_REPEATS_LO,
         thr->frames_repeated);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_LAT_AVG_LO,
         (uint64_t)thr->latency_avg);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_LAT_MAX_LO,
         (uint64_t)thr->latency_max);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_INPUT_AVG_LO,
         (uint64_t)thr->input_age_avg);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_INPUT_MAX_LO,
         (uint64_t)thr->input_age_max);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_CORE_LO,
         (uint64_t)(unsigned)retro_atomic_load_relaxed_int(&thr->core_time_us));
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_RENDER_LO,
         (uint64_t)thr->render_time);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_WAIT_LO,
         (uint64_t)thr->present_wait);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_FENCE_LO,
         (uint64_t)thr->fence_wait);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_LOCK_LO,
         (uint64_t)thr->lock_wait);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_SWAPS_LO,
         thr->video_st->swap_count);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_PERIOD_LO,
         (uint64_t)thr->present_period);
   video_thread_stat_put64(s, VIDEO_THREAD_STAT_NEXT_LO,
         (uint64_t)thr->next_present);
   retro_atomic_thread_fence_release();
   retro_atomic_store_release_int(&thr->stats_seq,
         (int)((unsigned)seq + 2u));
}

/* Video thread: the slot it was rendering is done with; the ring's
 * waiters - a paced push, a drain, a hardware-ring fence - re-test. */
static void video_thread_ring_complete(thread_video_t *thr)
{
   int st = video_thread_ring_load(thr);
   while (!retro_atomic_cas_int(&thr->frame.state, st,
            st & ~VIDEO_THREAD_RING_BUSY))
      st = video_thread_ring_load(thr);
   retro_eventcount_notify(&thr->frame.ring);
}

/* Read of the published statistics a caller asks for: the 64-bit
 * values whose low slots @slots names, into @vals, and the flags,
 * returned. Only those words are loaded - the display pacing hold reads
 * three of them every frame.
 *
 * From the last finished copy: with stats_seq at 2m (m publishes done)
 * or 2m + 1 (publish m being written to the other copy), that is
 * publish m - 1, in stats[(m + 1) & 1]. Nothing in flight is ever
 * waited out. The copy is next written by publish m + 1, which starts
 * by setting stats_seq to 2m + 3, so the read stands if stats_seq is
 * still at most 2m + 2 after it, and is taken again otherwise - only
 * when the reader was held up across a whole frame. Unsigned
 * differences, so the counter may wrap. Before any publish this reads
 * the zeroed copy, as the single copy did. */
static int video_thread_read_stats(thread_video_t *thr,
      const unsigned char *slots, uint64_t *vals, unsigned count)
{
   for (;;)
   {
      unsigned i;
      int flags;
      unsigned s1           = (unsigned)retro_atomic_load_acquire_int(
            &thr->stats_seq);
      retro_atomic_int_t *s = thr->stats[((s1 >> 1) + 1) & 1];
      flags = retro_atomic_load_relaxed_int(&s[VIDEO_THREAD_STAT_FLAGS]);
      for (i = 0; i < count; i++)
         vals[i] = video_thread_stat_get64(s, slots[i]);
      retro_atomic_thread_fence_acquire();
      if (   (unsigned)retro_atomic_load_relaxed_int(&thr->stats_seq)
           - (s1 & ~1u) <= 2)
         return flags;
   }
}

/* Video thread: how much a frame had to spare, for a driver whose
 * present waits for the vblank and comes back with the frame out.
 *
 * The hold aims the frame at its vblank with the drawing time and a
 * margin in hand - an eighth of the drawing time, half a millisecond
 * at least. For a present that queues, a frame a little late is seen
 * by nobody here. For one that waits it is seen exactly: the wait is
 * what the frame had to spare, and a wait of most of a period is a
 * frame that arrived after its vblank and sat out the next - a period
 * late on screen. Half a millisecond is not always there to be had: on
 * a loaded machine the video thread is not woken that fast, and every
 * frame missed.
 *
 * So the margin is learned from the waits:
 * - a frame that missed adds a millisecond, at once;
 * - while no frame misses, the least any frame had to spare over two
 *   seconds says whether there is too much: over a millisecond and a
 *   half, half of what is over a millisecond is given back.
 * Never below nothing - the hold's own margin stays - and never over a
 * quarter of a period. Only misses raise it, and only a present that
 * waits can show one: a swap that does not wait, whatever it reports,
 * is left as it was.
 *
 * And one miss does not end with itself. The thread sits in the missed
 * frame's swap until the next vblank, the core's next frame arrives in
 * that time and is drawn only when the swap comes back - just after
 * the vblank it was meant for, so it misses too, and so does every
 * frame after it: each one on time, each one a period late on screen,
 * for good. No margin gets out of that; one skipped period does. The
 * second miss in a row asks the hold for it, the way a queue that ran
 * a frame deep does (drain_pending), and the frames after go out on
 * their own vblank again. */
static void video_thread_margin_learn(thread_video_t *thr, retro_time_t waited)
{
   retro_time_t period = thr->present_period;
   retro_time_t now;
   int extra;

   /* Only while the hold is steering frames at the vblank. Without it
    * a present that waits simply waits out each period, which is no
    * miss. */
   if (period <= 0 || !retro_atomic_load_relaxed_int(&thr->display_pacing_pub))
      return;
   extra = retro_atomic_load_relaxed_int(&thr->margin_extra_us);
   now   = video_thread_vt_now(thr);

   if (waited > period / 2)
   {
      /* missed its vblank: the first of a run for want of margin, the
       * rest for being behind the first */
      if (++thr->miss_run == 1)
         extra += 1000;
      else if (!thr->drain_cooldown)
      {
         retro_atomic_store_release_int(&thr->drain_pending, 1);
         thr->drain_cooldown = 4;
      }
      thr->slack_min       = period;
      thr->slack_window_at = now;
   }
   else
   {
      thr->miss_run = 0;
      if (thr->slack_window_at <= 0)
      {
         thr->slack_min       = period;
         thr->slack_window_at = now;
      }
      if (waited < thr->slack_min)
         thr->slack_min = waited;
      if (now - thr->slack_window_at < 2000000)
         return;
      if (thr->slack_min > 1500)
         extra -= (int)((thr->slack_min - 1000) / 2);
      thr->slack_min       = period;
      thr->slack_window_at = now;
   }
   if (extra < 0)
      extra = 0;
   if (extra > (int)(period / 4))
      extra = (int)(period / 4);
   retro_atomic_store_release_int(&thr->margin_extra_us, extra);
}

/* Called on the video thread after a present. Sets when a repeat falls
 * due: a period after the display's own timestamp for that present when
 * the driver reports one, else after now; and never at or before now,
 * so a stale or late report cannot make the next wait fire at once. */
static void video_thread_schedule_next(thread_video_t *thr)
{
   retro_time_t now;
   retro_time_t base = 0;
   retro_time_t next;

   if (     (thr->present_timing_ask || thr->present_shown)
         && thr->driver_data && thr->poke && thr->poke->get_last_present_time)
      base = thr->poke->get_last_present_time(thr->driver_data);
   /* The callback can cross a display tick: compare against its return
    * time so a newly reported present is not mistaken for the future.
    * Held against the driver's own timestamp to the microsecond, so
    * this is the clock itself; and it is the reading the thread's
    * other instants are told from until the next present. */
   now                = cpu_features_get_time_usec();
   thr->vt_time       = now;
   thr->vt_mark       = CPU_FEATURES_MARK_WITH(now);
   thr->vt_usec_marks = CPU_FEATURES_USEC_TO_MARK(1);
   thr->phase_from_display = base > 0 && base <= now;
   if (!thr->phase_from_display)
      base = now;

   next = base + thr->present_period;
   if (thr->present_period > 0)
      while (next <= now)
         next += thr->present_period;
   thr->next_present = next;

   /* The present's end for the latency readout. The driver's report is
    * a vblank or swap that has already happened, and the frame just
    * queued goes out on the first one after it: that is next, on the
    * display's grid when the driver gave one, else on a grid laid from
    * the clock, which is an estimate and is labelled as one. The clock
    * after the present call is not an end at all - a present that
    * does not block returns in well under a millisecond, and a number
    * measured to there says nothing about when the frame is seen. */
   thr->last_present_end = thr->present_period > 0 ? next : now;
   /* Confirmed completion uses its display timestamp when available,
    * otherwise the return time. Consume it before any repeat. */
   if (thr->present_shown)
   {
      thr->last_present_end = thr->phase_from_display ? base : now;
      thr->present_shown    = false;
   }
}

/* Video thread: the record of slot @slot of texture @id lent, or -1 */
static int video_thread_lend_find(const thread_video_t *thr, uintptr_t id,
      const void *mem)
{
   int i;
   for (i = 0; i < VIDEO_THREAD_LEND_MAX; i++)
      if (     thr->lend[i].used && thr->lend[i].id == id
            && thr->lend[i].mem == mem)
         return i;
   return -1;
}

/* Video thread: an update from lent memory has left the GPU reading it */
static void video_thread_lend_mark(thread_video_t *thr, uintptr_t id,
      const void *pixels)
{
   int i = video_thread_lend_find(thr, id, pixels);
   if (i < 0 || retro_atomic_load_relaxed_int(&thr->lend[i].busy))
      return;
   retro_atomic_store_release_int(&thr->lend[i].busy, 1);
   if (thr->lend[i].refresh)
      thr->lend[i].mem = NULL;
   thr->lend_busy++;
}

/* Video thread: lend the slots an update asked for, now that the
 * texture streams. Pitch-aware producers receive the backend's rows;
 * other producers require packed rows. */
static void video_thread_lend_slots(thread_video_t *thr,
      video_thread_async_load_t *n, const struct texture_image *img)
{
   size_t pitch = (size_t)img->width * (img->fp16 ? 8 : 4);
   unsigned slot;
   n->lend_refresh = 0;
   for (slot = 0; slot < 2; slot++)
   {
      int i;
      void *mem;
      size_t actual = pitch;
      if (!(n->lend & (1u << slot)))
         continue;
      /* Asked again, as for a surface that took none of a partial
       * lend: the record there is */
      for (i = 0; i < VIDEO_THREAD_LEND_MAX; i++)
         if (     thr->lend[i].used && thr->lend[i].id == n->handle
               && thr->lend[i].slot == slot)
            break;
      if (i < VIDEO_THREAD_LEND_MAX)
      {
         if (!n->lend_padded && thr->lend[i].pitch != pitch)
            continue;
         n->lent_mem[slot] = thr->lend[i].mem;
         n->lent_pitch[slot] = thr->lend[i].pitch;
         n->lent_idx[slot] = (int8_t)i;
         if (thr->lend[i].refresh)
            n->lend_refresh |= (uint8_t)(1u << slot);
         continue;
      }
      for (i = 0; i < VIDEO_THREAD_LEND_MAX && thr->lend[i].used; i++) ;
      if (     i == VIDEO_THREAD_LEND_MAX
            || !(mem = thr->poke->texture_lend(thr->driver_data,
                  n->handle, slot, pitch, n->lend_padded ? &actual : NULL)))
         continue;
      thr->lend[i].mem  = mem;
      thr->lend[i].pitch = actual;
      thr->lend[i].row_pitch = pitch;
      thr->lend[i].id   = n->handle;
      thr->lend[i].slot = slot;
      thr->lend[i].used = true;
      thr->lend[i].refresh = thr->poke->texture_lend_per_write;
      thr->lend[i].padded = n->lend_padded != 0;
      retro_atomic_store_relaxed_int(&thr->lend[i].busy, 0);
      n->lent_mem[slot] = mem;
      n->lent_pitch[slot] = actual;
      n->lent_idx[slot] = (int8_t)i;
      if (thr->lend[i].refresh)
         n->lend_refresh |= (uint8_t)(1u << slot);
   }
}

/* Video thread: lent slots whose last update the GPU has finished
 * reading may be written again. Only while some are busy. */
static void video_thread_lend_poll(thread_video_t *thr)
{
   int i;
   for (i = 0; i < VIDEO_THREAD_LEND_MAX; i++)
      if (     thr->lend[i].used
            && retro_atomic_load_relaxed_int(&thr->lend[i].busy)
            && (     !thr->poke || !thr->poke->texture_lend_ready
                  || !thr->driver_data
                  || thr->poke->texture_lend_ready(thr->driver_data,
                     thr->lend[i].id, thr->lend[i].slot)))
      {
         if (thr->lend[i].refresh)
         {
            size_t pitch = thr->lend[i].row_pitch;
            thr->lend[i].mem = thr->poke && thr->poke->texture_lend
               ? thr->poke->texture_lend(thr->driver_data,
                     thr->lend[i].id, thr->lend[i].slot,
                     thr->lend[i].row_pitch,
                     thr->lend[i].padded ? &pitch : NULL) : NULL;
            thr->lend[i].pitch = pitch;
         }
         retro_atomic_store_release_int(&thr->lend[i].busy, 0);
         thr->lend_busy--;
      }
}

/* Video thread: the texture @id is going, and its lent memory with it;
 * 0 forgets every record (the driver is going) */
static void video_thread_lend_forget(thread_video_t *thr, uintptr_t id)
{
   int i;
   for (i = 0; i < VIDEO_THREAD_LEND_MAX; i++)
      if (thr->lend[i].used && (!id || thr->lend[i].id == id))
      {
         if (retro_atomic_load_relaxed_int(&thr->lend[i].busy))
            thr->lend_busy--;
         retro_atomic_store_release_int(&thr->lend[i].busy, 0);
         thr->lend[i].used = false;
         thr->lend[i].mem  = NULL;
         thr->lend[i].id   = 0;
      }
}

/* Only combine adjacent immutable sprites already in this drain.
 * Never wait for more work. Keep the compact kind on success so a
 * filter change before completion can resubmit the same bytes. */
static unsigned video_thread_load_masks(thread_video_t *thr,
      video_thread_async_load_t *first, uintptr_t *ids)
{
   struct texture_image images[8];
   video_thread_async_load_t *n = first;
   unsigned count = 0;
   bool compact = first->kind == VIDEO_THREAD_ASYNC_COVERAGE;
   unsigned kind = first->kind;
   while (n && n->kind == kind
         && n->filter == first->filter && count < ARRAY_SIZE(images))
   {
      const struct texture_image *img = (const struct texture_image*)n->img;
      if (count && img->width != images[0].width)
         break;
      images[count++] = *img;
      if (!compact)
         n->kind = VIDEO_THREAD_ASYNC_LOAD;
      n = VIDEO_THREAD_ASYNC_NEXT(n);
   }
   if (compact)
   {
      unsigned i;
      if (thr->driver_data && thr->poke && thr->poke->load_menu_masks
            && thr->poke->load_menu_masks(thr->driver_data, images, count, first->filter, ids, true))
         return count;
      n = first;
      for (i = 0; i < count; i++)
      {
         gfx_menu_mask_expand(&images[i]);
         n->kind = VIDEO_THREAD_ASYNC_LOAD;
         n = VIDEO_THREAD_ASYNC_NEXT(n);
      }
   }
   /* An isolated nearest-filtered sprite (e.g. a still Home landscape)
    * can also use single-channel storage. Do not retry a lone compact
    * mask that the driver already declined above. */
   if ((count > 1 || (!compact && first->filter == TEXTURE_FILTER_NEAREST))
         && thr->driver_data && thr->poke && thr->poke->load_menu_masks
         && thr->poke->load_menu_masks(thr->driver_data, images, count, first->filter, ids, false))
      return count;
   return 0;
}

/* Video thread: take the whole in list, upload each
 * node with the driver directly (this is the driver's thread), release
 * the image, and queue the handle for the main thread. */
static void video_thread_async_run(thread_video_t *thr)
{
   uintptr_t masks[8];
   unsigned mask_count = 0, mask_index = 0;
   video_thread_async_load_t *n;
   /* The driver to upload through, taken once for the batch. Both are
    * this thread's: they change only on it, through a command. */
   const video_poke_interface_t *poke;
   void                         *driver_data;

   /* Nearly every pass has nothing posted */
   if (!(n = video_thread_async_take(thr, &thr->async.in)))
      return;

   poke              = thr->poke;
   driver_data       = thr->driver_data;

   while (n)
   {
      video_thread_async_load_t *next = VIDEO_THREAD_ASYNC_NEXT(n);
      if (n->kind == VIDEO_THREAD_ASYNC_IMPORT)
      {
         enum video_texture_update r = VIDEO_TEXTURE_UPDATE_REFUSED;
         uintptr_t id                = n->handle;
         if (driver_data && poke && poke->import_texture)
         {
            r = VIDEO_TEXTURE_UPDATE_DONE;
            if (id && poke->prepare_import_texture)
               r = poke->prepare_import_texture(driver_data, id,
                     (const video_frame_import_t*)n->img);
            if (r == VIDEO_TEXTURE_UPDATE_DONE)
               r = poke->import_texture(driver_data, &id,
                     (const video_frame_import_t*)n->img, n->filter);
         }
         n->made    = (!n->handle && id && r != VIDEO_TEXTURE_UPDATE_REFUSED);
         n->dropped = (r == VIDEO_TEXTURE_UPDATE_DROPPED);
         n->handle  = (r == VIDEO_TEXTURE_UPDATE_REFUSED) ? 0 : id;
      }
      else if (n->kind == VIDEO_THREAD_ASYNC_UPDATE)
      {
         /* The handle is the poster's texture; it comes back as the
          * result so done() sees the same value on success, 0 when
          * the driver refused to update it in place. */
         enum video_texture_update r = VIDEO_TEXTURE_UPDATE_REFUSED;
         const struct texture_image *img =
               (const struct texture_image*)n->img;
         if (driver_data && poke && poke->update_texture)
            r = poke->update_texture(driver_data, n->handle, img, false);
         n->dropped = (r == VIDEO_TEXTURE_UPDATE_DROPPED);
         if (r == VIDEO_TEXTURE_UPDATE_DONE)
         {
            /* An update from lent memory leaves the GPU reading it */
            if (thr->lend_used)
               video_thread_lend_mark(thr, n->handle, img->pixels);
            if (n->lend && poke->texture_lend)
            {
               video_thread_lend_slots(thr, n, img);
               thr->lend_used = true;
            }
         }
         if (r == VIDEO_TEXTURE_UPDATE_REFUSED)
         {
            GFX_INSTR_INC(GFX_INSTR_TEX_UPDATE_REFUSED);
            n->handle = 0;
         }
         else
            GFX_INSTR_INC(n->dropped ? GFX_INSTR_TEX_UPDATE_DROPPED
                  : GFX_INSTR_TEX_UPDATE);
      }
      else if (n->kind == VIDEO_THREAD_ASYNC_JOB)
      {
         const video_thread_async_job_t *job
               = (const video_thread_async_job_t *)n->img;
         n->handle = job && job->run
               ? job->run(driver_data, poke, job->user) : 0;
      }
      else
      {
         const struct texture_image *ti =
               (const struct texture_image*)n->img;
         /* Counted here, on the thread that runs it: the synchronous
          * entry point counts its own, and a load posted through the
          * list never passes through it. */
         GFX_INSTR_INC(GFX_INSTR_TEX_LOAD);
         n->handle = 0;
         if (mask_index == mask_count && (n->kind == VIDEO_THREAD_ASYNC_MASK
                  || n->kind == VIDEO_THREAD_ASYNC_COVERAGE))
         {
            mask_count = video_thread_load_masks(thr, n, masks);
            mask_index = 0;
         }
         if (mask_index < mask_count)
            n->handle = masks[mask_index++];
         /* A payload the driver samples as it is; 0 if it no longer
          * does, and the poster decodes it */
         else if (ti && ti->compressed && !ti->pixels)
         {
            if (     driver_data && poke
                  && poke->load_texture_compressed
                  && poke->supports_texture_format
                  && poke->supports_texture_format(driver_data,
                        ti->compressed->format))
               n->handle = poke->load_texture_compressed(driver_data,
                     ti->compressed, false, n->filter);
         }
         else if (driver_data && poke && poke->load_texture)
            n->handle = poke->load_texture(driver_data,
                  n->img, false, n->filter);
      }
      if (n->release)
         n->release(n->img);
      n->img  = NULL;

      video_thread_async_push(thr, &thr->async.out, n);

      n = next;
   }
}

/* Main thread: deliver everything in the out list. Runs done() with
 * the lock released, so a done() that uploads or unloads a texture
 * is fine. */
static VIDEO_NOINLINE void video_thread_async_done(video_thread_async_load_t *n)
{
   while (n)
   {
      video_thread_async_load_t *next = VIDEO_THREAD_ASYNC_NEXT(n);
      /* done() may repost the node at once, which rewrites its link:
       * nothing of the node is read after the call. */
      GFX_INSTR_INC(GFX_INSTR_ASYNC_DONE);
      if (n->done)
         n->done(n->user, n->handle);
      n = next;
   }
}

static void video_thread_async_deliver(thread_video_t *thr)
{
   /* Nearly every frame has nothing to deliver */
   video_thread_async_load_t *n = video_thread_async_take(thr, &thr->async.out);
   if (n)
      video_thread_async_done(n);
}

/* Teardown, after the join: nothing else touches the lists now. Loads
 * never uploaded are released; every waiter learns of the handle 0,
 * since any real one died with the driver. */
static void video_thread_async_drop_all(thread_video_t *thr)
{
   video_thread_async_load_t *n = video_thread_async_take(thr,
         &thr->async.in);
   while (n)
   {
      video_thread_async_load_t *next = VIDEO_THREAD_ASYNC_NEXT(n);
      if (n->release && n->img)
         n->release(n->img);
      if (n->done)
         n->done(n->user, 0);
      n = next;
   }
   n = video_thread_async_take(thr, &thr->async.out);
   while (n)
   {
      video_thread_async_load_t *next = VIDEO_THREAD_ASYNC_NEXT(n);
      if (n->done)
         n->done(n->user, 0);
      n = next;
   }
}

bool video_thread_async_post(video_thread_async_load_t *n)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;

   if (!video_st->thread_wrapper_active || !n)
      return false;
   thr = (thread_video_t*)video_st->data;
   if (!thr || !thr->thread)
      return false;
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return false;

   GFX_INSTR_INC(GFX_INSTR_ASYNC_POST);

   if (!(retro_atomic_load_acquire_int(&thr->win_flags)
            & VIDEO_THREAD_WIN_ALIVE))
      return false;
   video_thread_async_push(thr, &thr->async.in, n);
   retro_eventcount_notify(&thr->work);
   return true;
}

bool video_thread_lend_ready(int idx)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (     idx < 0 || idx >= VIDEO_THREAD_LEND_MAX
         || !video_st->thread_wrapper_active
         || !(thr = (thread_video_t*)video_st->data))
      return true;
   return !retro_atomic_load_acquire_int(&thr->lend[idx].busy);
}

bool video_thread_lend_get(int idx, void **mem, size_t *pitch)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (     idx < 0 || idx >= VIDEO_THREAD_LEND_MAX || !mem || !pitch
         || !video_st->thread_wrapper_active
         || !(thr = (thread_video_t*)video_st->data)
         || retro_atomic_load_acquire_int(&thr->lend[idx].busy))
      return false;
   *mem = thr->lend[idx].mem;
   *pitch = thr->lend[idx].pitch;
   return true;
}

bool video_thread_texture_can_update(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (!video_st->thread_wrapper_active)
      return false;
   thr = (thread_video_t*)video_st->data;
   return thr && thr->poke && thr->poke->update_texture;
}

bool video_thread_is_video_thread(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (!video_st->thread_wrapper_active)
      return false;
   thr = (thread_video_t*)video_st->data;
   return thr && video_thread_is_self(thr);
}

const video_views_redraw_t *video_thread_retained_views(unsigned *dims)
{
   video_thread_private_t *priv = (video_thread_private_t*)video_state_get_ptr()->data;
   if (dims)
      *dims = priv->retained_dims;
   return priv->retained_valid ? &priv->retained_views : NULL;
}

bool video_thread_cached_replay_consumed(unsigned replay)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_thread_private_t *priv = (video_thread_private_t*)video_st->data;
   return video_st->thread_wrapper_active && priv
      && (unsigned)retro_atomic_load_acquire_int(&priv->consumed_replay) == replay;
}

/* The worker may finish an already claimed pool borrow, but the
 * producer does not wait for it or replace its descriptor. */
static bool video_thread_stock_withdraw(thread_video_t *thr)
{
   int loan = retro_atomic_load_acquire_int(&thr->frame.stock_loan);
   return loan == 0 || loan == VIDEO_THREAD_STOCK_CONSUMED || (loan > 0
         && retro_atomic_cas_int(&thr->frame.stock_loan, loan, 0));
}

enum video_thread_stock_replay video_thread_stock_claim(unsigned replay)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_thread_private_t *priv = (video_thread_private_t*)video_st->data;
   int loan;

   if (!video_st->thread_wrapper_active || !priv || priv->stock_replay != replay)
      return VIDEO_THREAD_STOCK_UPLOAD;
   loan = retro_atomic_load_acquire_int(&priv->base.frame.stock_loan);
   if (loan == VIDEO_THREAD_STOCK_CONSUMED)
      return VIDEO_THREAD_STOCK_REPEAT;
   if (loan == 0 || (loan > 0
         && retro_atomic_cas_int(&priv->base.frame.stock_loan, loan, 0)))
      return VIDEO_THREAD_STOCK_UPLOAD;
   return VIDEO_THREAD_STOCK_IN_FLIGHT;
}

void video_thread_stock_offer(const void *data, unsigned dims, size_t pitch,
      unsigned replay)
{
   video_thread_private_t *priv = (video_thread_private_t*)video_state_get_ptr()->data;
   thread_video_t *thr = (thread_video_t*)priv;
   unsigned bpp, height;
   int lent, mem;
   size_t row, room;
   uintptr_t ptr, base;

   if (!thr || !video_thread_stock_withdraw(thr) || (lent = thr->frame.lent) < 0)
      return;
   mem = lent == VIDEO_THREAD_LEND_SPARE ? thr->frame.spare_mem
      : thr->frame.slot[lent].mem;
   if (!video_thread_mem_writable(thr, mem))
      return;
   /* Only the normal ring owns the GPU's mapping through its fence. */
   if (thr->frame.mem[mem].id)
      return;
   ptr = (uintptr_t)data;
   base = (uintptr_t)thr->frame.mem[mem].ptr;
   bpp = thr->info.source_fp16 ? 8 : (thr->info.rgb32 ? 4 : 2);
   row = (size_t)VIDEO_SCALE_W(dims) * bpp;
   height = VIDEO_SCALE_H(dims);
   if (ptr < base || ptr - base >= thr->frame.buffer_size
         || !row || !height || pitch < row || pitch > UINT_MAX)
      return;
   room = thr->frame.buffer_size - (ptr - base);
   if (room < row || height - 1 > (room - row) / pitch)
      return;
   priv->stock_pixels = data;
   priv->stock_dims = dims;
   priv->stock_pitch = pitch;
   priv->stock_replay = replay;
   retro_atomic_store_release_int(&thr->frame.stock_loan, mem + 1);
}

const void *video_thread_stock_take(unsigned dims, size_t pitch, unsigned replay)
{
   video_thread_private_t *priv = (video_thread_private_t*)video_state_get_ptr()->data;
   thread_video_t *thr = (thread_video_t*)priv;
   int loan = retro_atomic_load_acquire_int(&thr->frame.stock_loan);
   if (loan <= 0 || !retro_atomic_cas_int(&thr->frame.stock_loan, loan, -loan))
      return NULL;
   if (priv->stock_replay == replay && priv->stock_dims == dims
         && priv->stock_pitch == pitch)
      return priv->stock_pixels;
   retro_atomic_store_release_int(&thr->frame.stock_loan, 0);
   return NULL;
}

void video_thread_stock_release(bool consumed)
{
   thread_video_t *thr = (thread_video_t*)video_state_get_ptr()->data;
   /* Release the buffer without losing the receipt for this ticket. */
   retro_atomic_store_release_int(&thr->frame.stock_loan,
         consumed ? VIDEO_THREAD_STOCK_CONSUMED : 0);
}

void video_thread_async_poll(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (!video_st->thread_wrapper_active)
      return;
   thr = (thread_video_t*)video_st->data;
   if (!thr)
      return;
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return;
   video_thread_async_deliver(thr);
}

static bool video_thread_convert(thread_video_t *thr,
      unsigned kind, const void **data,
      unsigned dims, unsigned *pitch, bool allow_lend)
{
   enum retro_pixel_format format;
   switch (kind)
   {
      case VIDEO_THREAD_CONVERT_0RGB1555:
         format = RETRO_PIXEL_FORMAT_0RGB1555;
         break;
      case VIDEO_THREAD_CONVERT_XRGB2101010:
         format = RETRO_PIXEL_FORMAT_XRGB2101010;
         break;
      default:
         return false;
   }
   return video_driver_convert_frame(thr->video_st, thr->poke,
         thr->driver_data, format, data, dims, pitch, allow_lend);
}

void video_thread_defer_convert(enum video_thread_convert kind)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;

   if (!video_st->thread_wrapper_active)
      return;
   if (!(thr = (thread_video_t*)video_st->data))
      return;
   thr->convert_next[video_thread_is_self(thr)] = (unsigned)kind;
}

#ifdef HAVE_VIDEO_FILTER
/* The software filter, on the thread that draws: a frame staged by
 * video_thread_defer_filter() arrives raw, in the core's format, with
 * the filter it was staged with. One replaced since is retired behind
 * the frames that name it (video_thread_retire_filter()). With *held
 * @buffer has the frame filtered already; set when it has it after. */
static void video_thread_filter(thread_video_t *lend_thr, void *filter,
      void *buffer, unsigned out_bpp, const void **data, unsigned *dims,
      unsigned *pitch, bool *held)
{
   unsigned out_dims = 0;
   unsigned out_pitch;
   void    *lent     = NULL;

   if (!*data || !filter || !buffer)
      return;

   rarch_softfilter_get_output_size((rarch_softfilter_t*)filter,
         &out_dims, *dims);
   out_pitch = VIDEO_SCALE_W(out_dims) * out_bpp;
   /* A driver retires the cached frame as it remakes or copies out the
    * memory it lends. That frame is the main thread's, and never in
    * this memory: kept until the driver has the frame. */
   if (lend_thr && !*held)
   {
      video_driver_state_t *video_st = lend_thr->video_st;
      retro_atomic_store_release_size(&video_st->frame_cache_keeper,
            VIDEO_CACHE_KEEPER);
      lent = video_driver_filter_lend(lend_thr->poke, lend_thr->driver_data,
            out_dims, out_bpp, &out_pitch, *data, *pitch, VIDEO_SCALE_H(*dims),
            rarch_softfilter_reads_output((rarch_softfilter_t*)filter));
      if (!lent)
         retro_atomic_store_release_size(&video_st->frame_cache_keeper, 0);
   }
   if (lent)
      buffer = lent;
   if (!*held)
      rarch_softfilter_process((rarch_softfilter_t*)filter, buffer,
            out_pitch, *data, *dims, *pitch);
   *held     = !lent;

   *data     = buffer;
   *dims     = out_dims;
   *pitch    = out_pitch;
}

void video_thread_defer_filter(unsigned in_bpp)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;

   if (!video_st->thread_wrapper_active)
      return;
   if (!(thr = (thread_video_t*)video_st->data))
      return;
   thr->filter_next[video_thread_is_self(thr)] = in_bpp;
}
#endif

/* GPU recording under the wrapper. The main thread names one of these
 * in every frame it hands over while recording; the video thread reads
 * each such frame back into buf[back] once drawn and publishes it with
 * one exchange of 'ready', and the main thread takes the newest with
 * another. Each buffer is at any time the video thread's, the main
 * thread's or the one in 'ready', so neither side ever waits. The main
 * thread frees it once no slot the video thread holds names it.
 *
 * The hand-off is the exchange, so the feature needs a backend that
 * has one. retro_atomic.h offers the extended operations on the
 * backends that can express them and asks callers to gate on the
 * primitive; a target without one takes the -2 from
 * video_thread_record_take() and records off the frontend's own frame
 * copy, as it does whenever the driver has no read-back. */
#if defined(RETRO_ATOMIC_LOCK_FREE) && defined(retro_atomic_exchange_int)
#define VIDEO_THREAD_HAS_REC 1
#endif
#define VIDEO_THREAD_REC_FRESH 8
/* The video thread's, the main thread's and the one between them; and as
 * many again for a recorder that reads its frames where they lie */
#define VIDEO_THREAD_REC_BUFS  3
#define VIDEO_THREAD_REC_LENDS 3
/* Encoders may read a little past the last one */
#define VIDEO_THREAD_REC_PAD   64
typedef struct video_thread_rec
{
   struct video_thread_rec *next;  /* the main thread's retired list */
   uint8_t *buf[VIDEO_THREAD_REC_BUFS + VIDEO_THREAD_REC_LENDS];
   /* The wrapper's slot travels with the recorder lease. Only the
    * worker reuses a returned slot, or the last holder retires it. */
   struct record_video_lease loan[VIDEO_THREAD_REC_BUFS + VIDEO_THREAD_REC_LENDS];
   /* Each slot's frame, written with it by the video thread */
   struct record_video_data vid[VIDEO_THREAD_REC_BUFS + VIDEO_THREAD_REC_LENDS];
   bool (*acquire)(void *data, unsigned dims, bool in_turn,
         struct record_video_data *vid, struct record_video_lease *lease);
   bool (*read)(void *data, uint8_t *buffer, bool bgrx, bool *bottom_up);
   record_fit_t fit;                /* the video thread's */
   /* The buffer holding the newest frame read back, with
    * VIDEO_THREAD_REC_FRESH until the main thread takes it */
   retro_atomic_int_t ready;
   /* A bit for each lent buffer that has come back, for the main thread
    * to take up */
   retro_atomic_int_t returned;
   /* The wrapper's hold and one for each buffer lent: the last to let go
    * frees it */
   retro_atomic_int_t holds;
   unsigned spare;                 /* buffers to lend for: the main thread's */
   unsigned dims;
   unsigned back;                  /* the video thread's */
   unsigned front;                 /* the main thread's */
   bool taken;                     /* the main thread has taken one */
   bool bgrx;                      /* B,G,R,X rows, else BGR24 */
   bool lend;
} video_thread_rec_t;

#ifdef VIDEO_THREAD_HAS_REC

/* Resize on the worker, preserving the encoder's dimensions and aspect. */
static void video_thread_rec_read(thread_video_t *thr,
      video_thread_rec_t *rec, const struct video_viewport *vp)
{
   uint8_t *out    = rec->buf[rec->back];
   bool bottom_up  = false;
   unsigned slot   = rec->back;
   struct record_video_data *vid = &rec->vid[slot];
   struct record_video_lease *loan = &rec->loan[slot];
   if (     rec->acquire && vp->dims == rec->dims
         && rec->acquire(thr->driver_data, rec->dims, false, vid,
            loan))
   {
      if (!vid->data)
         return;
      goto publish;
   }
   if (!out)
   {
      out = (uint8_t*)malloc(VIDEO_SCALE_AREA(rec->dims) * 4
            + VIDEO_THREAD_REC_PAD);
      if (!out)
         return;
      rec->buf[slot] = out;
   }
   if (vp->dims != rec->dims)
   {
      uint8_t *source = record_fit_source(&rec->fit, vp->dims, rec->dims,
            rec->bgrx);
      if (     !source
            || !rec->read(thr->driver_data, source, rec->bgrx, &bottom_up))
         return;
      record_fit_scale(&rec->fit, out);
   }
   else if (!rec->read(thr->driver_data, out, rec->bgrx, &bottom_up))
      return;
   vid->data    = out;
   vid->pitch   = (int)VIDEO_SCALE_W(rec->dims) * (rec->bgrx ? 4 : 3);
   vid->rgba    = false;
   if (bottom_up)
   {
      vid->data  = out + (size_t)(VIDEO_SCALE_H(rec->dims) - 1) * vid->pitch;
      vid->pitch = -vid->pitch;
   }
publish:
   vid->dims    = rec->dims;
   vid->is_dupe = false;
   rec->back = (unsigned)retro_atomic_exchange_int(&rec->ready,
         (int)(rec->back | VIDEO_THREAD_REC_FRESH)) & 7u;
   /* The exchange returned an unconsumed frame or a slot the main
    * thread gave back. Make its staging buffer writable immediately. */
   loan = &rec->loan[rec->back];
   if (loan->done)
   {
      loan->done(loan->owner, loan->slot);
      loan->done = NULL;
   }
}
#endif

/* Main thread: whether a slot the video thread is drawing or will
 * claim names rec, given the ring word 'st'. The pending slot is tail,
 * both are pending at two, and the one being drawn is tail ^ 1. */
static bool video_thread_rec_in_flight(const thread_video_t *thr,
      const video_thread_rec_t *rec, int st)
{
   unsigned s;
   unsigned tail    = VIDEO_THREAD_RING_TAIL_OF(st);
   unsigned pending = VIDEO_THREAD_RING_PENDING_OF(st);
   bool busy        = VIDEO_THREAD_RING_BUSY_OF(st);
   for (s = 0; s < 2; s++)
   {
      if (((video_thread_private_t*)thr)->rec_slot[s] != rec)
         continue;
      if (     pending == 2
            || (pending == 1 && s == tail)
            || (busy && s == (tail ^ 1)))
         return true;
   }
   return false;
}

bool video_thread_record_gpu_in_flight(void *data, const void *recorder)
{
   thread_video_t *thr = (thread_video_t*)data;
   unsigned s, tail, pending;
   bool busy;
   int state;
   if (!thr || !recorder) return false;
   state = video_thread_ring_load(thr);
   tail = VIDEO_THREAD_RING_TAIL_OF(state);
   pending = VIDEO_THREAD_RING_PENDING_OF(state);
   busy = VIDEO_THREAD_RING_BUSY_OF(state);
   for (s = 0; s < 2; s++)
      if ((pending == 2 || (pending == 1 && s == tail)
               || (busy && s == (tail ^ 1)))
            && thr->frame.slot[s].video_info.recording_gpu == recorder)
         return true;
   return false;
}

static void video_thread_rec_let_go(video_thread_rec_t *rec)
{
   if (retro_atomic_fetch_sub_int(&rec->holds, 1) != 1)
      return;
   if (rec->acquire)
   {
      unsigned i;
      for (i = 0; i < VIDEO_THREAD_REC_BUFS + VIDEO_THREAD_REC_LENDS; i++)
      {
         struct record_video_lease *loan = &rec->loan[i];
         if (loan->done)
            loan->done(loan->owner, loan->slot);
         free(rec->buf[i]);
      }
   }
   record_fit_free(&rec->fit);
   free(rec);
}

static void video_thread_rec_free_list(video_thread_rec_t *rec)
{
   while (rec)
   {
      video_thread_rec_t *next = rec->next;
      video_thread_rec_let_go(rec);
      rec = next;
   }
}

/* Main thread: frees the retired buffers no slot in flight names, once
 * a recording has stopped. The ring word is read once for the test: a
 * slot the video thread completes after the read is freed on a later
 * pass, and one it has not been handed cannot come into flight. Out of
 * line and never inlined: video_thread_frame() reaches it only through
 * a pointer test, and it runs for a handful of frames after a
 * recording ends, not on the per-frame path. */
#ifdef __GNUC__
__attribute__((noinline))
#endif
static void video_thread_rec_reap(thread_video_t *thr)
{
   video_thread_rec_t *done = NULL;
   video_thread_rec_t **pp  = &((video_thread_private_t*)thr)->rec_retired;
   int st                   = video_thread_ring_load(thr);
   while (*pp)
   {
      video_thread_rec_t *rec = *pp;
      if (video_thread_rec_in_flight(thr, rec, st))
         pp = &rec->next;
      else
      {
         *pp       = rec->next;
         rec->next = done;
         done      = rec;
      }
   }
   video_thread_rec_free_list(done);
}

void video_thread_record_stop(void *data)
{
   thread_video_t     *thr = (thread_video_t*)data;
   video_thread_rec_t *rec;
   if (!thr || !(rec = ((video_thread_private_t*)thr)->rec))
      return;
   /* Named in no frame from here on; freed once none in flight does */
   rec->next        = ((video_thread_private_t*)thr)->rec_retired;
   ((video_thread_private_t*)thr)->rec_retired = rec;
   ((video_thread_private_t*)thr)->rec         = NULL;
}

bool video_thread_record_has_reader(void *data)
{
#ifdef VIDEO_THREAD_HAS_REC
   thread_video_t *thr = (thread_video_t*)data;
   return thr && thr->poke && thr->poke->record_read;
#else
   (void)data;
   return false;
#endif
}

#ifdef VIDEO_THREAD_HAS_REC
/* Any thread: a recorder is through with the buffer @slot */
static void video_thread_rec_lease_done(void *owner, unsigned slot)
{
   video_thread_rec_t *rec = (video_thread_rec_t*)owner;
   retro_atomic_fetch_or_int(&rec->returned, 1 << slot);
   video_thread_rec_let_go(rec);
}
#endif

bool video_thread_record_lend(void *data, struct record_video_lease *lease)
{
#ifdef VIDEO_THREAD_HAS_REC
   unsigned slot           = 0;
   thread_video_t *thr     = (thread_video_t*)data;
   video_thread_rec_t *rec = thr ? ((video_thread_private_t*)thr)->rec : NULL;
   if (!rec || !rec->taken || !rec->lend)
      return false;
   rec->spare  |= (unsigned)retro_atomic_exchange_int(&rec->returned, 0);
   if (!rec->spare)
      return false;
   while (!(rec->spare & (1u << slot)))
      slot++;
   lease->done  = video_thread_rec_lease_done;
   lease->owner = rec;
   lease->slot  = rec->front;
   /* One in its place, for the next take to hand to the video thread */
   rec->front   = slot;
   rec->spare  &= ~(1u << slot);
   retro_atomic_fetch_add_int(&rec->holds, 1);
   return true;
#else
   (void)data;
   (void)lease;
   return false;
#endif
}

int video_thread_record_take(void *data, unsigned dims, bool bgrx,
      bool lend, struct record_video_data *vid)
{
#ifdef VIDEO_THREAD_HAS_REC
   thread_video_t     *thr = (thread_video_t*)data;
   video_thread_rec_t *rec;
   if (!video_thread_record_has_reader(thr))
      return -2;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims) || VIDEO_SCALE_W(dims) > INT_MAX / 4
         || VIDEO_SCALE_H(dims) > INT_MAX
         || (size_t)VIDEO_SCALE_W(dims) > (((size_t)-1 - sizeof(*rec)
                  - VIDEO_THREAD_REC_PAD)
               / (4 * (VIDEO_THREAD_REC_BUFS + VIDEO_THREAD_REC_LENDS)))
               / VIDEO_SCALE_H(dims))
      return -1;
   rec           = ((video_thread_private_t*)thr)->rec;
   if (     !rec || rec->dims != dims || rec->bgrx != bgrx
         || rec->lend != lend)
   {
      /* Imported frames need only descriptors until a copy is required. */
      unsigned i;
      unsigned bufs = VIDEO_THREAD_REC_BUFS
         + (lend ? VIDEO_THREAD_REC_LENDS : 0);
      size_t size   = VIDEO_SCALE_AREA(dims) * (bgrx ? 4 : 3);
      bool lazy     = lend && bgrx && thr->poke->record_acquire;
      if (lazy)
         bufs = 0;
      video_thread_record_stop(thr);
      if (!(rec = (video_thread_rec_t*)malloc(sizeof(*rec) + bufs * size
                  + VIDEO_THREAD_REC_PAD)))
         return -1;
      memset(rec, 0, sizeof(*rec));
      rec->next   = NULL;
      for (i = 0; i < bufs; i++)
         rec->buf[i] = (uint8_t*)(rec + 1) + i * size;
      if (lend)
         for (i = VIDEO_THREAD_REC_BUFS;
               i < VIDEO_THREAD_REC_BUFS + VIDEO_THREAD_REC_LENDS; i++)
            rec->spare |= 1u << i;
      rec->acquire = lazy ? thr->poke->record_acquire : NULL;
      rec->lend   = lend;
      rec->dims   = dims;
      retro_atomic_int_init(&rec->ready, 0);
      retro_atomic_int_init(&rec->returned, 0);
      retro_atomic_int_init(&rec->holds, 1);
      rec->front  = 1;
      rec->back   = 2;
      rec->taken  = false;
      rec->bgrx   = bgrx;
      rec->read   = thr->poke->record_read;
      ((video_thread_private_t*)thr)->rec    = rec;
      return -1;
   }
   if (!(retro_atomic_load_acquire_int(&rec->ready) & VIDEO_THREAD_REC_FRESH))
      return rec->taken ? 0 : -1;
   /* Hands the buffer read last back, takes the newest */
   rec->front = (unsigned)retro_atomic_exchange_int(&rec->ready,
         (int)rec->front) & 7u;
   rec->taken = true;
   *vid       = rec->vid[rec->front];
   return 1;
#else
   (void)data;
   (void)dims;
   (void)bgrx;
   (void)lend;
   (void)vid;
   return -2;
#endif
}

/* Video thread: frees the textures the frame just drawn carried. Called
 * with no lock held, after the frame, so the driver's delete runs on
 * the thread whose context it belongs to. */
static void video_thread_tex_retire_run(thread_video_t *thr,
      video_thread_tex_retire_t *list)
{
   while (list)
   {
      video_thread_tex_retire_t *next =
         (video_thread_tex_retire_t*)list->node.next;
#ifdef HAVE_VIDEO_FILTER
      if (list->filter || list->filter_buf)
      {
         if (list->filter)
            rarch_softfilter_free((rarch_softfilter_t*)list->filter);
         if (list->filter_buf)
         {
#ifdef _3DS
            linearFree(list->filter_buf);
#else
            memalign_free(list->filter_buf);
#endif
         }
         free(list);
         list = next;
         continue;
      }
#endif
      if (list->job)
      {
         video_thread_async_load_t *n = list->job;
         const video_thread_async_job_t *job = (const video_thread_async_job_t*)n->img;
         n->handle = job && job->run ? job->run(thr->driver_data, thr->poke, job->user) : 0;
         if (n->release) n->release(n->img);
         n->img = NULL;
         video_thread_async_push(thr, &thr->async.out, n);
         free(list);
         list = next;
         continue;
      }
      if (thr->lend_used)
         video_thread_lend_forget(thr, list->id);
      if (thr->poke && thr->poke->unload_texture && thr->driver_data)
      {
         unsigned s;
         video_views_map_t *core = &((video_thread_private_t*)thr)->retained_views.core;
         for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
            if (core->image_tex[s] == list->id)
            {
               core->image_tex[s] = 0;
               core->image_gen[s] = 0;
               core->image_argb  &= ~(1u << s);
            }
         thr->poke->unload_texture(thr->driver_data, false, list->id);
      }
      video_thread_retire_free(thr, list);
      list = next;
   }
}

/* A NULL push may rearrange screens only if it describes the packing
 * still held by the backend. The slot can follow a dropped real push. */
static bool video_thread_views_same_packing(const video_views_redraw_t *a,
      const video_views_redraw_t *b)
{
   if (a->presented != b->presented)
      return false;
   return !a->presented || (a->core_dims == b->core_dims
         && a->core.num_views == b->core.num_views
         && a->core.num_screens == b->core.num_screens
         && !memcmp(a->core.views, b->core.views,
               a->core.num_views * sizeof(a->core.views[0]))
         && !memcmp(a->scaled, b->scaled,
               a->core.num_views * sizeof(a->scaled[0])));
}

bool video_thread_async_retire(video_thread_async_load_t *n)
{
   video_driver_state_t *video = video_state_get_ptr();
   thread_video_t *thr;
   video_thread_tex_retire_t *node;
   if (!n || n->kind != VIDEO_THREAD_ASYNC_JOB || !video->thread_wrapper_active
         || !(thr = (thread_video_t*)video->data) || !thr->thread
         || !(retro_atomic_load_acquire_int(&thr->win_flags) & VIDEO_THREAD_WIN_ALIVE)) return false;
   node = (video_thread_tex_retire_t*)calloc(1, sizeof(*node));
   if (!node) return false;
   node->job = n;
   mpsc_stack_push(&thr->tex_retire, &node->node);
   return true;
}

#ifdef HAVE_VIDEO_FILTER
bool video_thread_retire_filter(void *filter, void *buffer)
{
   video_driver_state_t      *video_st = video_state_get_ptr();
   thread_video_t            *thr;
   video_thread_tex_retire_t *node;

   if (     !video_st->thread_wrapper_active
         || !(thr = (thread_video_t*)video_st->data)
         || !thr->thread
         || !(node = (video_thread_tex_retire_t*)malloc(sizeof(*node))))
      return false;
   node->job        = NULL;
   node->id         = 0;
   node->filter     = filter;
   node->filter_buf = buffer;
   mpsc_stack_push(&thr->tex_retire, &node->node);
   return true;
}
#endif

#ifdef HAVE_GFX_WIDGETS
/* Keeps a slot's copies of the widget paths in step with the main
 * thread's, without writing them again every frame: one call out of
 * line, so the frame handoff carries neither the compares nor the
 * copies. They are paths - after the first frame these never differ. */
static VIDEO_NOINLINE void video_thread_slot_widget_paths(
      struct video_thread_frame_slot *s,
      const video_frame_info_t *video_info)
{
   const char *dir  = video_info->widget_dir_assets
      ? video_info->widget_dir_assets  : "";
   const char *font = video_info->widget_path_font
      ? video_info->widget_path_font   : "";

   if (strcmp(s->widget_dir_assets, dir) != 0)
      strlcpy(s->widget_dir_assets, dir, sizeof(s->widget_dir_assets));
   if (strcmp(s->widget_path_font, font) != 0)
      strlcpy(s->widget_path_font, font, sizeof(s->widget_path_font));

   s->video_info.widget_dir_assets = s->widget_dir_assets;
   s->video_info.widget_path_font  = s->widget_path_font;

   {
      /* The menu's two, on the same terms */
      const char *preset = video_info->menu.rgui_theme_preset
         ? video_info->menu.rgui_theme_preset      : "";
      const char *wall   = video_info->menu.dynamic_wallpapers_dir
         ? video_info->menu.dynamic_wallpapers_dir : "";
      if (strcmp(s->menu_rgui_theme_preset, preset) != 0)
         strlcpy(s->menu_rgui_theme_preset, preset,
               sizeof(s->menu_rgui_theme_preset));
      if (strcmp(s->menu_dynamic_wallpapers_dir, wall) != 0)
         strlcpy(s->menu_dynamic_wallpapers_dir, wall,
               sizeof(s->menu_dynamic_wallpapers_dir));
      s->video_info.menu.rgui_theme_preset      = s->menu_rgui_theme_preset;
      s->video_info.menu.dynamic_wallpapers_dir = s->menu_dynamic_wallpapers_dir;
   }
}
#endif

static bool video_thread_prefer_fast_cores;
static bool video_thread_raise_priority;

void video_thread_set_prefer_fast_cores(bool prefer)
{
   video_thread_prefer_fast_cores = prefer;
}

void video_thread_set_raise_priority(bool raise)
{
   video_thread_raise_priority = raise;
}

/* Video thread: the window looked at again where the main thread asked,
 * as a frame would, without one. Published to the word the frames
 * publish to; this thread is its only writer. Alive takes focus with
 * it: a pause drawn while another window had it would otherwise keep
 * ignoring the keyboard. */
static void video_thread_win_poll(thread_video_t *thr)
{
   int ask, f;
   if (!retro_atomic_load_acquire_int(&thr->win_poll))
      return;
   ask = retro_atomic_exchange_int(&thr->win_poll, 0);
   f   = retro_atomic_load_acquire_int(&thr->win_flags);
   if (ask & VIDEO_THREAD_POLL_ALIVE)
   {
      f &= ~(VIDEO_THREAD_WIN_ALIVE | VIDEO_THREAD_WIN_FOCUS);
      if (     thr->driver_data && thr->driver && thr->driver->alive
            && thr->driver->alive(thr->driver_data))
      {
         f |= VIDEO_THREAD_WIN_ALIVE;
         if (     thr->driver->focus
               && thr->driver->focus(thr->driver_data))
            f |= VIDEO_THREAD_WIN_FOCUS;
      }
   }
   if (ask & VIDEO_THREAD_POLL_PRESENTABLE)
   {
      f &= ~VIDEO_THREAD_WIN_PRESENTABLE;
      if (!thr->driver_data || video_context_driver_presentable_direct())
         f |= VIDEO_THREAD_WIN_PRESENTABLE;
   }
   retro_atomic_store_release_int(&thr->win_flags, f);
}

/* Main thread: ask the video thread's next pass to look again. Only
 * the ask that finds none pending wakes it. */
static void video_thread_win_ask(thread_video_t *thr, int what)
{
   if (!retro_atomic_fetch_or_int(&thr->win_poll, what))
      retro_eventcount_notify(&thr->work);
}

/* Video thread: whether this pass has anything to do. A repeat that has
 * fallen due, or been asked for, counts; repeat_request is taken here
 * with a fetch_and so an ask that lands mid-test is not lost. */
static bool video_thread_work_due(thread_video_t *thr, int st,
      bool *repeat_due)
{
   if (     retro_atomic_load_acquire_int(&thr->send_cmd) != CMD_VIDEO_NONE
         || VIDEO_THREAD_RING_PENDING_OF(st)
         || !mpsc_stack_empty(&thr->async.in)
         || retro_atomic_load_acquire_int(&thr->deferred_head)
            != retro_atomic_load_acquire_int(&thr->deferred_tail)
         || retro_atomic_load_acquire_int(&thr->win_poll))
      return true;
   if (thr->present_repeat && thr->present_period > 0)
   {
      /* Taken whichever way the repeat falls due, so an ask that
       * coincides with the deadline is not a second repeat */
      bool asked = retro_atomic_fetch_and_int(&thr->repeat_request, 0) != 0;
      if (asked || video_thread_vt_now(thr) >= thr->next_present)
      {
         *repeat_due = true;
         return true;
      }
   }
   return false;
}

static void video_thread_loop(void *data)
{
   video_thread_tex_retire_t *tex_retire = NULL;
   thread_packet_t pkt;
   unsigned slot;
   bool claimed;
   bool have_cmd;
   thread_elevation_token_t elevation;
   thread_video_t *thr = (thread_video_t*)data;

   sthread_setname("ra-video");
   if (video_thread_prefer_fast_cores && sthread_prefer_fast_cores())
      RARCH_LOG("[Video] Video thread placed on the performance cores.\n");
   memset(&elevation, 0, sizeof(elevation));
   {
      enum thread_elevation_result r = THREAD_ELEVATION_REFUSED;
      if (video_thread_raise_priority)
         r = thread_elevation_raise_current(THREAD_ELEVATION_TASK_GAMES,
               &elevation, NULL, NULL);
      thread_elevation_note(THREAD_ELEVATION_SLOT_VIDEO, r, &elevation,
            video_thread_raise_priority);
      if (r == THREAD_ELEVATION_GRANTED)
         RARCH_LOG("[Video] Video thread priority raised.\n");
   }

   for (;;)
   {
      bool repeat_due = false;
      int  st;

      /* Park until there is work: a frame in the ring, a command, an
       * upload, a deferred packet, or - with a frame retained - the
       * repeat deadline. The deferred ring belongs in this test as
       * much as the rest: a packet queued while nothing else is due
       * has no frame behind it to carry it. Each producer writes its
       * work before it notifies, so the re-check between prepare and
       * commit sees it. */
      for (;;)
      {
         int key;

         st = video_thread_ring_load(thr);
         if (video_thread_work_due(thr, st, &repeat_due))
            break;

         key = retro_eventcount_prepare_wait(&thr->work);
         st  = video_thread_ring_load(thr);
         if (video_thread_work_due(thr, st, &repeat_due))
         {
            retro_eventcount_cancel_wait(&thr->work);
            break;
         }
         /* With a frame retained, the wait has a deadline: the next
          * display period after the last present. Passing it with
          * nothing new is what a repeat is for. */
         if (thr->present_repeat && thr->present_period > 0)
         {
            retro_time_t now = video_thread_vt_now(thr);
            if (thr->next_present > now)
               retro_eventcount_commit_wait_timeout(&thr->work, key,
                     thr->next_present - now);
            else
               retro_eventcount_cancel_wait(&thr->work);
         }
         else
            retro_eventcount_commit_wait(&thr->work, key);
      }

      /* Claim the oldest filled slot: from the claim until completion
       * the slot is this thread's and the main thread routes new
       * frames to the other one. The compare-and-swap is what keeps a
       * push taking back this same slot from succeeding too. */
      claimed = false;
      slot    = 0;
      for (;;)
      {
         unsigned pending = VIDEO_THREAD_RING_PENDING_OF(st);
         if (!pending)
            break;
         slot = VIDEO_THREAD_RING_TAIL_OF(st);
         if (retro_atomic_cas_int(&thr->frame.state, st,
               VIDEO_THREAD_RING_MAKE(slot ^ 1, pending - 1, true)))
         {
            claimed = true;
            break;
         }
         st = video_thread_ring_load(thr);
      }
      if (claimed)
      {
         video_thread_hw_note_claim(thr, thr->frame.slot[slot].hw_slot);
         /* The paced wait in video_thread_frame() blocks on pending
          * dropping, which just happened; tell it now rather than a
          * whole render later at completion. */
         retro_eventcount_notify(&thr->frame.ring);
      }

      /* One GL context handed between the threads: this pass holds it
       * from here, and gives it back at the end. After the claim, which
       * needs no GL: a push waiting for ring space while it holds the
       * context is answered by the claim, not by this wait. */
      video_thread_hw_ctx_take(thr, true);

      /* A command is in the mailbox for as long as send_cmd says so:
       * the reply clears it, so a pass after the reply - this thread
       * wakes on its own for repeats - does not run the command again
       * off the reply still sitting in cmd_data. */
      have_cmd = retro_atomic_load_acquire_int(&thr->send_cmd)
         != CMD_VIDEO_NONE;
      if (have_cmd)
         pkt = thr->cmd_data;

      video_thread_run_deferred(thr);
      video_thread_win_poll(thr);

      /* A readback follows the frame claimed on this pass. */
      if (have_cmd && (!claimed || (pkt.type != CMD_READ_VIEWPORT
                  && pkt.type != CMD_READ_VIEWPORT_HDR))
            && video_thread_handle_packet(thr, &pkt))
      {
         thread_elevation_lower_current(&elevation);
         thread_elevation_note(THREAD_ELEVATION_SLOT_VIDEO,
               THREAD_ELEVATION_REFUSED, NULL, false);
         return;
      }

      video_thread_async_run(thr);
      if (thr->lend_busy)
         video_thread_lend_poll(thr);
      if (thr->frame.mem_busy)
      {
         if (thr->frame.mem_poke->frame_mem_map)
            video_thread_mem_poll_mapped(thr);
         else
            video_thread_mem_poll(thr);
      }

      if (claimed)
      {
         struct video_viewport vp;
         uint64_t        presents = 0;
         float       refresh_rate = 0.0f;
         retro_perf_tick_t render_start = 0;
         retro_time_t render_took       = 0;
         retro_time_t   new_period = 0;
         bool           new_repeat = false;
         bool              new_ask = false;
         bool           ret_frame = false;
         bool               alive = false;
         bool               focus = false;
         bool        has_windowed = false;
         /* True unless the context says otherwise, so a driver without
          * the hook keeps pacing exactly as it did. */
         bool         presentable = true;
         int            frame_mem = -1;

         vp.pos                   = VIDEO_POS_PACK(0, 0);
         vp.dims                  = 0;
         vp.full_dims             = 0;

         /* The menu texture, its enable flags and a requested state
          * apply arrive through a triple buffer and atomics, so the
          * main thread's setters never wait on this thread. The driver
          * copies the texture's pixels inside set_texture_frame() and
          * keeps no pointer, so the slot taken here is free again by
          * the next take. */
         thread_update_driver_state(thr);
         video_thread_movie_apply(&thr->movie_state,
               &thr->frame.slot[slot].movie,
               thr->driver_data, thr->poke);

         if (thr->driver_data && thr->driver)
         {
            if (thr->driver->frame)
            {
               unsigned out_dims_o;
               bool ret;
               video_thread_private_t *priv = (video_thread_private_t*)thr;
               const video_views_redraw_t *views = &thr->frame.slot[slot].views;
               bool dupe = thr->frame.slot[slot].dupe;
               unsigned consumed_dims = thr->frame.slot[slot].dims;
               bool keep_views = dupe && (thr->frame.slot[slot].refused_pixels
                     || !video_thread_views_same_packing(views, &priv->retained_views));
               video_frame_info_t *video_info = &thr->frame.slot[slot].video_info;
#ifdef HAVE_VIDEO_WINDOWS
               unsigned drawn = thr->video_st->windows_drawn;
#endif

               /* Exchange buffers before calling a driver that might
                * itself trigger a cached redraw. The slot hands its
                * previous panel back only when the worker retires it. */
               priv->retained_stats_len = video_info->stat_text_len;
               if (priv->retained_stats_len)
               {
                  char *spare = priv->retained_stats;
                  priv->retained_stats = thr->frame.slot[slot].stat_owned;
                  thr->frame.slot[slot].stat_owned = spare;
               }

               /* The frame info was built on the main thread when the
                * frame was pushed, with the output size known then. A
                * window resize is noticed on this thread, in the
                * driver's alive() between frames, which records the new
                * size; a frame pushed before that carries the old one,
                * and a driver that sizes its swapchain and viewport
                * from the frame info would rebuild them at the old size
                * and draw the menu into a corner of the window. The size
                * the driver reported last is what it must draw to now. */
               out_dims_o = video_driver_get_output_dims();
               if (VIDEO_SCALE_W(out_dims_o) && VIDEO_SCALE_H(out_dims_o))
                  video_info->dims = out_dims_o;

               /* video_driver_build_info() resolves userdata from
                * video_driver_st, and video_thread_free() clears
                * thread_wrapper_active before this thread
                * stops, so a frame built inside that window would carry
                * the thread_video_t wrapper instead of the real driver
                * data.  This thread knows its own. The slot is discarded
                * after this call, so the driver may scribble on it. */
               video_info->userdata   = thr->driver_data;
               /* This thread presents, so it owns the swap counter; the
                * value carried from the main thread is whatever it read
                * when the frame was built and is superseded here. */
               video_info->swap_count = thr->video_st->swap_count;
               if (keep_views)
               {
                  video_driver_redraw_views(video_info, priv->retained_dims,
                        &priv->retained_views);
                  video_info->frame_repeat = true;
               }
#ifdef HAVE_VIDEO_WINDOWS
               /* The snapshot the driver's window layouts are drawn
                * from */
               if (video_info->windows)
                  thr->video_st->windows_drawn = video_info->windows->serial;
#endif
               /* Retain what this frame puts on screen when the setting
                * is on and the driver can put it there again. Shader
                * sub-frames opt out: each is a different shader output
                * and only the last would be retained. BFI is fine, the
                * driver replays the whole group. */
               video_info->retain_output =
                     video_info->threaded_present_repeat
                  && thr->poke && thr->poke->present_last
                  && video_info->shader_subframes <= 1;

               render_start = CPU_FEATURES_MARK();
               /* This thread draws the frame's text, so the glyph
                * caches' frame begins here, and its own fonts follow a
                * language change before they draw */
               font_driver_frame_begin();
               font_driver_follow_language();
#ifdef HAVE_OPENXR
               /* The eyes the core drew this frame from */
               if (video_info->vr_give)
                  video_driver_vr_give(video_info->vr_give - 1);
#endif
#ifdef HAVE_GFX_WIDGETS
               /* This thread draws the widgets, so it advances and lays
                * them out too, then answers whether any are visible -
                * where the runloop does both without the wrapper */
               if (video_info->camera_pip_only)
                  video_info->widgets_visible = true;
               else if (video_info->widgets_active)
               {
                  gfx_widgets_worker_step(video_info,
                        thr->status_text[thr->frame.slot[slot].status_text_idx],
                        thr->frame.slot[slot].status_text_len);
                  video_info->widgets_visible =
                        gfx_widgets_visible(video_info);
               }
#endif
               if (thr->frame.slot[slot].hw_slot >= 0)
               {
                  /* A hardware frame: the driver reads the core's
                   * image and command buffers from its own state,
                   * which this thread now fills from the ring slot. */
                  video_thread_hw_before_frame(thr, thr->frame.slot[slot].hw_slot,
                        false);
                  ret = thr->driver->frame(thr->driver_data,
                     RETRO_HW_FRAME_BUFFER_VALID,
                     thr->frame.slot[slot].dims,
                     thr->frame.slot[slot].count,
                     thr->frame.slot[slot].pitch,
                     *thr->frame.slot[slot].msg
                        ? thr->frame.slot[slot].msg : NULL,
                     video_info);
                  video_thread_hw_after_frame(thr, thr->frame.slot[slot].hw_slot);
               }
               else
               {
                  /* A dupe goes to the driver as the NULL the core
                   * sent, exactly as it does without the wrapper. */
                  const void *fdata = thr->frame.slot[slot].dupe
                     ? NULL : ((video_thread_private_t*)thr)->packed[slot].active
                     ? ((video_thread_private_t*)thr)->packed[slot].data
                     : thr->frame.slot[slot].buffer
                            + thr->frame.slot[slot].offset;
                  unsigned fdims    = keep_views && priv->retained_dims
                     ? priv->retained_dims : thr->frame.slot[slot].dims;
                  unsigned fpitch   = thr->frame.slot[slot].pitch;
                  bool convert_lent = false;
                  /* A dupe of a hardware frame draws the last presented
                   * HW slot again, and on Vulkan so does a software
                   * frame, so it is installed and fenced like the frame
                   * that first drew it: the core's wait on the slot
                   * then covers this read as well. */
                  int dupe_hw_slot  = video_thread_hw_dupe_slot(thr,
                        thr->frame.slot[slot].dupe);
                  if (fdata && thr->frame.slot[slot].convert)
                     convert_lent = video_thread_convert(thr,
                           thr->frame.slot[slot].convert,
                           &fdata, fdims, &fpitch,
#ifdef HAVE_VIDEO_FILTER
                           !thr->frame.slot[slot].filter_bpp
#else
                           true
#endif
                           );
#ifdef HAVE_VIDEO_FILTER
                  if (fdata && thr->frame.slot[slot].filter_bpp)
                  {
                     /* A frame drawn again is filtered once more at most,
                      * into memory that stays */
                     uint32_t id = video_info->frame_pixels_id;
                     bool held   = id && id == priv->filtered_id
                        && priv->filtered_serial
                           == thr->frame.slot[slot].filter_serial;
                     video_thread_filter(video_info->frame_repeat ? NULL : thr,
                           thr->frame.slot[slot].filter,
                           thr->frame.slot[slot].filter_buf,
                           thr->frame.slot[slot].filter_out_bpp,
                           &fdata, &fdims, &fpitch, &held);
                     if (held)
                     {
                        priv->filtered_id     = id;
                        priv->filtered_serial =
                           thr->frame.slot[slot].filter_serial;
                     }
                  }
#endif
                  if (dupe_hw_slot >= 0)
                     video_thread_hw_before_frame(thr, dupe_hw_slot, true);
                  ret = thr->driver->frame(thr->driver_data,
                     fdata, fdims,
                     thr->frame.slot[slot].count,
                     fpitch,
                     *thr->frame.slot[slot].msg
                        ? thr->frame.slot[slot].msg : NULL,
                     video_info);
                  consumed_dims = fdims;
                  if (convert_lent)
                     retro_atomic_store_release_size(
                           &thr->video_st->frame_cache_keeper, 0);
#ifdef HAVE_VIDEO_FILTER
                  if (thr->frame.slot[slot].filter_bpp)
                     retro_atomic_store_release_size(
                           &thr->video_st->frame_cache_keeper, 0);
#endif
                  if (dupe_hw_slot >= 0)
                     video_thread_hw_after_frame(thr, dupe_hw_slot);
                  /* Read from the driver's frame memory where it lies:
                   * held from the main thread until the read is done */
                  if (     fdata && fdata == thr->frame.slot[slot].buffer
                           + thr->frame.slot[slot].offset
                        && thr->frame.mem[thr->frame.slot[slot].mem].id)
                     frame_mem = thr->frame.slot[slot].mem;
               }

               if (ret && !video_info->frame_not_consumed && !keep_views)
               {
                  priv->retained_valid = true;
                  if (priv->retained_views.serial != views->serial)
                     video_views_redraw_copy(&priv->retained_views, views);
                  if (!dupe)
                  {
                     priv->retained_dims = consumed_dims;
                     if (video_info->cached_replay)
                        retro_atomic_store_release_int(&priv->consumed_replay,
                              (int)video_info->cached_replay);
                  }
               }
#ifdef HAVE_VIDEO_WINDOWS
               /* A refused frame did not replace the drawn geometry. */
               if (!ret || video_info->frame_not_consumed)
                  thr->video_st->windows_drawn = drawn;
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
               if (ret && !video_info->frame_not_consumed)
                  win32_window_reveal();
#endif
               ret_frame  = ret;
               render_took = CPU_FEATURES_MARK_TO_USEC(
                     CPU_FEATURES_MARK() - render_start);
               /* The fonts this thread retired come due behind the
                * frames that drew with them */
               font_driver_free_pending(false);
               /* A present that waited for the display: the wait is
                * not drawing, and is not held back for before the next
                * vblank; and where the frame is out as the call
                * returns, that is when it went out. A swap that waits
                * for the vblank was counted whole as render time - so
                * the hold started the core a wait earlier each frame,
                * until it started a period early - and its frame was
                * counted to the vblank after its own. */
               thr->present_shown = false;
               if (ret && thr->poke && thr->poke->get_last_present_wait)
               {
                  bool shown          = false;
                  retro_time_t waited = thr->poke->get_last_present_wait(
                        thr->driver_data, &shown);
                  if (waited > render_took)
                     waited = render_took;
                  thr->present_shown = shown;
                  if (waited > 0)
                     render_took -= waited;
                  if (shown)
                     video_thread_margin_learn(thr, waited);
                  /* for the statistics, averaged as the render time is */
                  thr->present_wait = thr->present_wait
                     ? (thr->present_wait * 7 + waited) / 8 : waited;
               }
               if (ret && thr->poke && thr->poke->get_last_present_sync)
               {
                  retro_time_t fence = 0, lock = 0;
                  thr->poke->get_last_present_sync(thr->driver_data,
                        &fence, &lock);
                  thr->fence_wait = thr->fence_wait
                     ? (thr->fence_wait * 7 + fence) / 8 : fence;
                  thr->lock_wait  = thr->lock_wait
                     ? (thr->lock_wait * 7 + lock) / 8 : lock;
               }
               if (ret)
               {
                  /* The presenter's clock: this frame just went out,
                   * and the next one is due a display period later.
                   * driver_refresh_rate is this thread's own value. */
                  float hz = thr->driver_refresh_rate > 0.0f
                     ? thr->driver_refresh_rate : video_info->refresh_rate;
                  presents = video_driver_presents_per_frame(video_info);
                  /* A repeat replays the whole group, so it is due a
                   * group's worth of display periods later. Stored to
                   * the presenter's fields below and published with
                   * the snapshot. */
                  new_period = hz > 0.0f
                     ? (retro_time_t)(1000000.0f * (float)presents / hz) : 0;
                  new_repeat = video_info->retain_output;
                  new_ask    = video_info->present_timing_from_display;
                  /* The driver's answer, or its context's */
                  thr->present_immediate =
                     (thr->poke && thr->poke->present_immediate)
                     ? thr->poke->present_immediate(thr->driver_data)
                     : video_context_driver_present_immediate_direct();
               }
               else
                  thr->present_repeat = false;

               if (ret)
               {
                  if (thr->driver->alive)
                     alive = thr->driver->alive(thr->driver_data);
                  if (thr->driver->focus)
                     focus = thr->driver->focus(thr->driver_data);
                  if (thr->driver->has_windowed)
                     has_windowed = thr->driver->has_windowed(thr->driver_data);
                  /* Direct: this is the video thread, which owns the
                   * context, and the dispatching call would read back
                   * the value published here on the previous frame. */
                  presentable = video_context_driver_presentable_direct();
                  if (thr->poke && thr->poke->get_refresh_rate)
                     refresh_rate = thr->poke->get_refresh_rate(thr->driver_data);
               }
            }

            if (thr->driver->viewport_info)
               thr->driver->viewport_info(thr->driver_data, &vp);

            /* GPU recording: what was just drawn, read back */
#ifdef VIDEO_THREAD_HAS_REC
            if (ret_frame && ((video_thread_private_t*)thr)->rec_slot[slot])
               video_thread_rec_read(thr,
                     ((video_thread_private_t*)thr)->rec_slot[slot], &vp);
#endif
         }

         retro_atomic_store_release_int(&thr->win_flags,
                 (alive        ? VIDEO_THREAD_WIN_ALIVE        : 0)
               | (focus        ? VIDEO_THREAD_WIN_FOCUS        : 0)
               | (presentable  ? VIDEO_THREAD_WIN_PRESENTABLE  : 0)
               | (has_windowed ? VIDEO_THREAD_WIN_HAS_WINDOWED : 0));
         video_thread_publish_vp(thr, &vp);
         /* Statistics. The viewport maths ran on this thread during
          * thr->driver->frame() above, so publish the result rather
          * than letting the main thread read video_driver_st. */
         retro_atomic_store_release_int(&thr->scale_packed,
               (int)thr->video_st->scale_dims);
         /* Under the wrapper this thread owns swap_count; every advance
          * happens here and is published with the snapshot
          * video_thread_swap_count() reads. */
         thr->video_st->swap_count += presents;
         thr->driver_refresh_rate = refresh_rate;
         retro_atomic_store_release_int(&thr->refresh_rate_bits,
               video_thread_float_bits(refresh_rate));
         if (ret_frame)
         {
            /* The presenter's and the pacer's inputs; the main thread
             * takes them from the snapshot published below. */
            thr->present_period     = new_period;
            thr->present_repeat     = new_repeat;
            thr->present_group      = (unsigned)presents;
            thr->present_timing_ask = new_ask;
         }
         if (ret_frame)
         {
            /* A frame handed over more than a content period and a
             * half before the vblank it went out on was queued behind
             * another: its swap waited on that vblank, not on
             * rendering. The wait is not render cost to reserve
             * against - reserving it would release the core a period
             * early and keep the queue full - and the frame behind is
             * drained by holding the core one extra period, once. The
             * content's period, not the display's: a 60 fps frame on a
             * 120 Hz display is due every other vblank, and against the
             * display's 8 ms a render of a few milliseconds plus the
             * wait to its vblank read as a queue, draining frames that
             * were never queued. */
            bool early = false;
            retro_time_t queue_period  = thr->present_period;
            retro_time_t content_period = (retro_time_t)
               retro_atomic_load_acquire_int(&thr->content_period_us);
            if (content_period > queue_period)
               queue_period = content_period;

            video_thread_schedule_next(thr);
            /* Latency: from the core's handover of this slot to the
             * present's end just recorded. Repeats present in their
             * own branch below and add nothing here. */
            if (thr->last_present_end > thr->frame.slot[slot].pushed_at)
            {
               retro_time_t lat = thr->last_present_end - thr->frame.slot[slot].pushed_at;
               if (     thr->present_period > 0
                     && lat >= queue_period * 3 / 2)
               {
                  early = true;
                  /* Frames pushed before a drain still report the
                   * queue they were in; one drain per few presents. */
                  if (!thr->drain_cooldown)
                  {
                     retro_atomic_store_release_int(&thr->drain_pending, 1);
                     thr->drain_cooldown = 4;
                  }
               }
               if (thr->drain_cooldown)
                  thr->drain_cooldown--;
               thr->latency_avg = thr->latency_avg
                  ? (thr->latency_avg * 7 + lat) / 8 : lat;
               /* The worst over the last couple of seconds, not since
                * launch: a hitch at content load or a menu trip stood
                * on the line for the whole session otherwise, and said
                * nothing about the pacing now. */
               if (lat > thr->latency_max
                     || thr->last_present_end - thr->latency_max_at > 2000000)
               {
                  thr->latency_max    = lat;
                  thr->latency_max_at = thr->last_present_end;
               }
               thr->latency_from_display = thr->phase_from_display;

               /* The input's age: the same present, measured from the
                * poll that read the devices for this frame rather than
                * from the handover. A frame with no stamp - the
                * statistics are off, so polls are not stamped - clears
                * the figure. A stamp from long before the handover is
                * not this frame's input (the core did not poll: a menu
                * frame, a pause) and is left out. */
               {
                  retro_time_t in_at = thr->frame.slot[slot].input_at;
                  retro_time_t at    = thr->frame.slot[slot].pushed_at;
                  if (in_at <= 0)
                     thr->input_age_avg = thr->input_age_max = 0;
                  else if (in_at <= at && at - in_at < 1000000)
                  {
                     retro_time_t age   = thr->last_present_end - in_at;
                     thr->input_age_avg = thr->input_age_avg
                        ? (thr->input_age_avg * 7 + age) / 8 : age;
                     if (     age > thr->input_age_max
                           || thr->last_present_end - thr->input_age_max_at > 2000000)
                     {
                        thr->input_age_max    = age;
                        thr->input_age_max_at = thr->last_present_end;
                     }
                  }
               }
            }
            /* Moving average, weighted to the recent, of the render
             * with its swap; a swap that only waited for a queued
             * frame's vblank is left out. */
            if (!early)
               thr->render_time = thr->render_time
                  ? (thr->render_time * 7 + render_took) / 8 : render_took;
         }
         /* Before the release below, so a waiter that sees the ring
          * free has seen this frame's numbers too. */
         video_thread_publish_stats(thr);
         /* The textures this frame carried: every frame that could name
          * one has been drawn now, so they can go. Taken before the
          * slot is released, freed after. */
         tex_retire         = (video_thread_tex_retire_t*)
            thr->frame.slot[slot].tex_retire;
         thr->frame.slot[slot].tex_retire = NULL;
         if (frame_mem >= 0)
         {
            thr->frame.mem_busy |= 1u << frame_mem;
            retro_atomic_store_release_int(&thr->frame.mem[frame_mem].busy, 1);
         }
         /* Before the slot goes: whoever waited for an idle ring may
          * use the driver the moment it sees one */
         if (thr->views_shrink_left)
         {
            const video_views_redraw_t *held =
               &((video_thread_private_t*)thr)->retained_views;
            if (thr->views_shrink_left > 1)
               thr->views_shrink_left--;
            else if (!held->presented || held->core.num_views <= thr->views_shrink_to)
               video_thread_views_apply(thr, thr->views_shrink_to);
         }
         video_thread_ring_complete(thr);

         if (tex_retire)
         {
            video_thread_tex_retire_run(thr, tex_retire);
            tex_retire = NULL;
         }
#ifdef HAVE_OPENXR
         /* The core's next frame is sampled here, past those queued */
         video_driver_vr_publish(VIDEO_THREAD_RING_PENDING_OF(
                  video_thread_ring_load(thr)));
#endif
      }
      else if (repeat_due)
      {
         /* Nothing new by the deadline: show the retained frame again
          * so the display keeps its cadence. No shader chain runs and
          * no menu texture is touched, so this is not a rendered frame
          * for the purposes of video_thread_wait_idle(). */
         unsigned swaps = 0;
         /* The comment above is the reason this takes no lock: a repeat
          * touches no menu texture, so there is no handoff to serialise
          * against, and the main thread never calls the driver. */
         if (thr->driver_data && thr->poke && thr->poke->present_last)
            swaps = thr->poke->present_last(thr->driver_data);

         if (swaps)
         {
            thr->video_st->swap_count += swaps;
            thr->frames_repeated++;
            video_thread_schedule_next(thr);
         }
         else
            thr->present_repeat = false;
         video_thread_publish_stats(thr);
      }
      if (have_cmd && claimed && (pkt.type == CMD_READ_VIEWPORT
               || pkt.type == CMD_READ_VIEWPORT_HDR))
         video_thread_handle_packet(thr, &pkt);

      video_thread_hw_ctx_release(thr, true);
   }
}

/* The thread a wrapper's loop runs on.
 *
 * It used to be made for one wrapper and joined when that wrapper was
 * freed: a restart of the video driver ended one video thread and
 * started another. That is still what happens - unless something on
 * the thread asks for it to be held (video_thread_host_hold()), which
 * the Windows window code does when it leaves its window up for the
 * driver that comes next. A window belongs to the thread that made it
 * and is destroyed when that thread ends, so a window can only be
 * reused across a restart if the thread is.
 *
 * Held, the thread waits here between two wrappers; the next wrapper's
 * loop runs on it. If no wrapper comes - the next driver is not
 * threaded, or there is none - whoever holds it lets it go
 * (video_thread_host_stop()), and the hook given with the hold runs on
 * the thread before it ends, to take down what was left on it. */
#define VIDEO_THREAD_HOST_JOB  (1 << 0) /* 'job' is to be run */
#define VIDEO_THREAD_HOST_BUSY (1 << 1) /* a wrapper's loop is running */
#define VIDEO_THREAD_HOST_HOLD (1 << 2) /* do not end when it returns */
#define VIDEO_THREAD_HOST_QUIT (1 << 3)

static struct
{
   retro_eventcount_t ec;
   sthread_t *thread;
   thread_video_t *job;     /* published by the release of JOB */
   void (*on_exit)(void);   /* the host thread's own; run before it ends */
#ifdef _WIN32
   void (*cleanup)(void);
#endif
   retro_atomic_int_t flags;
   bool ec_ready;
} video_thread_host;

/* Parks until one of @mask is set in the flags, or, with @clear, until
 * none is. Returns the flags it woke on. */
static int video_thread_host_wait(int mask, bool clear)
{
   for (;;)
   {
      int key;
      int f = retro_atomic_load_acquire_int(&video_thread_host.flags);
      if (clear ? !(f & mask) : (f & mask))
         return f;
      key = retro_eventcount_prepare_wait(&video_thread_host.ec);
      f   = retro_atomic_load_acquire_int(&video_thread_host.flags);
      if (clear ? !(f & mask) : (f & mask))
      {
         retro_eventcount_cancel_wait(&video_thread_host.ec);
         return f;
      }
      retro_eventcount_commit_wait(&video_thread_host.ec, key);
   }
}

static void video_thread_host_loop(void *data)
{
   (void)data;
   for (;;)
   {
      int f = video_thread_host_wait(
            VIDEO_THREAD_HOST_JOB | VIDEO_THREAD_HOST_QUIT, false);

      if (!(f & VIDEO_THREAD_HOST_JOB))
      {
         void (*on_exit)(void)     = video_thread_host.on_exit;
         video_thread_host.on_exit = NULL;
         if (on_exit)
            on_exit();
#ifdef _WIN32
         if (video_thread_host.cleanup)
         {
            void (*cleanup)(void) = video_thread_host.cleanup;
            video_thread_host.cleanup = NULL;
            cleanup();
         }
#endif
         return;
      }
      retro_atomic_fetch_and_int(&video_thread_host.flags,
            ~VIDEO_THREAD_HOST_JOB);

      video_thread_loop(video_thread_host.job);

      retro_atomic_fetch_and_int(&video_thread_host.flags,
            ~VIDEO_THREAD_HOST_BUSY);
      retro_eventcount_notify(&video_thread_host.ec);
   }
}

/* Runs a wrapper's loop on the host thread, starting the thread if
 * there is none. Returns the thread, or NULL. */
static sthread_t *video_thread_host_run(thread_video_t *thr)
{
   if (!video_thread_host.ec_ready)
   {
      if (!retro_eventcount_init(&video_thread_host.ec))
         return NULL;
      video_thread_host.ec_ready = true;
   }

   video_thread_host.job = thr;
   retro_atomic_store_release_int(&video_thread_host.flags,
         VIDEO_THREAD_HOST_JOB | VIDEO_THREAD_HOST_BUSY);
   retro_eventcount_notify(&video_thread_host.ec);

   if (     !video_thread_host.thread
         && !(video_thread_host.thread =
               sthread_create(video_thread_host_loop, NULL)))
   {
      retro_atomic_store_release_int(&video_thread_host.flags, 0);
      video_thread_host.job = NULL;
      return NULL;
   }
   return video_thread_host.thread;
}

void video_thread_host_stop(void)
{
   sthread_t *thread = video_thread_host.thread;

   if (!thread)
      return;
   retro_atomic_fetch_or_int(&video_thread_host.flags,
         VIDEO_THREAD_HOST_QUIT);
   retro_atomic_fetch_and_int(&video_thread_host.flags,
         ~VIDEO_THREAD_HOST_HOLD);
   retro_eventcount_notify(&video_thread_host.ec);
   sthread_join(thread);
   video_thread_host.thread  = NULL;
   video_thread_host.on_exit = NULL;
}

/* A wrapper's loop has returned (CMD_FREE): waits for the thread to be
 * back in its own loop, then ends it unless it is held. */
static void video_thread_host_done(void)
{
   if (!(video_thread_host_wait(VIDEO_THREAD_HOST_BUSY, true)
            & VIDEO_THREAD_HOST_HOLD))
      video_thread_host_stop();
}

bool video_thread_host_hold(void (*on_exit)(void))
{
   if (     !video_thread_host.thread
         || sthread_get_thread_id(video_thread_host.thread)
            != sthread_get_current_thread_id())
      return false;
   for (;;)
   {
      int f = retro_atomic_load_acquire_int(&video_thread_host.flags);
      if (f & VIDEO_THREAD_HOST_QUIT)
         return false;
      if (retro_atomic_cas_int(&video_thread_host.flags, f,
               f | VIDEO_THREAD_HOST_HOLD))
         break;
   }
   video_thread_host.on_exit = on_exit;
   return true;
}

#ifdef _WIN32
bool video_thread_host_set_cleanup(void (*cleanup)(void))
{
   if (!video_thread_host.thread
         || sthread_get_thread_id(video_thread_host.thread)
            != sthread_get_current_thread_id())
      return false;
   if (video_thread_host.cleanup && video_thread_host.cleanup != cleanup)
      return false;
   video_thread_host.cleanup = cleanup;
   return true;
}

#endif

bool video_thread_host_is_held(void)
{
   return video_thread_host.thread
      && (retro_atomic_load_acquire_int(&video_thread_host.flags)
         & VIDEO_THREAD_HOST_HOLD);
}

static bool video_thread_alive(void *data)
{
   uint32_t runloop_flags;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   runloop_flags       = runloop_get_flags();

   /* Paused, the video thread draws nothing, and what it publishes
    * after a frame is where this answer comes from: without a frame it
    * would never hear that the window had gone. So it is asked - never
    * waited on - and the answer is read here a pass later. */
   if (runloop_flags & RUNLOOP_FLAG_PAUSED)
      video_thread_win_ask(thr, VIDEO_THREAD_POLL_ALIVE);

   return (retro_atomic_load_acquire_int(&thr->win_flags)
         & VIDEO_THREAD_WIN_ALIVE) != 0;
}

static bool video_thread_focus(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   return (retro_atomic_load_acquire_int(&thr->win_flags)
         & VIDEO_THREAD_WIN_FOCUS) != 0;
}

static bool video_thread_suppress_screensaver(void *data, bool enable)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   pkt.type   = CMD_SUPPRESS_SCREENSAVER;
   pkt.data.b = enable;
   video_thread_send_and_wait_user_to_thread(thr, &pkt);
   return pkt.data.b;
}

static bool video_thread_has_windowed(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   return (retro_atomic_load_acquire_int(&thr->win_flags)
         & VIDEO_THREAD_WIN_HAS_WINDOWED) != 0;
}

/* The handoff statistics, off the push's own path: a window starts,
 * a push is accounted, a window is closed. Main thread. */
static VIDEO_NOINLINE void video_thread_handoff_begin(thread_video_t *thr)
{
   /* The lend counts run whether or not the overlay is up; a window
    * starts clean when it comes up */
   thr->handoff.asked  = thr->handoff.lent   = 0;
   thr->handoff.lapsed = 0;
   thr->handoff.declined_ring = thr->handoff.declined_size = 0;
}

static VIDEO_NOINLINE void video_thread_handoff_account(thread_video_t *thr,
      uint64_t handoff, uint64_t c_copy, uint64_t c_wait, size_t copied,
      bool hw, bool zero_copy, bool waited, bool dropped)
{
   thr->handoff.handoff_sum += handoff;
   if (handoff > thr->handoff.handoff_max)
      thr->handoff.handoff_max = handoff;
   thr->handoff.copy_sum    += c_copy;
   if (c_copy > thr->handoff.copy_max)
      thr->handoff.copy_max    = c_copy;
   thr->handoff.wait_sum    += c_wait;
   if (c_wait > thr->handoff.wait_max)
      thr->handoff.wait_max    = c_wait;
   thr->handoff.bytes       += copied;
   if (hw)
      thr->handoff.hw++;
   else if (zero_copy)
      thr->handoff.zero_copy++;
   else if (copied)
      thr->handoff.copied++;
   if (waited)
      thr->handoff.waits++;
   if (dropped)
      thr->handoff.dropped++;
}

/* The window's tick rate comes from this push's span between the two
 * clock reads it makes anyway; after 120 pushes the window closes. */
static VIDEO_NOINLINE void video_thread_handoff_latch(thread_video_t *thr,
      uint64_t span_ticks, uint64_t span_us)
{
   thr->handoff.span_ticks += span_ticks;
   thr->handoff.span_us    += span_us;
   if (++thr->handoff.frames >= 120 && thr->handoff.span_ticks)
   {
      unsigned n    = thr->handoff.frames;
      uint64_t tk   = thr->handoff.span_ticks;
      uint64_t us   = thr->handoff.span_us;
      video_thread_handoff_stats_t *l = &thr->handoff.last;
      /* x100 microseconds = ticks * 100 * us / ticks-of-span */
      l->handoff_avg_x100 = thr->handoff.handoff_sum * 100 * us / tk / n;
      l->handoff_worst    = thr->handoff.handoff_max * us / tk;
      l->copy_avg_x100    = thr->handoff.copy_sum * 100 * us / tk / n;
      l->copy_worst       = thr->handoff.copy_max * us / tk;
      l->wait_avg_x100    = thr->handoff.wait_sum * 100 * us / tk / n;
      l->wait_worst       = thr->handoff.wait_max * us / tk;
      l->bytes_per_frame  = thr->handoff.bytes / n;
      l->frames_copied    = thr->handoff.copied;
      l->frames_zero_copy = thr->handoff.zero_copy;
      l->frames_hw        = thr->handoff.hw;
      l->waits            = thr->handoff.waits;
      l->dropped          = thr->handoff.dropped;
      l->drains           = thr->handoff.drains;
      l->asked            = thr->handoff.asked;
      l->lent             = thr->handoff.lent;
      l->lapsed           = thr->handoff.lapsed;
      l->declined_ring    = thr->handoff.declined_ring;
      l->declined_size    = thr->handoff.declined_size;
      thr->handoff.handoff_sum = thr->handoff.handoff_max = 0;
      thr->handoff.copy_sum    = thr->handoff.copy_max    = 0;
      thr->handoff.wait_sum    = thr->handoff.wait_max    = 0;
      thr->handoff.span_ticks  = thr->handoff.span_us     = 0;
      thr->handoff.bytes       = 0;
      thr->handoff.copied      = thr->handoff.zero_copy   = 0;
      thr->handoff.hw          = thr->handoff.waits       = 0;
      thr->handoff.asked       = thr->handoff.lent        = 0;
      thr->handoff.lapsed      = 0;
      thr->handoff.declined_ring = thr->handoff.declined_size = 0;
      thr->handoff.dropped     = thr->handoff.drains      = 0;
      thr->handoff.frames      = 0;
   }
}

/* Frames held on the display's vblanks that earn a failure a second
 * chance, and how long it stands aside before taking it. */
#define VIDEO_THREAD_VBLANK_TRUST 256

static void video_thread_vblank_stand_down(thread_video_t *thr)
{
   thr->vblank_off  = thr->vblank_held < VIDEO_THREAD_VBLANK_TRUST
      ? ~0u : VIDEO_THREAD_VBLANK_TRUST;
   thr->vblank_held = 0;
   thr->vblank_late = 0;
   thr->vblank_due  = 0;
}

/* With vsync off and a present that tears, when a frame starts adds no
 * latency, so the display's vblanks release it in place of a timer:
 * each frame on the vblank nearest its due time, which accumulates in
 * the content's period on the clock. The wait is bounded; vblanks that
 * stop, or keep no fixed grid (a variable refresh rate), stand the
 * hold down - for good the second time running. False: the caller's
 * schedule. */
static VIDEO_NOINLINE bool video_thread_hold_vblank(thread_video_t *thr,
      const video_frame_info_t *info,
      retro_time_t now, retro_time_t content, retro_time_t period)
{
   retro_time_t bound;
   retro_time_t at = 0;
   bool waited     = false;
   unsigned n;

   /* Content faster than the display is due between vblanks, which
    * only a timer can place */
   if (content < period - period / 16)
      return false;
   if (thr->vblank_off)
   {
      if (thr->vblank_off != ~0u)
         thr->vblank_off--;
      return false;
   }
   n = thr->vblank_wait(0, 0, &at);
   if (!n || now - at > period * 4)
   {
      /* None counted yet, none here, or the last one is old and the
       * display is not scanning out: asked again shortly */
      thr->vblank_off = 4;
      thr->vblank_due = 0;
      return false;
   }
   /* From the latest vblank at the start and after a stall: no backlog */
   if (thr->vblank_due <= 0 || thr->vblank_due < now - content)
      thr->vblank_due  = at;
   else
      thr->vblank_due += runloop_content_step_us(thr->content_period_ns,
            &thr->content_carry_ns);
   bound = now + content * 2;
   /* A frame went out a period late for having queued behind another:
    * a content period more, so the queue drains */
   if (retro_atomic_fetch_and_int(&thr->drain_pending, 0))
   {
      thr->vblank_due += content;
      bound           += content;
      thr->handoff.drains++;
   }
   while (at + period / 2 < thr->vblank_due)
   {
      unsigned seen     = n;
      retro_time_t left = bound - video_thread_frame_now(info);
      if (left > 0)
         n = thr->vblank_wait(seen, (unsigned)left, &at);
      if (left <= 0 || !n || n == seen)
      {
         /* They stopped: the display is asleep, or gone */
         video_thread_vblank_stand_down(thr);
         thr->content_due = 0;
         return true;
      }
      waited = true;
   }
   /* On a fixed grid the vblank waited for is within half a period of
    * the due time */
   if (waited && at > thr->vblank_due + period)
   {
      if (++thr->vblank_late >= 8)
         video_thread_vblank_stand_down(thr);
   }
   else if (waited && thr->vblank_late)
      thr->vblank_late--;
   if (thr->vblank_held < VIDEO_THREAD_VBLANK_TRUST)
      thr->vblank_held++;
   /* The clock schedule starts over, should it pace again */
   thr->content_due = 0;
   return true;
}

/* What a hold placed on the display's grid aims at, so a fresh
 * presenter snapshot arriving during the wait can re-aim it: the vblank
 * aimed at, what is held back before it (render time, core time,
 * margin), the latest the hold may run to, and the snapshot's raw next
 * vblank the aim was taken from. */
typedef struct
{
   retro_time_t vblank;
   retro_time_t lead;
   retro_time_t cap;
   retro_time_t next;
} video_thread_hold_aim_t;

/* A presenter snapshot published since the hold took its aim: the
 * video thread presented, and its next vblank is now measured rather
 * than carried on the grid. The same vblank as before - the grid point
 * of the fresh grid nearest the one aimed at, never another - with the
 * target moved to where that measurement puts it, and still no later
 * than the cap. */
static retro_time_t video_thread_hold_reaim(thread_video_t *thr,
      video_thread_hold_aim_t *aim, retro_time_t target)
{
   static const unsigned char reaim_slots[2] =
   {
      VIDEO_THREAD_STAT_PERIOD_LO,
      VIDEO_THREAD_STAT_NEXT_LO
   };
   uint64_t     reaim_vals[2];
   int          reaim_flags = video_thread_read_stats(thr, reaim_slots,
         reaim_vals, 2);
   retro_time_t period      = (retro_time_t)reaim_vals[0];
   retro_time_t next        = (retro_time_t)reaim_vals[1];
   retro_time_t span, steps, vblank;

   if (     !(reaim_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY)
         || period <= 0 || next <= 0 || next == aim->next)
      return target;
   aim->next = next;
   /* Whole periods from the fresh next vblank to the nearest grid
    * point; floored by hand, as C89 leaves a negative quotient's
    * rounding to the compiler */
   span  = aim->vblank - next + period / 2;
   steps = (span >= 0) ? span / period : -((period - 1 - span) / period);
   vblank = next + steps * period;
   if (     vblank - aim->vblank >  period / 2
         || aim->vblank - vblank >  period / 2)
      return target;
   aim->vblank = vblank;
   target      = vblank - aim->lead;
   return (target > aim->cap) ? aim->cap : target;
}

/* The hold's wait, to @target on the clock. @now is from before the
 * frame was handed over - its copy, a drain of the ring - and the wait
 * is for what is left after the handoff and any presenter update.
 *
 * It waits on the frame ring, bounded by the target. A ring wake is the
 * video thread claiming or presenting a frame; with @aim, a hold on the
 * display's grid, a present is a measured vblank, and the hold re-aims
 * on it (video_thread_hold_reaim); without, the wake only re-reads the
 * clock. Where a bounded ring wait would end on the system timer's tick
 * rather than at the target - Windows before 10 1803, 15.6 ms unless
 * something in the process lowered it - the hold overshot to that tick,
 * frames were dropped and the audio starved, so there it waits out the
 * target with retro_sleep_us(), which lowers the timer period for its
 * own wait. */
static void video_thread_hold_until(thread_video_t *thr,
      const video_frame_info_t *info,
      retro_time_t now, retro_time_t target,
      video_thread_hold_aim_t *aim)
{
   if (now >= target)
      return;
   for (;;)
   {
      /* Snapshot the ring before refreshing the aim. A completion
       * before this load is visible in the presenter stats; one
       * after it makes the ring wait return for another look. */
      int st = video_thread_ring_load(thr);
      if (aim)
         target = video_thread_hold_reaim(thr, aim, target);
      now = video_thread_frame_now(info);
      if (now >= target)
         break;
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
      if (!thr->ring_timeout_precise)
      {
         retro_sleep_us((unsigned)(target - now));
         continue;
      }
#endif
      video_thread_ring_sleep_until(thr, st, target, target - now);
   }
}

   /* The content's period for the hold, from its rate: kept with the rate
 * it came from and divided out again only when that changes, which is
 * a core's AV info change, not a frame. The same expressions as before,
 * so the same values. */
static void video_thread_pace_rate(thread_video_t *thr)
{
   double fps = thr->video_st->av_info.timing.fps;
   if (fps == thr->pace_rate_fps)
      return;
   thr->pace_rate_fps = fps;
   thr->pace_rate_us  = (fps > 1.0) ? (retro_time_t)(1000000.0 / fps) : 0;
   thr->pace_rate_ns  = (fps > 1.0) ? (int64_t)(1000000000.0 / fps) : 0;
}

/* Display pacing: hold the runloop here so the next core frame
    * starts as late as its display slot allows. The frame just pushed
    * is due at next_present; the one after it at next_present + period.
    * Reserve the render time the video thread measures, the core time
    * measured here, and a margin, and wait until then. A frame that
    * still runs long is repeated by the presenter, not missed. Skipped
    * in fast-forward only. In the menu it holds too, to the display's
    * period rather than the content's: with the gap limiter standing
    * aside for display pacing, nothing else paces the menu, and it ran
    * unthrottled the moment the content stopped. Fast-forward, not the
    * driver's nonblock state:
    * that state is also set with vsync off, and a core paced to the
    * display's vblank with a non-blocking present is the point - the
    * frame goes out on the next scanout, and the core should have
    * started as late as that allowed. With this on nonblock, vsync off
    * silently turned display pacing off.
    *
    * A frame Driver Pacing released (@driver_released: its identity in
    * the frame info) is the driver's to hold: the runloop sleeps on the
    * driver before the next frame, at the content's period, which the
    * runloop gives the driver as its minimum interval. That interval
    * keeps the rate but not the phase: with the display's own vblank
    * in hand the hold still places the frame on it, and the driver's
    * sleep after it, a period from the last, has nothing left to wait.
    * Without one - a grid laid from the clock - the hold stands aside
    * rather than sleep a second time. */
static VIDEO_NOINLINE void video_thread_pace_hold(thread_video_t *thr,
      const video_frame_info_t *info,
      retro_time_t now, bool driver_released, retro_time_t display_period)
{
   static const unsigned char pace_slots[3] =
   {
      VIDEO_THREAD_STAT_PERIOD_LO,
      VIDEO_THREAD_STAT_NEXT_LO,
      VIDEO_THREAD_STAT_RENDER_LO
   };
   uint64_t     pace_vals[3];
   int          pace_flags;
   retro_time_t pace_period, pace_next;

   if (!thr->display_pacing || thr->fast_forward)
      return;

   video_thread_pace_rate(thr);

   /* The presenter's period, next vblank and render time, as one
    * snapshot from the video thread's last completion, and nothing
    * else of it */
   pace_flags  = video_thread_read_stats(thr, pace_slots, pace_vals, 3);
   pace_period = (retro_time_t)pace_vals[0];
   pace_next   = (retro_time_t)pace_vals[1];

   if (     driver_released
         && !(pace_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY))
   {
      /* The video thread still judges a queued frame by the content's
       * period. The schedule starts over when the hold holds again,
       * and a drain asked for meanwhile went to a queue the driver
       * keeps. */
      if (thr->pace_rate_fps > 1.0)
         retro_atomic_store_release_int(&thr->content_period_us,
               (int)thr->pace_rate_us);
      thr->content_due = 0;
      retro_atomic_fetch_and_int(&thr->drain_pending, 0);
      thr->driver_released++;
      return;
   }

   if (     pace_period > 0
         && pace_next > 0)
   {
      retro_time_t reserve = (retro_time_t)pace_vals[2] + thr->core_time;
      retro_time_t margin  = reserve / 8;
      retro_time_t period  = pace_period;
      retro_time_t next    = pace_next;
      retro_time_t content;
      retro_time_t vblank;
      retro_time_t target;
      retro_time_t limit;
      bool drained         = false;
      double fps           = thr->pace_rate_fps;
      if (margin < 500)
         margin = 500;
      /* and what a present that waits has been found to need */
      margin += (retro_time_t)
         retro_atomic_load_acquire_int(&thr->margin_extra_us);
      /* The snapshot's vblank was the next one when the video thread
       * last presented.  With nothing presented since - the loop
       * stalled, or the display idled - it has passed, and a target
       * measured from it releases every frame at once until the
       * presenter catches up: the core ran at the display's rate after
       * each hitch.  Carried forward on the display's grid instead. */
      if (next <= now)
         next += ((now - next) / period + 1) * period;

      /* The content's own period, not the display's: on a 120 Hz
       * display a 60 fps core is due every other vblank, and a hold
       * that released it every vblank ran it at four times speed. The
       * due time accumulates in the content's period exactly, so the
       * cadence is the content's over any stretch; each frame then
       * goes out on the first vblank at or after its due time, which
       * is where the target is measured from. After a stall the
       * schedule restarts from the presenter's next vblank rather than
       * carrying a backlog. */
      content = (fps > 1.0) ? thr->pace_rate_us : period;
      /* With the core stopped - paused, or under a menu that pauses
       * it - the frames are the menu's or a repeat, not content, and
       * run at the display's rate. A core running under the menu keeps
       * the content's period: the display's ran it at the display's
       * rate, twice its speed on a 120 Hz panel. */
      /* ...unless the menu is held at the content's rate, Menu Frame
       * Rate 'Content Rate': then this hold is what holds it there,
       * with the timer standing aside for it (runloop_pace_sources). */
      if (!thr->core_running && !thr->menu_content_rate)
      {
         content = period;
         fps     = 0.0;
      }
      thr->content_period    = content;
      /* The due time moves by the period exactly, not by its whole
       * microseconds */
      thr->content_period_ns = (fps > 1.0)
         ? thr->pace_rate_ns : (int64_t)content * 1000;
      /* For the video thread, which judges a queued frame by it */
      retro_atomic_store_release_int(&thr->content_period_us,
            (int)content);
      if (     thr->vblank_pacing
            && thr->nonblock
            && (pace_flags & VIDEO_THREAD_STAT_F_PRESENT_IMMEDIATE)
            && video_thread_hold_vblank(thr, info, now, content, period))
         return;
      /* At one frame per refresh an immediate present need not wait for
       * the next scanout. Clamping the accumulated deadline to it on
       * every miss permanently loses that time and drains audio. Start
       * on the display grid, then keep the content clock, allowing one
       * late frame to catch up. Longer stalls still restart the clock.
       * Explicit vblank pacing has its own hold above. */
      limit = content;
      if (     thr->nonblock && thr->core_running && fps > 1.0
            && (pace_flags & VIDEO_THREAD_STAT_F_PRESENT_IMMEDIATE)
            && content >= period - period / 100
            && content <= period + period / 100)
      {
         pace_flags &= ~VIDEO_THREAD_STAT_F_PHASE_DISPLAY;
         limit += content;
      }
      if (thr->content_due <= 0 || thr->content_due < now - limit)
         thr->content_due = next;
      else
         thr->content_due += runloop_content_step_us(
               thr->content_period_ns, &thr->content_carry_ns);
      /* Once after a frame went out a period late for having queued
       * behind another: skip a content period, so the queue drains and
       * the frames after go out on their own vblank. The due time
       * moves with it, or the cadence would catch straight back up. */
      if (retro_atomic_fetch_and_int(&thr->drain_pending, 0))
      {
         thr->content_due  += content;
         drained            = true;
         thr->handoff.drains++;
      }
      /* Not before the display's next vblank. A grid laid from the
       * video thread's clock is only its last completion plus a
       * period, late whenever that thread was: clamped to it, the
       * schedule lost that lateness every frame on a busy machine. */
      if (     thr->content_due < next
            && (pace_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY))
         thr->content_due = next;
      /* The vblank nearest the due time, not the first at or after it:
       * the due time accumulates in the content's period and the grid
       * in the display's, and a due time a hair past a vblank belongs
       * to that vblank, not the next.  A grid the video thread laid
       * from its own clock - vsync off, no timestamps - is no scanout
       * at all, just its last completion plus a period: it sits a
       * margin ahead of the due time every frame, and the frame is
       * aimed at the due time itself. */
      vblank = next;
      if (!(pace_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY))
         vblank = thr->content_due;
      else if (period > 0)
         while (vblank + period / 2 < thr->content_due)
            vblank += period;

      target = vblank - reserve - margin;
      /* Never hold longer than a content period (plus one display period
       * when rounding to a display vblank): the estimate can be wrong.
       * A drain holds one content period longer. */
      limit  = content * (drained ? 2 : 1);
      if (pace_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY)
         limit += period;
      if (target > now + limit)
         target = now + limit;
      if (pace_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY)
      {
         /* On the display's own grid: a present during the wait
          * measures the vblank aimed at, and the hold re-aims on it */
         video_thread_hold_aim_t aim;
         aim.vblank = vblank;
         aim.lead   = reserve + margin;
         aim.cap    = now + limit;
         aim.next   = pace_next;
         video_thread_hold_until(thr, info, now, target, &aim);
      }
      else
         video_thread_hold_until(thr, info, now, target, NULL);
   }
   else if (thr->nonblock && thr->run_start)
   {
      /* Nothing presented yet, so no period or vblank from the
       * presenter - and a present that does not wait holds nothing
       * either: a content period from this frame's start, on the
       * clock */
      retro_time_t content = (thr->core_running || thr->menu_content_rate)
            && thr->pace_rate_fps > 1.0 ? thr->pace_rate_us : display_period;
      if (content > 0 && now - thr->run_start < content)
         video_thread_hold_until(thr, info, now, thr->run_start + content,
               NULL);
   }
}

/* A movie import or clear going into the ring with this frame; most
 * frames carry neither, so it stays out of video_thread_frame. */
static VIDEO_NOINLINE void video_thread_slot_movie(thread_video_t *thr,
      unsigned slot)
{
   video_thread_movie_t *to = &thr->frame.slot[slot].movie;
   video_thread_movie_move(to, &thr->movie_next);
   thr->frame.slot[slot].movie_control = to->pending || to->reset;
}

/* Main thread: the slot the push fills. A slot is free when the worker
 * neither renders it (tail ^ 1 while busy) nor will claim it next
 * (tail). When both are taken, the newest unclaimed frame is taken
 * back and replaced rather than the new one dropped, and the worker
 * keeps rendering what it holds. Taking it back moves the ring word,
 * and the worker may be claiming that same slot: the compare-and-swap
 * decides who has it, and a lost exchange picks again from the new
 * word. Out of line: the exchange loop is the push's one branchy
 * stretch, and it runs once a frame. */
static VIDEO_NOINLINE unsigned video_thread_ring_pick(thread_video_t *thr,
      bool dupe, bool *dropped, bool *dupe_dropped)
{
   for (;;)
   {
      int st           = video_thread_ring_load(thr);
      unsigned tail    = VIDEO_THREAD_RING_TAIL_OF(st);
      unsigned pending = VIDEO_THREAD_RING_PENDING_OF(st);
      bool busy        = VIDEO_THREAD_RING_BUSY_OF(st);
      unsigned slot;

      *dropped      = false;
      *dupe_dropped = false;
      if (!pending)
         return tail;
      if (pending == 1 && !busy)
         return tail ^ 1;
      slot     = (pending == 2) ? (tail ^ 1) : tail;
      *dropped = true;
      /* A dupe carries no image. Letting it replace a real frame the
       * worker has not claimed yet would throw away the only new image
       * the core produced (a 30 fps game sends real, dupe, real, dupe)
       * and show the frame before it for two periods. Without the
       * wrapper a NULL push never loses a frame; here the dupe is what
       * gets dropped, and the real frame stays queued. */
      if (dupe && (!thr->frame.slot[slot].dupe
               || thr->frame.slot[slot].movie_control))
      {
         *dupe_dropped = true;
         return slot;
      }
      if (retro_atomic_cas_int(&thr->frame.state, st,
            VIDEO_THREAD_RING_MAKE(tail, pending - 1, busy)))
         return slot;
   }
}

/* Main thread: the picked slot is filled; the worker may claim it. */
static VIDEO_NOINLINE void video_thread_ring_publish(thread_video_t *thr)
{
   int st = video_thread_ring_load(thr);
   while (!retro_atomic_cas_int(&thr->frame.state, st,
            st + (1 << VIDEO_THREAD_RING_PENDING_SHIFT)))
      st = video_thread_ring_load(thr);
   retro_eventcount_notify(&thr->work);
}

/* The rows of a frame this wide that fit a slot, and in *stride the
 * row size they are kept at. A frame the worker filters travels in the
 * core's format, filter_bpp bytes a pixel. */
static unsigned video_thread_slot_rows(const thread_video_t *thr,
      unsigned width, unsigned filter_bpp, unsigned *stride)
{
   unsigned s = width *
      (thr->info.source_fp16 ? 8 :
         (thr->info.rgb32 ? sizeof(uint32_t) : sizeof(uint16_t)));
   if (filter_bpp)
      s = width * filter_bpp;
   if (stride)
      *stride = s;
   return s ? (unsigned)(thr->frame.buffer_size / s) : 0;
}

/* Cached-frame replay stays off the normal handoff path. */
static VIDEO_NOINLINE bool video_thread_frame_replay(thread_video_t *thr,
      const void *frame_, unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info,
      unsigned filter_bpp, unsigned convert)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);

   thread_update_driver_state(thr);
   if (video_info)
   {
      const video_thread_private_t *priv = (const video_thread_private_t*)thr;
      if (video_info->statistics_show && priv->retained_stats_len)
      {
         video_info->stat_text     = priv->retained_stats;
         video_info->stat_text_len = priv->retained_stats_len;
      }
      else
         video_info->statistics_show = false;
      video_info->swap_count = thr->video_st->swap_count;
#ifdef HAVE_GFX_WIDGETS
      video_info->widgets_visible = gfx_widgets_visible(video_info);
#endif
   }

   if (thr->driver_data && thr->driver && thr->driver->frame)
   {
      /* Cropped as a ring frame is, so a frame drawn again from
       * here, as a screenshot's is, draws as it was shown. */
      unsigned rows = video_thread_slot_rows(thr, width, filter_bpp,
            NULL);
      int hw_slot = video_thread_hw_dupe_slot(thr,
            !frame_ || frame_ == RETRO_HW_FRAME_BUFFER_VALID);
      /* cached_frame() represents a hardware replay as NULL. The
       * ring installs that slot before frame(), whose HW marker
       * advances GL onto the installed texture. */
      if (hw_slot >= 0 && !frame_)
         frame_ = RETRO_HW_FRAME_BUFFER_VALID;
      if (frame_ && frame_ != RETRO_HW_FRAME_BUFFER_VALID && height > rows)
         dims = VIDEO_SCALE_PACK(width, rows);
      if (convert)
         video_thread_convert(thr, convert, &frame_, dims, &pitch, false);
#ifdef HAVE_VIDEO_FILTER
      if (filter_bpp)
      {
         bool held = false;
         video_thread_filter(NULL, thr->video_st->state_filter,
               thr->video_st->state_buffer, thr->video_st->state_out_bpp,
               &frame_, &dims, &pitch, &held);
         ((video_thread_private_t*)thr)->filtered_id = 0;
      }
#endif
      font_driver_frame_begin();
#ifdef HAVE_OPENXR
      if (video_info && video_info->vr_give)
         video_driver_vr_give(video_info->vr_give - 1);
#endif
      /* A cached HW frame samples the retained slot again. The
       * readback completes it before returning; a nested replay is
       * covered by its enclosing frame's slot fence. */
      if (hw_slot >= 0)
         video_thread_hw_before_frame(thr, hw_slot, true);
      if (!thr->driver->frame(thr->driver_data, frame_,
               dims, frame_count, pitch, msg, video_info))
         return false;
      if ((!video_info || !video_info->frame_not_consumed)
            && frame_ && frame_ != RETRO_HW_FRAME_BUFFER_VALID)
         ((video_thread_private_t*)thr)->retained_dims = dims;
      return true;
   }

   return false;
}

#ifdef HAVE_VIDEO_WINDOWS
/* The screens' windows' frame into ring slot @slot; out of the frame's
 * body, as they are off by default */
static VIDEO_NOINLINE void video_thread_windows_slot(thread_video_t *thr,
      unsigned slot, const video_windows_frame_t *windows)
{
   const size_t rest         = offsetof(video_windows_frame_t, settings);
   video_windows_frame_t *to = &thr->frame.slot[slot].windows;
   /* The map is most of it, and moves only with the core's or a layout */
   if (to->core_serial != windows->core_serial)
      to->core = windows->core;
   memcpy((unsigned char*)to + rest, (const unsigned char*)windows + rest,
         sizeof(*to) - rest);
   thr->frame.slot[slot].video_info.windows = to;
}
#endif

/* Main thread: the buffer a slot holds that has @src's pixels already
 * - a window into it, or this repeat's earlier copy - with where they
 * start and their pitch; -1 for none */
static VIDEO_NOINLINE int video_thread_frame_held(thread_video_t *thr,
      const void *src,
      unsigned dims, unsigned pitch, bool repeat, size_t *off,
      unsigned *stride)
{
   unsigned s;
   for (s = 0; s < 2; s++)
   {
      int       m = thr->frame.slot[s].mem;
      uintptr_t f = (uintptr_t)src;
      uintptr_t b = (uintptr_t)thr->frame.slot[s].buffer;
      if (m < 0)
         continue;
      if (f >= b && f - b < thr->frame.mem[m].size)
      {
         *off    = (size_t)(f - b);
         *stride = pitch;
         return m;
      }
      if (     repeat
            && m     == thr->frame.rep.mem
            && src   == thr->frame.rep.src
            && dims  == thr->frame.rep.dims
            && pitch == thr->frame.rep.pitch
            && thr->frame.slot[s].buffer == thr->frame.rep.ptr)
      {
         *off    = 0;
         *stride = thr->frame.rep.stride;
         return m;
      }
   }
   return -1;
}

/* Sleeps until the worker has claimed the previous frame or this one is
 * due; true if there was something to wait for. */
static VIDEO_NOINLINE bool video_thread_frame_pace(thread_video_t *thr,
      const video_frame_info_t *video_info)
{
   bool waited                    = false;
   retro_time_t target_frame_time =
      (retro_time_t)roundf(1000000 / video_info->refresh_rate);
   retro_time_t target            = thr->last_time + target_frame_time;

   /* Pace against the worker claiming the previous frame, not
    * finishing it: the copy below then overlaps that render.
    * Ideally, use absolute time, but that is only a good idea on POSIX. */
   retro_time_t slept_at          = 0;
   for (;;)
   {
      retro_time_t current;
      retro_time_t delta;
      int st = video_thread_ring_load(thr);
      if (!VIDEO_THREAD_RING_PENDING_OF(st))
         break;
      current = VIDEO_THREAD_NOW(video_info);
      delta   = target - current;

      /* An instant that did not move across a sleep is the frame's
       * own, its mark's rate not known yet: the sleep was the wait */
      if (delta <= 0 || (waited && current == slept_at))
      {
         waited = true;
         break;
      }
      waited   = true;
      slept_at = current;

      video_thread_ring_sleep(thr, st, delta);
   }
   return waited;
}

/* Moves the textures released so far onto slot's list */
static VIDEO_NOINLINE void video_thread_slot_tex_retire(thread_video_t *thr,
      unsigned slot)
{
   video_thread_tex_retire_t *list =
      (video_thread_tex_retire_t*)mpsc_stack_drain(&thr->tex_retire);
   video_thread_tex_retire_t *tail =
      (video_thread_tex_retire_t*)thr->frame.slot[slot].tex_retire;
   if (tail)
   {
      video_thread_tex_retire_t *last = list;
      while (last->node.next)
         last = (video_thread_tex_retire_t*)last->node.next;
      last->node.next = &tail->node;
   }
   thr->frame.slot[slot].tex_retire = list;
}

/* A frame in place whose rows at stride run past the end of its buffer:
 * the rows of it to show. All of them where only the padding of the last
 * one is missing; a consumer that may read that gets *packed, room for a
 * tightly packed copy. */
static VIDEO_NOINLINE unsigned video_thread_frame_tail(thread_video_t *thr,
      unsigned slot, const uint8_t *src, bool own_stride, bool converted,
      unsigned height, unsigned row_bytes, unsigned stride,
      size_t available, uint8_t **packed)
{
   size_t room    = available / stride;
   unsigned align = thr->driver->unpadded_tail_alignment;
   if (     thr->frame.mem[thr->frame.slot[slot].mem].id
         || !own_stride || !row_bytes || height - 1 != room
         || row_bytes > available % stride)
      return (unsigned)room;
   if (     converted || !align
         || (((uintptr_t)src | stride) & (align - 1)))
   {
      /* The first consumer can read the entire pitch. */
      *packed = video_thread_packed_buffer(thr, slot,
            (size_t)height * row_bytes);
      if (!*packed)
         return (unsigned)room;
   }
   return height;
}

static VIDEO_NOINLINE void video_thread_log_clamp(thread_video_t *thr,
      unsigned dims, unsigned rows)
{
   RARCH_WARN("[Video] Threaded video: core frame %ux%u exceeds "
         "the declared maximum, cropping to %u rows.\n",
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), rows);
   thr->clamp_logged = true;
}

/* The cached frame was copied for a redraw: the next one can use it */
static VIDEO_NOINLINE void video_thread_frame_note_repeat(thread_video_t *thr,
      unsigned slot, const void *frame, unsigned dims, unsigned pitch,
      unsigned stride)
{
   thr->frame.rep.src    = frame;
   thr->frame.rep.ptr    = thr->frame.slot[slot].buffer;
   thr->frame.rep.pitch  = pitch;
   thr->frame.rep.dims   = dims;
   thr->frame.rep.stride = stride;
   thr->frame.rep.mem    = thr->frame.slot[slot].mem;
}

static bool video_thread_frame(void *data, const void *frame_,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   unsigned slot       = 0;
   int hw_slot         = -1;
   unsigned taken_back = 0;
   bool ctx_held       = false;
   bool dropped        = false;
   bool dupe_dropped   = false;
   bool zero_copy      = false;
   bool spare_in       = false;
   bool waited         = false;
   size_t lent_off     = 0;
   uint32_t pixels_id  = 0;
   unsigned held_pitch = 0;
   unsigned filter_bpp = 0;
   unsigned convert;
   bool repeat;
   bool worker;
   retro_time_t now;
   /* Handoff statistics, in cycles, only while the overlay shows them */
   bool         timed  = video_info && video_info->statistics_show;
   uint64_t     c_in   = 0;
   uint64_t     c_now  = 0;
   uint64_t     c_wait = 0;
   uint64_t     c_copy = 0;
   retro_time_t t_now  = 0;
   size_t       copied = 0;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   worker = video_thread_is_self(thr);

   /* Taken once, so a push that goes no further leaves nothing staged
    * for the next frame */
#ifdef HAVE_VIDEO_FILTER
   filter_bpp          = thr->filter_next[worker];
   thr->filter_next[worker]    = 0;
#endif
   convert             = thr->convert_next[worker];
   thr->convert_next[worker]   = 0;
   /* Only a redraw of the cached frame repeats one the core made */
   repeat              = video_info && video_info->frame_repeat
      && !convert;

   /* Already on the video thread: render straight through rather than
    * hand off to a thread that is here.  Two callers arrive this way --
    * a driver's read_viewport(), which renders a cached frame to get
    * the back buffer it reads, and the Win32 modal size/move loop,
    * which pumps on the thread that owns the window and is this one.
    *
    * Thread identity rather than a flag: the runloop thread can be
    * inside this function at the same time, parked on the ring while
    * the video thread sits in a modal loop, and a flag one thread sets
    * is a flag the other can read. */
   if (worker)
      return video_thread_frame_replay(thr, frame_, dims, frame_count,
            pitch, msg, video_info, filter_bpp, convert);

   if (frame_ || thr->movie_next.pending)
      video_thread_stock_withdraw(thr);
   /* Asynchronous uploads that finished since the last frame reach
    * their owners before the frame that may draw with them. Their
    * owners are main-thread code, so this is after the video thread's
    * own way in above. */
   video_thread_async_deliver(thr);

   if (timed)
   {
      c_in = (uint64_t)cpu_features_get_perf_counter();
      if (!thr->handoff.counting)
         video_thread_handoff_begin(thr);
   }
   thr->handoff.counting = timed;

   /* "now" - the core-time sample, the slot's push time, the hold's
    * start - is the frame's own reading moved on to this instant
    * (VIDEO_THREAD_NOW), taken again once after the ring wait below if
    * it ran. The clock is a syscall on more than one console, and this
    * is the paced path. */
   now = VIDEO_THREAD_NOW(video_info);
   if (timed)
   {
      /* Paired with the clock read above: the window's tick rate */
      c_now = (uint64_t)cpu_features_get_perf_counter();
      t_now = now;
   }

   /* Time since the last handoff returned: the core's frame plus the
    * runloop around it, which is what display pacing has to reserve. */
   if (thr->run_start)
   {
      retro_time_t took = now - thr->run_start;
      thr->core_time    = thr->core_time
         ? (thr->core_time * 7 + took) / 8 : took;
      /* For the statistics snapshot the video thread publishes */
      retro_atomic_store_relaxed_int(&thr->core_time_us,
            (int)thr->core_time);
   }
   if (video_info)
   {
      thr->display_pacing = video_info->threaded_display_pacing;
      thr->fast_forward   = video_info->input_driver_nonblock_state;
      thr->core_running   = video_info->core_running;
      thr->menu_content_rate = video_info->menu_content_rate;
      thr->vblank_pacing  = video_info->threaded_pacing_vblank;
      retro_atomic_store_relaxed_int(&thr->display_pacing_pub,
            thr->display_pacing ? 1 : 0);
   }

   if (!thr->nonblock)
      waited = video_thread_frame_pace(thr, video_info);
   /* The push time and the hold's start are after the wait, if there
    * was one; otherwise the entry read still is now. */
   if (waited)
   {
      now = VIDEO_THREAD_NOW(video_info);
      if (timed)
         c_wait = (uint64_t)cpu_features_get_perf_counter() - c_in;
   }

   /* A hardware-rendered frame: there is no pixel data to copy, the
    * core's image lives in the HW ring. Publish the HW slot the core
    * just filled through whichever ring slot is free. */
   hw_slot = -1;
   if (frame_ == RETRO_HW_FRAME_BUFFER_VALID)
   {
      /* One GL context: the publish gives it up once the frame is
       * captured, the present needs it; taken back after the hold
       * below, before the core gets video_refresh() back. A push from
       * outside the core's run (the menu's) held nothing and takes
       * nothing back. */
      ctx_held = video_thread_hw_ctx_held(thr);
      hw_slot  = video_thread_hw_publish(thr, &taken_back);
      video_thread_hw_ctx_release(thr, false);
      frame_   = NULL;
      /* No ring: the driver cannot take a hardware frame from this
       * thread. frame_ is NULL now, which this function treats as a
       * dupe, rather than read as pixels. */
   }

   /* A frame rendered straight into the lent buffer: publish it, no
    * copy. A lent ring slot was kept free by the loan, so it is still
    * neither pending nor being rendered, and it is the slot. A lent
    * spare goes to whichever slot the pick below chooses, swapped in by
    * pointer; the buffer it displaces is the next spare. The frame may
    * start anywhere inside the buffer and carry any pitch: a core that
    * renders a whole surface into the loan and crops by pointer offset,
    * or keeps its own stride, is still in place. Any other push means
    * the core rendered elsewhere; the loan lapses and the slot is
    * picked as usual. */
   if (thr->frame.lent >= 0)
   {
      unsigned l = (unsigned)thr->frame.lent;
      /* Compared as integers: a core that rendered elsewhere pushes a
       * pointer into some other object, and ordering two pointers into
       * different objects with < is undefined in C. The subtraction
       * cannot wrap once the address is known to be at or past the
       * buffer's start. */
      uintptr_t f = (uintptr_t)frame_;
      uintptr_t b = (l == VIDEO_THREAD_LEND_SPARE)
         ? (uintptr_t)thr->frame.spare
         : (uintptr_t)thr->frame.slot[l].buffer;
      thr->frame.lent = -1;
      if (f && f >= b && f - b < thr->frame.buffer_size)
      {
         zero_copy = true;
         lent_off  = (size_t)(f - b);
         if (l == VIDEO_THREAD_LEND_SPARE)
            spare_in = true;
         else
            slot   = l;
      }
      else
         thr->handoff.lapsed++;
   }

   /* Pick the slot to fill; a zero-copy frame in a ring slot is
    * already in it */
   if (!(zero_copy && !spare_in))
   {
      slot = video_thread_ring_pick(thr, !frame_ && hw_slot < 0
            && !thr->movie_next.pending && !thr->movie_next.reset,
            &dropped, &dupe_dropped);
      if (dropped)
         thr->miss_count++;
      if (dropped && !dupe_dropped)
         video_thread_hw_drop(thr, thr->frame.slot[slot].hw_slot);
   }
   /* A push the hardware ring took frames back for counts as one that
    * replaced a frame does: once. */
   if (taken_back && !dropped)
   {
      thr->miss_count++;
      dropped = true;
   }

   /* The picked slot is unclaimed, so the worker holds no pointer into
    * its buffer; it reads the new one after claiming it, which the
    * publish below orders. */
   if (spare_in)
   {
      int displaced                  = thr->frame.slot[slot].mem;
      thr->frame.slot[slot].mem      = thr->frame.spare_mem;
      thr->frame.slot[slot].buffer   = thr->frame.spare;
      thr->frame.spare_mem           = displaced;
      thr->frame.spare               = thr->frame.mem[displaced].ptr;
   }
   /* Already in a slot: the cached frame redrawn, out of the loan the
    * core rendered into or this push's earlier copy. The picked slot
    * reads it there; copied, it could be copied over itself. */
   else if (!zero_copy && frame_ && !dupe_dropped)
   {
      int m = video_thread_frame_held(thr, frame_, dims, pitch, repeat,
            &lent_off, &held_pitch);
      if (m >= 0)
      {
         zero_copy                    = true;
         /* A core that pushes from there again may have drawn anew */
         if (repeat)
            pixels_id                 = thr->frame.mem[m].pixels_id;
         thr->frame.slot[slot].mem    = m;
         thr->frame.slot[slot].buffer = thr->frame.mem[m].ptr;
      }
   }
   if (!repeat)
      thr->frame.rep.mem = -1;

   /* Recording buffers stopped earlier that no slot in flight names */
   if (((video_thread_private_t*)thr)->rec_retired)
      video_thread_rec_reap(thr);

   if (!dupe_dropped)
   {
      const uint8_t *src   = (const uint8_t*)frame_;
      uint8_t       *dst;
      unsigned copy_stride;
      unsigned row_bytes;
      video_thread_private_t *priv = (video_thread_private_t*)thr;
      unsigned rows;

      /* A slot buffer a frame in flight still reads is swapped for a
       * free one. With none to be had, which takes the GPU holding
       * every one, the frame is not taken: the push stands as a dupe. */
      if (     src && !zero_copy
            && !video_thread_slot_writable(thr, slot, filter_bpp || convert
                  ? VIDEO_THREAD_TAKE_CACHED : VIDEO_THREAD_TAKE_DRIVER))
      {
         thr->miss_count++;
         src = NULL;
      }
      priv->packed[slot].active = false;
      dst = thr->frame.slot[slot].buffer;
      /* The slot holds the maximum geometry the core declared at init.
       * A core is free to hand over a bigger frame than that, so publish
       * only the rows that fit: the worker renders slot height rows out
       * of this same buffer, so an unclamped height would be read past
       * the end of the allocation whether or not anything was copied
       * into it. A stride too wide for a single row yields zero. A
       * hardware frame stays in the core's image and keeps its size. */
      rows                 = video_thread_slot_rows(thr, width,
            filter_bpp, &copy_stride);

      /* NULL repeats read no CPU slot pixels. In particular, a movie
       * import refused after admission still repeats the previous GPU
       * image at its original dimensions. */
      if (src && hw_slot < 0 && !thr->movie_next.pending && height > rows)
      {
         if (!thr->clamp_logged)
            video_thread_log_clamp(thr, dims, rows);
         height            = rows;
      }

      /* Into the driver's frame memory, rows at the pitch it reads in
       * place (a copy pads them for free), where the slot has room */
      row_bytes            = copy_stride;
      if (     src && !zero_copy && !filter_bpp && !convert && hw_slot < 0
            && thr->frame.pitch_align > 1
            && thr->frame.mem[thr->frame.slot[slot].mem].id)
      {
         unsigned a      = thr->frame.pitch_align;
         unsigned padded = (copy_stride + a - 1) / a * a;
         if (padded && (size_t)height <= thr->frame.buffer_size / padded)
            copy_stride  = padded;
      }

      if (zero_copy)
      {
         /* Already in place, at lent_off into the slot and with the
          * pitch the core pushed (the one it was given, or its own).
          * Rows past the slot are cropped as for a copied frame. */
         if (held_pitch)
            copy_stride = held_pitch;
         else if (pitch)
            copy_stride = (unsigned)pitch;
         /* Rows that fit between the offset and the end of the slot,
          * without forming height * stride, which can wrap. */
         if (copy_stride)
         {
            size_t available = thr->frame.buffer_size - lent_off;
            size_t room      = available / copy_stride;
            unsigned align   = thr->driver->unpadded_tail_alignment;
            /* A single host row has no next row to locate. Its visible
             * bytes are already a complete tightly pitched frame. */
            if (!room && height == 1 && row_bytes && row_bytes <= available
                  && (align <= 1 || !((uintptr_t)src & (align - 1)))
                  && !thr->frame.mem[thr->frame.slot[slot].mem].id)
               copy_stride = row_bytes;
            else if ((size_t)height > room)
            {
               uint8_t *packed = NULL;
               height = video_thread_frame_tail(thr, slot, src,
                     src == dst + lent_off && pitch == copy_stride,
                     filter_bpp || convert, height, row_bytes, copy_stride,
                     available, &packed);
               if (packed)
               {
                  priv->packed[slot].active = true;
                  dst         = packed;
                  copy_stride = row_bytes;
                  zero_copy   = false;
               }
            }
         }
         else
            height = 0;
         if (zero_copy)
            thr->frame.zero_copy_count++;
      }
      /* The null callback reads presentation metadata only. Publish the
       * real frame as usual, without copying pixels no worker consumes. */
      if (!zero_copy && src
            && (thr->driver->frame != video_null_frame || filter_bpp || convert))
      {
         uint64_t c0 = timed ? (uint64_t)cpu_features_get_perf_counter() : 0;
         if (pitch == row_bytes && copy_stride == row_bytes)
            memcpy(dst, src, (size_t)height * copy_stride);
         else
         {
            unsigned i;
            for (i = 0; i < height; i++)
               memcpy(dst + (size_t)i * copy_stride,
                     src + (size_t)i * pitch, row_bytes);
         }
         if (timed)
            c_copy = (uint64_t)cpu_features_get_perf_counter() - c0;
         copied = (size_t)height * row_bytes;
         thr->frame.rep.mem = -1;
         if (repeat && hw_slot < 0 && !priv->packed[slot].active)
            video_thread_frame_note_repeat(thr, slot, frame_, dims, pitch,
                  copy_stride);
      }

      /* New pixels in the slot's buffer */
      if (src && hw_slot < 0 && !pixels_id)
      {
         if (!++thr->frame.pixels_id)
            thr->frame.pixels_id = 1;
         pixels_id = thr->frame.pixels_id;
         if (thr->frame.slot[slot].mem >= 0)
            thr->frame.mem[thr->frame.slot[slot].mem].pixels_id = pixels_id;
      }

      video_thread_slot_movie(thr, slot);
      thr->frame.slot[slot].dims   = VIDEO_SCALE_PACK(width, height);
      thr->frame.slot[slot].offset = zero_copy ? lent_off : 0;
      thr->frame.slot[slot].count  = frame_count;
      thr->frame.slot[slot].pushed_at = now;
      thr->frame.slot[slot].input_at  = video_info ? video_info->input_poll_time : 0;
      thr->frame.slot[slot].hw_slot = hw_slot;
      /* Nothing was put in the slot: not a lent slot the core filled,
       * not a copy, not a hardware frame. What the buffer holds is the
       * frame from some earlier push, and must not be shown as this
       * one. */
      thr->frame.slot[slot].dupe    = !zero_copy && !src && hw_slot < 0;
      thr->frame.slot[slot].refused_pixels = frame_ && !src;
      /* Textures released since the last handoff ride with this frame,
       * ahead of any the slot still carries from a frame it held that
       * was replaced before the video thread drew it */
      if (!mpsc_stack_empty(&thr->tex_retire))
         video_thread_slot_tex_retire(thr, slot);
      ((video_thread_private_t*)thr)->rec_slot[slot]     = ((video_thread_private_t*)thr)->rec;
      thr->frame.slot[slot].pitch  = copy_stride;

      /* Hand the caller's video_frame_info_t across with the frame data.
       * It was built by video_driver_frame() on this thread; rebuilding
       * it on the worker races the main thread's writes to
       * video_driver_st and runloop_state. */
      if (video_info)
      {
         const video_views_redraw_t *views = &thr->video_st->views_published;
         memcpy(&thr->frame.slot[slot].video_info, video_info,
               VIDEO_FRAME_INFO_BYTES(video_info));
         thr->frame.slot[slot].video_info.frame_pixels_id = pixels_id;
         if (thr->frame.slot[slot].views.serial != views->serial)
            video_views_redraw_copy(&thr->frame.slot[slot].views, views);
#ifdef HAVE_OZONE
         if (video_info->menu.ozone_color_theme)
            thr->frame.slot[slot].video_info.menu.ozone_color_theme =
                  (const char*)memcpy(thr->frame.slot[slot].menu_ozone_color_theme,
                        video_info->menu.ozone_color_theme,
                        sizeof(thr->frame.slot[slot].menu_ozone_color_theme));
#endif
#ifdef HAVE_MENU
         if (video_info->menu.msgbox)
         {
            strlcpy(thr->frame.slot[slot].menu_msgbox,
                  video_info->menu.msgbox,
                  sizeof(thr->frame.slot[slot].menu_msgbox));
            thr->frame.slot[slot].video_info.menu.msgbox =
                  thr->frame.slot[slot].menu_msgbox;
         }
#endif
         /* The producer owns one buffer and each slot owns one.
          * Only exchange them once this slot is ours to publish. */
         if (!video_info->stat_text_len)
            thr->frame.slot[slot].video_info.stat_text = "";
         else
         {
            struct video_thread_frame_slot *out = &thr->frame.slot[slot];
            size_t len = video_info->stat_text_len;
            if (len >= VIDEO_STAT_TEXT_SIZE)
               len = VIDEO_STAT_TEXT_SIZE - 1;
            if (video_info->stat_text == thr->stat_write)
            {
               char *spare     = out->stat_owned;
               out->stat_owned = thr->stat_write;
               thr->stat_write = spare;
            }
            else
               memmove(out->stat_owned, video_info->stat_text, len);
            out->stat_owned[len]          = '\0';
            out->video_info.stat_text     = out->stat_owned;
            out->video_info.stat_text_len = len;
         }
#ifdef HAVE_VIDEO_WINDOWS
         if (video_info->windows)
            video_thread_windows_slot(thr, slot, video_info->windows);
#endif
#ifdef HAVE_GFX_WIDGETS
         /* The widget paths, for the same reason: this thread may write
          * the settings they point at while the frame is drawn. Copied
          * when they differ from what the slot holds, which after the
          * first frame is never - they are paths, and the setting
          * behind them changes when somebody changes it. */
         video_thread_slot_widget_paths(&thr->frame.slot[slot],
               video_info);
#endif
      }
      else
      {
         thr->frame.slot[slot].video_info.stat_text = "";
         thr->frame.slot[slot].video_info.stat_text_len = 0;
         thr->frame.slot[slot].video_info.statistics_show = false;
      }

      if (msg)
         strlcpy(thr->frame.slot[slot].msg, msg,
               sizeof(thr->frame.slot[slot].msg));
      else
         *thr->frame.slot[slot].msg = '\0';

#ifdef HAVE_VIDEO_FILTER
      thr->frame.slot[slot].filter_bpp = filter_bpp;
      if (filter_bpp)
      {
         thr->frame.slot[slot].filter         = thr->video_st->state_filter;
         thr->frame.slot[slot].filter_buf     = thr->video_st->state_buffer;
         thr->frame.slot[slot].filter_serial  = thr->video_st->state_serial;
         thr->frame.slot[slot].filter_out_bpp = thr->video_st->state_out_bpp;
      }
#endif
      thr->frame.slot[slot].convert    = convert;
#ifdef HAVE_GFX_WIDGETS
      thr->frame.slot[slot].status_text_len = thr->status_text_len;
      if (thr->status_text_len)
      {
         /* Exchange buffers only on submission. A dropped dupe
          * leaves the staged text available for the next frame. */
         uint16_t spare = thr->frame.slot[slot].status_text_idx;
         thr->frame.slot[slot].status_text_idx = thr->status_text_idx;
         thr->status_text_idx = spare;
         thr->status_text_len = 0;
      }
#endif
   }

   /* Nothing was queued for a dropped dupe; the real frame it would
    * have replaced is still pending. */
   if (!dupe_dropped)
      video_thread_ring_publish(thr);

   if (timed)
      video_thread_handoff_account(thr,
            (uint64_t)cpu_features_get_perf_counter() - c_in - c_wait,
            c_copy, c_wait, copied, hw_slot >= 0, zero_copy, waited,
            dropped);

#ifdef HAVE_MENU
   if (retro_atomic_load_relaxed_int(&thr->texture.enable)
         & VIDEO_THREAD_TEXTURE_ENABLE)
   {
      /* Unbounded wait that may run on the main thread; the worker can
       * marshal main-thread-only work (e.g. Vulkan swapchain recreation
       * on resize) via cocoa_main_thread_sync() before completing the
       * frame, so the drain pumps the trampoline while waiting. The
       * timed frame-pacing wait above needs no such treatment: it
       * breaks after at most one frame period and the main runloop then
       * drains common modes. */
      video_thread_ring_drain(thr);
   }
#endif
   if (!dropped)
      thr->hit_count++;

   video_thread_pace_hold(thr, video_info, now,
         video_info->driver_pacing_id != 0,
         video_info->refresh_rate > 0.0f
         ? (retro_time_t)(1000000.0f / video_info->refresh_rate) : 0);

   /* One GL context: the publish handed it to the video thread with
    * the frame; taken back once that pass is done with it. */
   if (ctx_held)
      video_thread_hw_ctx_take(thr, false);

   thr->last_time = VIDEO_THREAD_NOW(video_info);
   thr->run_start = thr->last_time;

   if (timed)
      video_thread_handoff_latch(thr,
            (uint64_t)cpu_features_get_perf_counter() - c_now,
            (uint64_t)(thr->last_time - t_now));

   return true;
}

static void video_thread_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      /* nonblock also drives this side's paced wait in
       * video_thread_frame(); the wrapped driver gets all three. */
      thr->nonblock = state;
      if (!queued)
         pkt = &fallback;
      pkt->type                         = CMD_SET_NONBLOCK;
      pkt->data.nonblock.nonblock       = state;
      pkt->data.nonblock.adaptive_vsync = adaptive_vsync_enabled;
      pkt->data.nonblock.swap_interval  = swap_interval;
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static bool video_thread_init(thread_video_t *thr,
      const video_info_t info)
{
   unsigned copy;
   thread_packet_t pkt;

   thr->video_st            = video_state_get_ptr();
   thr->stat_write          = thr->video_st->stat_text;
   ((video_thread_private_t*)thr)->retained_stats =
         ((video_thread_private_t*)thr)->stats_spare;
   thr->frame.slot[0].stat_owned = thr->frame.slot[0].stat_text;
   thr->frame.slot[1].stat_owned = thr->frame.slot[1].stat_text;
   video_thread_thr_capture = thr;
#ifndef RETRO_ATOMIC_HAS_PTR
   if (!(thr->lock        = slock_new()))
      return false;
#endif
   retro_triple_buffer_init(&thr->texture.frames, &thr->texture.slot[0],
         &thr->texture.slot[1], &thr->texture.slot[2]);
   if (!retro_eventcount_init(&thr->reply_ec))
      return false;
   if (!retro_eventcount_init(&thr->user_ec))
      return false;
   if (!retro_eventcount_init(&thr->frame.ring))
      return false;
   thr->ring_timeout_precise = retro_eventcount_timeout_precise();
   if (!retro_eventcount_init(&thr->work))
      return false;
   mpsc_stack_init(&thr->tex_retire);

   {
      unsigned i;
      video_thread_private_t *priv = (video_thread_private_t*)thr;
      size_t max_size        = info.input_scale * RARCH_SCALE_BASE;
      max_size              *= max_size;
      max_size              *= info.source_fp16 ? 8 :
         (info.rgb32 ? sizeof(uint32_t) : sizeof(uint16_t));
      thr->frame.hw_token_slots =
         thr->video_st->hw_render.context_type != RETRO_HW_CONTEXT_NONE;

      for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      {
         retro_atomic_int_init(&thr->frame.mem[i].busy, 0);
         retro_atomic_int_init(&priv->mapping[i].ready, 0);
      }
      for (i = 0; i < VIDEO_THREAD_FRAME_MEM_DRIVER; i++)
         retro_atomic_int_init(&priv->mapping_pending[i].ready, 0);
      for (i = 0; i < 2; i++)
         thr->frame.slot[i].mem = (int)i;

      thr->frame.spare_mem   = -1;
      thr->frame.buffer_size = max_size;
      thr->frame.pixel_capacity = max_size
         >> (info.source_fp16 ? 3 : (info.rgb32 ? 2 : 1));
      thr->frame.lent        = -1;
      thr->frame.rep.mem     = -1;
      retro_atomic_int_init(&thr->frame.state, VIDEO_THREAD_RING_MAKE(0, 0, false));
   }
   retro_atomic_int_init(&thr->overlay_pending, 0);
   retro_atomic_int_init(&thr->overlay_answer, 1);

   thr->info                 = info;
   /* PRESENTABLE is the default the video thread applies when the
    * context has no answer, so the runloop is not told there is nothing
    * to present to during the frames before the first one completes. */
   retro_atomic_int_init(&thr->win_flags, VIDEO_THREAD_WIN_ALIVE
         | VIDEO_THREAD_WIN_FOCUS | VIDEO_THREAD_WIN_PRESENTABLE
         | VIDEO_THREAD_WIN_HAS_WINDOWED);
   retro_atomic_int_init(&thr->win_poll, 0);
   retro_atomic_int_init(&thr->worker_running, 1);
   retro_atomic_int_init(&thr->frame.hw_handoff, 0);
   retro_atomic_int_init(&thr->shader_offs,    0);
   retro_atomic_int_init(&thr->deferred_head,  0);
   retro_atomic_int_init(&thr->deferred_tail,  0);
   retro_atomic_int_init(&thr->aspect_ratio_pending, 0);
   /* A ring that cannot be allocated is simply never used: every
    * setter then sends the waiting way, as it did before. */
   thr->deferred = (thread_packet_t*)calloc(VIDEO_THREAD_DEFERRED_MAX,
         sizeof(*thr->deferred));
   retro_atomic_int_init(&thr->scale_packed, 0);
   mpsc_stack_init(&thr->async.in);
   mpsc_stack_init(&thr->async.out);
   retro_atomic_int_init(&thr->send_cmd, CMD_VIDEO_NONE);
   retro_atomic_int_init(&thr->frame.stock_loan, 0);
   retro_atomic_int_init(&thr->repeat_request, 0);
   retro_atomic_int_init(&thr->repeat_group, 0);
   retro_atomic_int_init(&thr->drain_pending, 0);
   thr->vblank_wait = video_display_server_wait_vblank;
   thr->vblank_held = VIDEO_THREAD_VBLANK_TRUST;
   retro_atomic_int_init(&thr->movie_capable, 0);
   video_thread_movie_state_init(&thr->movie_state);
   retro_atomic_int_init(&thr->core_time_us, 0);
   retro_atomic_int_init(&thr->display_pacing_pub, 0);
   retro_atomic_int_init(&thr->content_period_us, 0);
   retro_atomic_int_init(&thr->margin_extra_us, 0);
   /* The swap count outlives the driver. What a reader finds before the
    * first publish carries it on, rather than dropping to 0 over every
    * restart. */
   for (copy = 0; copy < 2; copy++)
      video_thread_stat_put64(thr->stats[copy], VIDEO_THREAD_STAT_SWAPS_LO,
            thr->video_st->swap_count);
   thr->last_time            = cpu_features_get_time_usec();

   if (!(thr->thread = video_thread_host_run(thr)))
      return false;

   pkt.type                  = CMD_INIT;

   video_thread_send_and_wait_user_to_thread(thr, &pkt);

   return pkt.data.b;
}

/* The deferred load's begin and step run where the driver's chain
 * lives.  begin waits: it is short and the main thread needs its
 * answer.  A step is posted and runs between frames with the load
 * marked busy, so the main thread's tick returns at once and asks
 * again next frame; one it means as a cancel waits, since the caller
 * frees the driver, or starts another load, when it returns.
 * A screen preset's load (lent) never waits but at the teardown: its
 * begin and its steps, the cancel too, are posted. */

/* Posted with the load marked busy; false, busy clear again, when
 * there was no room: the tick asks on a later frame. With no worker
 * or no ring there never will be, and the load is left failed. */
static bool video_thread_shader_load_post(thread_video_t *thr,
      enum thread_cmd type, shader_load_deferred_t *deferred)
{
   thread_packet_t *pkt;
   int head, tail;

   retro_atomic_store_release_int(&deferred->busy, 1);
   if (!(pkt = video_thread_defer_begin(thr, &head, &tail)))
   {
      if (     !thr->thread
            || !thr->deferred
            || !retro_atomic_load_acquire_int(&thr->worker_running))
         deferred->state = SHADER_LOAD_FAILED;
      retro_atomic_store_release_int(&deferred->busy, 0);
      return false;
   }
   pkt->type   = type;
   pkt->data.v = deferred;
   video_thread_defer_commit(thr, head, tail);
   return true;
}

static bool video_thread_shader_load_begin(void *data,
      shader_load_deferred_t *deferred)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr || !thr->driver || !thr->driver->shader_load_begin
         || !thr->driver->shader_load_step)
      return false;

   deferred->begin_offers_away = deferred->offers_away;
   if (deferred->lent || deferred->begin == SHADER_LOAD_BEGIN_POSTED)
      return video_thread_shader_load_post(thr, CMD_SHADER_LOAD_BEGIN,
            deferred);

   pkt.type   = CMD_SHADER_LOAD_BEGIN;
   pkt.data.v = deferred;
   video_thread_send_and_wait_user_to_thread(thr, &pkt);
   return pkt.data.b;
}

static bool video_thread_shader_load_step(void *data,
      shader_load_deferred_t *deferred)
{
   thread_packet_t fallback;
   thread_packet_t *pkt;
   int head, tail, cancel;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr || !thr->driver || !thr->driver->shader_load_step)
   {
      deferred->state = SHADER_LOAD_FAILED;
      return false;
   }

   cancel = retro_atomic_load_acquire_int(&deferred->cancel);
   if (     (deferred->lent || (cancel && deferred->next))
         && cancel != SHADER_LOAD_CANCEL_WAIT)
   {
      if (retro_atomic_load_acquire_int(&deferred->busy))
         return true;
      if (deferred->state != SHADER_LOAD_COMPILING)
         return false;
      if (video_thread_shader_load_post(thr, CMD_SHADER_LOAD_STEP, deferred))
         return true;
      return deferred->state == SHADER_LOAD_COMPILING;
   }

   if (cancel)
   {
      /* after any step still queued, which ends the load itself */
      fallback.type   = CMD_SHADER_LOAD_STEP;
      fallback.data.v = deferred;
      video_thread_send_and_wait_user_to_thread(thr, &fallback);
      return fallback.data.b;
   }

   /* the step before this one is still running, or ended the load */
   if (retro_atomic_load_acquire_int(&deferred->busy))
      return true;
   if (deferred->state != SHADER_LOAD_COMPILING)
      return false;

   retro_atomic_store_release_int(&deferred->busy, 1);
   if (deferred->current_pass >= deferred->total_passes)
      thr->shader_ending = deferred;
   pkt = deferred->finish_waits
         && deferred->current_pass >= deferred->total_passes
      ? NULL : video_thread_defer_begin(thr, &head, &tail);
   if (!pkt)
      pkt = &fallback;
   pkt->type   = CMD_SHADER_LOAD_STEP;
   pkt->data.v = deferred;
   if (pkt != &fallback)
   {
      video_thread_defer_commit(thr, head, tail);
      return true;
   }
   /* no room to post it, or it needs this thread: run it the waiting
    * way, as set_shader does */
   video_thread_send_and_wait_user_to_thread(thr, pkt);
   return pkt->data.b;
}

static bool video_thread_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   thread_packet_t pkt;
   thread_video_t *thr      = (thread_video_t*)data;

   if (!thr)
      return false;

   /* None: its answer says nothing, and the frame being drawn is not
    * waited for */
   if (     (!path || !*path)
         && thr->driver_data && thr->driver && thr->driver->set_shader
         && thr->poke && thr->poke->shader_off_posts)
   {
      int head, tail;
      thread_packet_t *post = video_thread_defer_begin(thr, &head, &tail);
      if (post)
      {
         retro_atomic_fetch_add_int(&thr->shader_offs, 1);
         post->type                 = CMD_SET_SHADER_OFF;
         post->data.set_shader.type = type;
         post->data.set_shader.path = NULL;
         video_thread_defer_commit(thr, head, tail);
         return true;
      }
   }

   pkt.type                 = CMD_SET_SHADER;
   pkt.data.set_shader.type = type;
   pkt.data.set_shader.path = path;

   video_thread_send_and_wait_user_to_thread(thr, &pkt);

   return pkt.data.b;
}

static void video_thread_set_viewport(void *data, unsigned dims,
      bool force_full, bool video_allow_rotate)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data && thr->driver && thr->driver->set_viewport)
   {
      thread_packet_t pkt;
      pkt.type                         = CMD_SET_VIEWPORT;
      pkt.data.set_viewport.dims       = dims;
      pkt.data.set_viewport.force_full = force_full;
      pkt.data.set_viewport.allow_rotate = video_allow_rotate;
      video_thread_send_and_wait_user_to_thread(thr, &pkt);
   }
}

static void video_thread_set_rotation(void *data, unsigned rotation)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t pkt;
      pkt.type   = CMD_SET_ROTATION;
      pkt.data.i = rotation;

      video_thread_send_and_wait_user_to_thread(thr, &pkt);
   }
}

/* This value is set async as stalling on the video driver for
 * every query is too slow.
 *
 * This means this value might not be correct, so viewport
 * reads are not supported for now. */
static void video_thread_viewport_info(void *data, struct video_viewport *vp)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      video_thread_read_vp(thr, vp);

      /* read_vp is what CMD_READ_VIEWPORT compares the driver's own
       * viewport against on the video thread, so it has to follow what
       * was last reported. It changes only when the viewport does - a
       * resize - so an input driver asking every poll takes no lock.
       * Every reporter writes the same published value, so a compare
       * that races another's write converges on it either way. */
      if (     (unsigned)retro_atomic_load_relaxed_int(
                  &thr->read_vp[VIDEO_THREAD_VP_POS]) != vp->pos
            || (unsigned)retro_atomic_load_relaxed_int(
                  &thr->read_vp[VIDEO_THREAD_VP_WH]) != vp->dims
            || (unsigned)retro_atomic_load_relaxed_int(
                  &thr->read_vp[VIDEO_THREAD_VP_FULL_WH]) != vp->full_dims)
      {
         retro_atomic_store_release_int(&thr->read_vp[VIDEO_THREAD_VP_POS],
               (int)vp->pos);
         retro_atomic_store_release_int(&thr->read_vp[VIDEO_THREAD_VP_WH],
               (int)vp->dims);
         retro_atomic_store_release_int(&thr->read_vp[VIDEO_THREAD_VP_FULL_WH],
               (int)vp->full_dims);
      }
   }
}

static bool video_thread_read_viewport(void *data,
      uint8_t *buffer, bool is_idle)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   pkt.type            = CMD_READ_VIEWPORT;
   pkt.data.v          = buffer;
   thr->is_idle        = is_idle;

   video_thread_send_and_wait_user_to_thread(thr, &pkt);

   return pkt.data.b;
}

static bool video_thread_read_viewport_hdr(void *data,
      uint16_t *buffer, bool is_idle, struct rpng_hdr_metadata *metadata)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;
   if (!thr)
      return false;
   pkt.type = CMD_READ_VIEWPORT_HDR;
   pkt.data.hdr_viewport.buffer = buffer;
   pkt.data.hdr_viewport.metadata = metadata;
   thr->is_idle = is_idle;
   video_thread_send_and_wait_user_to_thread(thr, &pkt);
   return pkt.data.b;
}

static void video_thread_free(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   /* Cleared before any teardown: entry points that reach the
    * wrapper through the capture stop taking this instance now. */
   if (video_thread_thr_capture == thr)
      video_thread_thr_capture = NULL;

   if (thr)
   {
      video_thread_movie_discard(&thr->movie_next);
      if (thr->thread)
      {
         thread_packet_t pkt;
         pkt.type = CMD_FREE;

         video_thread_thr_freeing = thr;
         video_thread_send_and_wait_user_to_thread(thr, &pkt);
         video_thread_thr_freeing = NULL;

         /* the thread ends here, as it always did, unless something on
          * it asked for it to be held for the next driver */
         video_thread_host_done();
         thr->thread = NULL;
      }
      else
      {
         video_thread_movie_discard(&thr->frame.slot[0].movie);
         video_thread_movie_discard(&thr->frame.slot[1].movie);
         /* If we don't have a thread,
            we must call the driver's free function ourselves. */
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
         gfx_music_gpu_lost();
#endif
         if (thr->driver_data && thr->driver && thr->driver->free)
            thr->driver->free(thr->driver_data);
      }
      video_thread_async_drop_all(thr);

      /* After the join, not before it: the video thread reads this
       * from inside driver frame callbacks, so clearing it while that
       * thread still runs is a write racing those reads - and it
       * briefly tells the rest of the frontend the wrapper is gone
       * while its thread is still presenting. */
      video_state_get_ptr()->thread_wrapper_active = false;

      /* Textures still waiting to be freed: the worker ran every
       * retire list through the driver before freeing it (CMD_FREE),
       * so only nodes posted since, if any, are left, and there is
       * no driver to send them to. */
      {
         unsigned i;
         video_thread_tex_retire_t *l;
         for (i = 0; i < 2; i++)
         {
            l                             = (video_thread_tex_retire_t*)
               thr->frame.slot[i].tex_retire;
            thr->frame.slot[i].tex_retire = NULL;
            while (l)
            {
               video_thread_tex_retire_t *next =
                  (video_thread_tex_retire_t*)l->node.next;
               if (l->job)
               {
                  if (l->job->release && l->job->img) l->job->release(l->job->img);
                  l->job->img = NULL;
                  if (l->job->done) l->job->done(l->job->user, 0);
               }
               video_thread_retire_free(thr, l);
               l = next;
            }
         }
         l = (video_thread_tex_retire_t*)mpsc_stack_drain(&thr->tex_retire);
         while (l)
         {
            video_thread_tex_retire_t *next =
               (video_thread_tex_retire_t*)l->node.next;
            if (l->job)
            {
               if (l->job->release && l->job->img) l->job->release(l->job->img);
               l->job->img = NULL;
               if (l->job->done) l->job->done(l->job->user, 0);
            }
            video_thread_retire_free(thr, l);
            l = next;
         }
      }

      /* The video thread is gone: every recording buffer can go */
      video_thread_record_stop(thr);
      video_thread_rec_free_list(((video_thread_private_t*)thr)->rec_retired);
      ((video_thread_private_t*)thr)->rec_retired = NULL;

      free(thr->deferred);
      thr->deferred = NULL;

      video_thread_host_free(((video_thread_private_t*)thr)->packed[0].data);
      video_thread_host_free(((video_thread_private_t*)thr)->packed[1].data);
      free(thr->texture.slot[0].frame);
      free(thr->texture.slot[1].frame);
      free(thr->texture.slot[2].frame);
      /* Host frame buffers: the driver's went with it (CMD_FREE) */
      {
         unsigned i;
         for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
            if (!thr->frame.mem[i].id)
               video_thread_host_free(thr->frame.mem[i].ptr);
      }
      /* A grown block no page took is the main thread's still */
      if (thr->alpha_main != thr->alpha)
         free(thr->alpha_main);
      free(thr->alpha);
      free(thr->overlay_stage[0]);
      free(thr->overlay_stage[1]);

#ifndef RETRO_ATOMIC_HAS_PTR
      slock_free(thr->lock);
#endif
      retro_eventcount_free(&thr->reply_ec);
      retro_eventcount_free(&thr->user_ec);
      retro_eventcount_free(&thr->frame.ring);
      retro_eventcount_free(&thr->work);

      RARCH_LOG(
         "Threaded video stats: Frames pushed: %u, Frames dropped: %u, Frames repeated: %llu, Zero-copy: %llu.\n",
         thr->hit_count, thr->miss_count,
         (unsigned long long)thr->frames_repeated,
         (unsigned long long)thr->frame.zero_copy_count);

      /* video_init_thread() pointed the video state at the vtable
       * embedded in this struct. Point it back at the wrapped driver's
       * static vtable before the struct goes away, so a later
       * video_driver_free_internal() reading current_video sees a live
       * driver, as it does without threading. */
      if (video_state_get_ptr()->current_video == &thr->video_thread)
         video_state_get_ptr()->current_video = (video_driver_t*)thr->driver;

      free(thr);
   }
}

#ifdef HAVE_OVERLAY
static void thread_overlay_enable(void *data, bool state)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type   = CMD_OVERLAY_ENABLE;
      pkt->data.b = state;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

/* An alpha block for @num images, every one opaque until it is set,
 * when the main thread's is smaller: the page's load hands it to the
 * video thread. NULL when the block is big enough, or none could be
 * had - an image past the block is then never set. */
static video_thread_alpha_t *thread_overlay_alpha_grow(
      thread_video_t *thr, unsigned num)
{
   video_thread_alpha_t *a;
   unsigned i;
   if (!num || (thr->alpha_main && thr->alpha_main->cap >= num))
      return NULL;
   if (!(a = (video_thread_alpha_t*)malloc(sizeof(*a)
               + num * (sizeof(retro_atomic_int_t) + sizeof(int)))))
      return NULL;
   a->mod     = (retro_atomic_int_t*)(a + 1);
   a->applied = (int*)(a->mod + num);
   a->cap     = num;
   for (i = 0; i < num; i++)
      retro_atomic_store_relaxed_int(&a->mod[i],
            video_thread_float_bits(1.0f));
   thr->alpha_main = a;
   return a;
}

/* Queue a page of @num entries of @size bytes at @src, copied: the
 * caller's array is not read again. The driver takes it before the
 * next frame; whether it did is video_thread_overlay_answer()'s.
 * False when it could not be queued, and the caller sends it. */
static bool thread_overlay_queue(thread_video_t *thr, enum thread_cmd type,
      const void *src, size_t size, unsigned num,
      video_thread_alpha_t *alpha)
{
   thread_packet_t *q;
   int head, tail;
   unsigned k = thr->overlay_sent & 1;
   size_t len = size * num;

   if (     retro_atomic_load_acquire_int(&thr->overlay_pending) >= 2
         || !(q = video_thread_defer_begin(thr, &head, &tail)))
      return false;
   /* Slot k's last page was handed on: at most one is queued, the one
    * in the other slot. */
   if (len > thr->overlay_stage_cap[k])
   {
      void *stage = realloc(thr->overlay_stage[k], len);
      if (!stage)
         return false;
      thr->overlay_stage[k]     = stage;
      thr->overlay_stage_cap[k] = len;
   }
   if (len)
      memcpy(thr->overlay_stage[k], src, len);
   q->type                = type;
   q->data.image.data     = (const struct texture_image*)thr->overlay_stage[k];
   q->data.image.textures = (const uintptr_t*)thr->overlay_stage[k];
   q->data.image.alpha    = alpha;
   q->data.image.num      = num;
   q->data.image.queued   = true;
   thr->overlay_sent++;
   retro_atomic_fetch_add_int(&thr->overlay_pending, 1);
   video_thread_defer_commit(thr, head, tail);
   return true;
}

/* The driver reads the pack's pixels when the page is handed on: the
 * caller keeps them while video_thread_overlay_answer() says one is
 * queued. */
static bool thread_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;

   pkt.data.image.alpha = thread_overlay_alpha_grow(thr, num_images);
   if (thread_overlay_queue(thr, CMD_OVERLAY_LOAD, image_data,
            sizeof(struct texture_image), num_images, pkt.data.image.alpha))
      return true;

   pkt.type              = CMD_OVERLAY_LOAD;
   pkt.data.image.data   = (const struct texture_image*)image_data;
   pkt.data.image.num    = num_images;
   pkt.data.image.queued = false;

   video_thread_send_and_wait_user_to_thread(thr, &pkt);

   return pkt.data.b;
}

static bool thread_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr)
      return false;
   /* Taken at init, on the video thread, before the reply: a driver
    * without the path has no page to queue. */
   if (!thr->overlay || !thr->overlay->load_textures)
      return false;

   pkt.data.image.alpha = thread_overlay_alpha_grow(thr, num_textures);
   if (thread_overlay_queue(thr, CMD_OVERLAY_LOAD_TEXTURES, textures,
            sizeof(*textures), num_textures, pkt.data.image.alpha))
      return true;

   pkt.type                = CMD_OVERLAY_LOAD_TEXTURES;
   pkt.data.image.data     = NULL;
   pkt.data.image.textures = textures;
   pkt.data.image.num      = num_textures;
   pkt.data.image.queued   = false;

   video_thread_send_and_wait_user_to_thread(thr, &pkt);

   return pkt.data.b;
}

int video_thread_overlay_answer(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (     !video_st->thread_wrapper_active
         || !(thr = (thread_video_t*)video_st->data))
      return 1;
   if (retro_atomic_load_acquire_int(&thr->overlay_pending))
      return -1;
   return retro_atomic_load_acquire_int(&thr->overlay_answer);
}

static void thread_overlay_tex_geom(void *data,
      unsigned idx, float x, float y, float w, float h)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type            = CMD_OVERLAY_TEX_GEOM;
      pkt->data.rect.index = idx;
      pkt->data.rect.x     = x;
      pkt->data.rect.y     = y;
      pkt->data.rect.w     = w;
      pkt->data.rect.h     = h;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_overlay_vertex_rotate(void *data,
      unsigned idx, float x, float y, float w, float h, float radians)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type              = CMD_OVERLAY_VERTEX_GEOM;
      pkt->data.rect.radians = radians;
      pkt->data.rect.index = idx;
      pkt->data.rect.x     = x;
      pkt->data.rect.y     = y;
      pkt->data.rect.w     = w;
      pkt->data.rect.h     = h;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_overlay_vertex_geom(void *data,
      unsigned idx, float x, float y, float w, float h)
{
   thread_overlay_vertex_rotate(data, idx, x, y, w, h, 0.0f);
}

static void thread_overlay_full_screen(void *data, bool enable)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type = CMD_OVERLAY_FULL_SCREEN;
      pkt->data.overlay_page.full_screen = enable;
      pkt->data.overlay_page.secondary   = thr->overlay_secondary_main;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

/* Never waited for: the value goes to the main thread's block, which
 * is the apply's from the page's load on. */
static void thread_overlay_set_alpha(void *data, unsigned idx, float mod)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      if (thr->alpha_main && idx < thr->alpha_main->cap)
         retro_atomic_store_relaxed_int(&thr->alpha_main->mod[idx],
               video_thread_float_bits(mod));
      /* Release: the value store above is visible to the apply's
       * acquire exchange. */
      retro_atomic_store_release_int(&thr->alpha_update, 1);
   }
}

/* Keep tint changes ordered with page loads and geometry. No per-page
 * tint array is needed for overlays that never animate their colors. */
static void thread_overlay_set_tint(void *data, unsigned idx, uint32_t rgb)
{
   thread_video_t *thr = (thread_video_t*)data;
   thread_packet_t fallback, *pkt;
   int head, tail;
   if (!thr)
      return;
   pkt = video_thread_defer_begin(thr, &head, &tail);
   if (!pkt)
      pkt = &fallback;
   pkt->type = CMD_OVERLAY_TINT;
   pkt->data.tint.index = idx;
   pkt->data.tint.rgb = rgb;
   if (pkt == &fallback)
      video_thread_send_and_wait_user_to_thread(thr, pkt);
   else
      video_thread_defer_commit(thr, head, tail);
}

static void thread_overlay_secondary_display(void *data, bool secondary)
{
   ((thread_video_t*)data)->overlay_secondary_main = secondary;
}

static const video_overlay_interface_t thread_overlay = {
   thread_overlay_enable,
   thread_overlay_load,
   thread_overlay_load_textures,
   thread_overlay_tex_geom,
   thread_overlay_vertex_geom,
   thread_overlay_full_screen,
   thread_overlay_set_alpha,
   thread_overlay_secondary_display,
   thread_overlay_vertex_rotate,
   thread_overlay_set_tint,
};

static void video_thread_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   thread_video_t *thr = (thread_video_t*)data;

   /* The video thread took the driver's table as it initialised it;
    * this only says whether there is one. */
   if (thr && thr->driver_data &&
         thr->driver && thr->driver->overlay_interface)
      *iface = &thread_overlay;
   else
      *iface = NULL;
}
#endif

static void thread_set_video_mode(void *data,
      unsigned dims, bool video_fullscreen)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t pkt;
      pkt.type                     = CMD_POKE_SET_VIDEO_MODE;
      pkt.data.new_mode.dims       = dims;
      pkt.data.new_mode.fullscreen = video_fullscreen;

      video_thread_send_and_wait_user_to_thread(thr, &pkt);
   }
}

static void thread_set_filtering(void *data,
      unsigned idx, bool smooth, bool ctx_scaling)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type                  = CMD_POKE_SET_FILTERING;
      pkt->data.filtering.index  = idx;
      pkt->data.filtering.smooth = smooth;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_set_hdr_menu_nits(void *data, float menu_nits)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type               = CMD_POKE_SET_HDR_MENU_NITS;
      pkt->data.hdr.menu_nits = menu_nits;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_set_hdr_paper_white_nits(void *data, float paper_white_nits)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type                      = CMD_POKE_SET_HDR_PAPER_WHITE_NITS;
      pkt->data.hdr.paper_white_nits = paper_white_nits;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_set_hdr_expand_gamut(void *data, unsigned expand_gamut)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type                  = CMD_POKE_SET_HDR_EXPAND_GAMUT;
      pkt->data.hdr.expand_gamut = expand_gamut;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_set_hdr_scanlines(void *data, bool hdr_scanlines)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type                = CMD_POKE_SET_HDR_SCANLINES;
      pkt->data.hdr.scanlines  = hdr_scanlines;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_set_hdr_subpixel_layout(void *data, unsigned hdr_subpixel_layout)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type                        = CMD_POKE_SET_HDR_SUBPIXEL_LAYOUT;
      pkt->data.hdr.subpixel_layout    = hdr_subpixel_layout;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}


static void thread_get_video_output_size(void *data,
      unsigned *dims, char *desc, size_t desc_len)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data &&
         thr->poke && thr->poke->get_video_output_size)
      thr->poke->get_video_output_size(thr->driver_data,
         dims, desc, desc_len);
}

static void thread_get_video_output_prev(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data &&
         thr->poke && thr->poke->get_video_output_prev)
      thr->poke->get_video_output_prev(thr->driver_data);
}

static void thread_get_video_output_next(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data &&
         thr->poke && thr->poke->get_video_output_next)
      thr->poke->get_video_output_next(thr->driver_data);
}

static void thread_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      if (     !thr->thread
            || sthread_get_thread_id(thr->thread)
               == sthread_get_current_thread_id())
      {
         if (thr->driver_data && thr->poke && thr->poke->set_aspect_ratio)
            thr->poke->set_aspect_ratio(thr->driver_data, aspect_ratio_idx);
         return;
      }

      /* Like apply_state_changes: taken before the next frame. */
      retro_atomic_store_release_int(&thr->aspect_ratio_pending,
            (int)aspect_ratio_idx + 1);
   }
}

static void thread_set_view_count(void *data, unsigned count)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t pkt;
      bool more        = count > thr->views_asked;
      thr->views_asked = count;
      if (more && thr->poke && thr->poke->views_grow_posts)
      {
         int head, tail;
         thread_packet_t *post = video_thread_defer_begin(thr, &head, &tail);
         if (post)
         {
            post->type   = CMD_POKE_SET_VIEW_COUNT;
            post->data.i = (int)count;
            video_thread_defer_commit(thr, head, tail);
            return;
         }
      }
      pkt.type   = CMD_POKE_SET_VIEW_COUNT;
      pkt.data.i = (int)count;

      /* Waits: the driver parses its shader preset here, which reads
       * settings the main thread must not be writing meanwhile. */
      video_thread_send_and_wait_user_to_thread(thr, &pkt);
   }
}

/* Posted: nothing is parsed for it. Without room, the caller has the
 * chains built the way that waits. */
static bool thread_grow_view_count(void *data, unsigned count)
{
   int head, tail;
   thread_packet_t *pkt;
   thread_video_t *thr = (thread_video_t*)data;
   if (     !thr || !thr->driver_data || !thr->poke
         || !thr->poke->grow_view_count
         || !(pkt = video_thread_defer_begin(thr, &head, &tail)))
      return false;
   thr->views_asked = count;
   pkt->type        = CMD_POKE_GROW_VIEW_COUNT;
   pkt->data.i      = (int)count;
   video_thread_defer_commit(thr, head, tail);
   return true;
}

/* The ring slots hold a frame of the new format and scale, grown here
 * on the main thread with the worker idle and no slot lent. The slots
 * take new host buffers and the old host buffers go; the driver's frame
 * memory too small for the new size is let go on the video thread
 * (CMD_POKE_SET_FRAME_FORMAT), which provisions the slots from it again.
 * The spare is taken again the next time a loan needs it. */
static bool video_thread_frame_slots_fit(thread_video_t *thr,
      bool rgb32, unsigned input_scale)
{
   unsigned i;
   bool withdrawn;
   uint8_t *buf[2];
   size_t slot_size;
   size_t size = (size_t)input_scale * RARCH_SCALE_BASE;
   size       *= size;
   size       *= thr->info.source_fp16 ? 8 :
      (rgb32 ? sizeof(uint32_t) : sizeof(uint16_t));

   /* A worker redraw may still read the stock loan; only replacing
    * the buffers needs it back. */
   withdrawn = video_thread_stock_withdraw(thr);
   if (size <= thr->frame.buffer_size)
      return true;
   if (!withdrawn || thr->frame.lent >= 0)
      return false;

   slot_size = thr->frame.hw_token_slots ? VIDEO_THREAD_FRAME_MEM_TOKEN : size;
   buf[0] = video_thread_host_alloc(slot_size);
   buf[1] = buf[0] ? video_thread_host_alloc(slot_size) : NULL;
   if (!buf[1])
   {
      video_thread_host_free(buf[0]);
      return false;
   }
   /* The cached frame may name a buffer about to go */
   video_driver_cached_frame_retire();
   thr->frame.rep.mem = -1;
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      if (thr->frame.mem[i].ptr && !thr->frame.mem[i].id)
      {
         video_thread_host_free(thr->frame.mem[i].ptr);
         thr->frame.mem[i].ptr  = NULL;
         thr->frame.mem[i].size = 0;
      }
   thr->frame.spare_mem   = -1;
   thr->frame.spare       = NULL;
   thr->frame.slot[0].mem = -1;
   thr->frame.slot[1].mem = -1;
   for (i = 0; i < 2; i++)
   {
      int e = 0;
      /* Two entries are free: the driver holds at most
       * VIDEO_THREAD_FRAME_MEM_DRIVER */
      while (thr->frame.mem[e].ptr)
         e++;
      thr->frame.mem[e].ptr     = buf[i];
      thr->frame.mem[e].size    = slot_size;
      thr->frame.mem[e].cached  = true;
      thr->frame.slot[i].mem    = e;
      thr->frame.slot[i].buffer = buf[i];
   }
   thr->frame.buffer_size = size;
   thr->frame.pixel_capacity = size
      >> (thr->info.source_fp16 ? 3 : (thr->info.rgb32 ? 2 : 1));
   return true;
}

static bool thread_set_frame_format(void *data, bool rgb32,
      unsigned input_scale)
{
   thread_packet_t pkt;
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr || !thr->poke || !thr->poke->set_frame_format)
      return false;

   /* No frame in flight reads a slot or the driver's textures */
   video_thread_ring_drain(thr);
   if (!video_thread_frame_slots_fit(thr, rgb32, input_scale))
      return false;

   pkt.type                          = CMD_POKE_SET_FRAME_FORMAT;
   pkt.data.frame_format.rgb32       = rgb32;
   pkt.data.frame_format.input_scale = input_scale;
   pkt.data.frame_format.ret         = false;
   video_thread_send_and_wait_user_to_thread(thr, &pkt);
   if (!pkt.data.frame_format.ret)
      return false;

   thr->info.rgb32       = rgb32;
   thr->info.input_scale = input_scale;
   thr->frame.pixel_capacity = thr->frame.buffer_size
      >> (thr->info.source_fp16 ? 3 : (rgb32 ? 2 : 1));
   return true;
}

static void thread_hw_context_destroying(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t pkt;
      pkt.type = CMD_POKE_HW_CONTEXT_DESTROYING;

      /* Waits: the core's context_destroy runs when this returns. */
      video_thread_send_and_wait_user_to_thread(thr, &pkt);
   }
}

static void thread_hw_context_destroyed(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t pkt;
      pkt.type = CMD_POKE_HW_CONTEXT_DESTROYED;

      /* Waits: the core's library closes when this returns. */
      video_thread_send_and_wait_user_to_thread(thr, &pkt);
   }
}

/* Direct, as the runloop asks every iteration: the driver answers from
 * what its headset thread publishes and from what only init and free
 * change, which this thread waits out. */
static float thread_get_headset_refresh(void *data, float *rates,
      unsigned cap, unsigned *count)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (     thr && thr->driver_data
         && thr->poke && thr->poke->get_headset_refresh)
      return thr->poke->get_headset_refresh(thr->driver_data, rates, cap,
            count);
   return 0.0f;
}

static struct video_thread_menu_texture *thread_menu_texture_back(
      thread_video_t *thr, bool rgb32, unsigned dims)
{
   size_t width  = VIDEO_SCALE_W(dims);
   size_t height = VIDEO_SCALE_H(dims);
   size_t bpp    = rgb32 ? sizeof(uint32_t) : sizeof(uint16_t);

   if (!thr || !width || !height || width > (size_t)-1 / height / bpp)
      return NULL;

   /* The back slot is the main thread's alone until it is published. */
   return (struct video_thread_menu_texture*)
      retro_triple_buffer_back(&thr->texture.frames);
}

/* Dimensions have already been checked by thread_menu_texture_back. */
static INLINE void *thread_menu_texture_host(struct video_thread_menu_texture *t,
      size_t required)
{
   if (!t->frame || required > t->frame_cap)
   {
      void *tmp_frame = realloc(t->frame, required);
      if (!tmp_frame)
         return NULL;
      t->frame     = tmp_frame;
      t->frame_cap = required;
   }
   return t->frame;
}

void *video_thread_get_menu_framebuffer(unsigned dims, bool rgb32,
      size_t *pitch)
{
   struct video_thread_menu_texture *t;
   thread_video_t *thr = video_thread_thr_capture;

   if (!thr || !video_driver_thread_wrapper_active())
      return NULL;
   t = thread_menu_texture_back(thr, rgb32, dims);
   if (t)
   {
      unsigned i;
      size_t tight_pitch = (size_t)VIDEO_SCALE_W(dims)
         * (rgb32 ? sizeof(uint32_t) : sizeof(uint16_t));
      size_t height = VIDEO_SCALE_H(dims);
      if (pitch)
         *pitch = tight_pitch;
      if (t->mem)
      {
         retro_atomic_store_release_int(&thr->texture.mem[t->mem - 1].state,
               VIDEO_THREAD_MENU_READY);
         t->mem = 0;
      }
      retro_atomic_store_release_int(&thr->texture.request_dims, (int)dims);
      for (i = 0; i < VIDEO_THREAD_MENU_MEM; i++)
      {
         struct video_thread_menu_mem *m = &thr->texture.mem[i];
         size_t row_pitch;
         if (!retro_atomic_cas_int(&m->state,
                  VIDEO_THREAD_MENU_READY, VIDEO_THREAD_MENU_CPU))
            continue;
         row_pitch = (tight_pitch + m->pitch_align - 1)
            & ~((size_t)m->pitch_align - 1);
         if (     row_pitch && row_pitch <= (size_t)-1 / height
               && m->size >= row_pitch * height
               && (pitch || row_pitch == tight_pitch))
         {
            if (pitch)
               *pitch = row_pitch;
            t->mem = i + 1;
            t->dims = dims;
            t->rgb32 = rgb32;
            return m->ptr;
         }
         retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_READY);
      }
      return thread_menu_texture_host(t, tight_pitch * height);
   }
   return NULL;
}

static void thread_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims, float alpha)
{
   thread_video_t *thr = (thread_video_t*)data;
   struct video_thread_menu_texture *t;

   if (!frame || !(t = thread_menu_texture_back(thr, rgb32, dims)))
      return;
   if (t->mem)
   {
      struct video_thread_menu_mem *m = &thr->texture.mem[t->mem - 1];
      if (frame != m->ptr || dims != t->dims || rgb32 != t->rgb32)
      {
         bool stale = frame == m->ptr;
         retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_READY);
         t->mem = 0;
         if (stale)
            return;
      }
   }
   if (!t->mem)
   {
      size_t size = ((size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims))
         << (rgb32 ? 2 : 1);
      if (!t->frame || size > t->frame_cap)
      {
         if (frame == t->frame || !thread_menu_texture_host(t, size))
            return;
      }
      if (frame != t->frame)
         memcpy(t->frame, frame, size);
   }
   t->rgb32 = rgb32;
   t->dims  = dims;
   t->alpha = alpha;
   retro_triple_buffer_publish(&thr->texture.frames);
}

/* The core asks for a buffer to render the next frame into. Lend it a
 * ring slot that neither side holds, or the spare when both slots are
 * taken, so the frame lands where the video thread will read it and
 * the push copies nothing. Declined when the geometry does not fit a
 * slot, or when the spare cannot be allocated (the push then copies).
 * The buffer may be the driver's frame memory, which the GPU reads
 * where it lies; memory_flags says whether a core that reads its frame
 * back - a wipe, a screenshot - reads it at cached speed. A core that
 * never asks is unaffected. */
static bool thread_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   thread_video_t *thr = (thread_video_t*)data;
   unsigned slot;
   int      mem, take;

   if (!thr || !fb)
      return false;

   thr->handoff.asked++;
   /* The wide product cannot wrap; subtracting one also rejects zero. */
   if ((uint64_t)fb->width * fb->height - 1 >= thr->frame.pixel_capacity)
   {
      thr->handoff.declined_size++;
      return false;
   }

   take = (fb->access_flags & RETRO_MEMORY_ACCESS_READ)
      ? VIDEO_THREAD_TAKE_CACHED : VIDEO_THREAD_TAKE_DRIVER;

   /* A slot that is neither queued nor being rendered stays free until
    * this thread publishes it: the video thread only ever moves a slot
    * from queued to rendered, so one read of the ring word suffices. */
   {
      int st           = video_thread_ring_load(thr);
      unsigned tail    = VIDEO_THREAD_RING_TAIL_OF(st);
      unsigned pending = VIDEO_THREAD_RING_PENDING_OF(st);
      if (!pending)
         slot = tail;
      else if (pending == 1 && !VIDEO_THREAD_RING_BUSY_OF(st))
         slot = tail ^ 1;
      else
         slot = VIDEO_THREAD_LEND_SPARE;
   }
   /* A buffer a frame in flight still reads is swapped for one that is
    * free, never waited on */
   if (!(slot == VIDEO_THREAD_LEND_SPARE
            ? video_thread_spare_take(thr, take)
            : video_thread_slot_writable(thr, slot, take)))
   {
      thr->handoff.declined_ring++;
      return false;
   }
   thr->frame.lent        = (int)slot;
   thr->frame.rep.mem     = -1;
   thr->handoff.lent++;

   mem              = (slot == VIDEO_THREAD_LEND_SPARE)
      ? thr->frame.spare_mem : thr->frame.slot[slot].mem;
   fb->data         = thr->frame.mem[mem].ptr;
   fb->pitch        = (size_t)fb->width * (thr->info.source_fp16 ? 8 :
      (thr->info.rgb32 ? sizeof(uint32_t) : sizeof(uint16_t)));
   fb->format       = thr->info.source_fp16
      ? RETRO_PIXEL_FORMAT_SCRGB_RGBA16F : (thr->info.source_hdr10
      ? RETRO_PIXEL_FORMAT_HDR10_2101010 : (thr->info.source_10bit
      ? RETRO_PIXEL_FORMAT_XRGB2101010 : (thr->info.rgb32
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565)));
   /* Driver frame memory may be write-combined: a core that reads its
    * frame back is told so */
   fb->memory_flags = thr->frame.mem[mem].cached
      ? RETRO_MEMORY_TYPE_CACHED : 0;
   return true;
}

static bool thread_get_mapped_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   thread_video_t *thr = (thread_video_t*)data;
   video_thread_private_t *priv = (video_thread_private_t*)thr;
   unsigned slot, bpp, st, i, pass;
   int cur, chosen = -1, empty = -1;
   size_t tight;
   enum retro_pixel_format format;
   if (!thr || !fb)
      return false;
   if (video_thread_is_self(thr))
   {
      const video_poke_interface_t *poke = thr->frame.mem_poke;
      return poke && poke->get_current_software_framebuffer
         && poke->get_current_software_framebuffer(thr->driver_data, fb);
   }
   if (!priv->mapping_mask)
      return thread_get_current_software_framebuffer(data, fb);
   video_thread_mapping_refresh(thr);
   thr->handoff.asked++;
   if ((uint64_t)fb->width * fb->height - 1 >= thr->frame.pixel_capacity)
   {
      thr->handoff.declined_size++;
      return false;
   }
   bpp = thr->info.source_fp16 ? 8 : (thr->info.rgb32 ? 4 : 2);
   format = thr->info.source_fp16 ? RETRO_PIXEL_FORMAT_SCRGB_RGBA16F
      : (thr->info.source_hdr10 ? RETRO_PIXEL_FORMAT_HDR10_2101010
      : (thr->info.source_10bit ? RETRO_PIXEL_FORMAT_XRGB2101010
      : (thr->info.rgb32 ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565)));
   tight = (size_t)fb->width * bpp;
   st = (unsigned)video_thread_ring_load(thr);
   slot = !VIDEO_THREAD_RING_PENDING_OF(st) ? VIDEO_THREAD_RING_TAIL_OF(st)
      : (VIDEO_THREAD_RING_PENDING_OF(st) == 1 && !VIDEO_THREAD_RING_BUSY_OF(st)
         ? VIDEO_THREAD_RING_TAIL_OF(st) ^ 1 : VIDEO_THREAD_LEND_SPARE);
   cur = slot == VIDEO_THREAD_LEND_SPARE ? thr->frame.spare_mem
      : thr->frame.slot[slot].mem;
   /* Prefer a compatible driver mapping, then cached host storage. A padded
    * GPU mapping is not offered to cores which may ignore fb->pitch. */
   for (pass = 0; pass < 2 && chosen < 0; pass++)
      for (i = 0; i <= VIDEO_THREAD_FRAME_MEM; i++)
      {
         int idx = i ? (int)i - 1 : cur;
         if (idx < 0 || (i && idx == cur))
            continue;
         if (!thr->frame.mem[idx].ptr)
         {
            if (empty < 0) empty = idx;
            continue;
         }
         if ((idx != cur && video_thread_mem_held(thr, idx))
               || thr->frame.mem[idx].size < thr->frame.buffer_size
               || !video_thread_mem_writable(thr, idx))
            continue;
         if (!pass)
         {
            const video_frame_memory_t *map = &priv->mapping[idx].map;
            if (!(priv->mapping_mask & (1u << idx))
                  || ((uintptr_t)map->data & 63)
                  || (map->format != RETRO_PIXEL_FORMAT_UNKNOWN && map->format != format)
                  || ((fb->access_flags & RETRO_MEMORY_ACCESS_READ)
                     && !thr->frame.mem[idx].cached)
                  || (map->pitch && (map->pitch != tight
                        || fb->width > map->width || fb->height > map->height)))
               continue;
         }
         else if (thr->frame.mem[idx].id)
            continue;
         chosen = idx;
         break;
      }
   if (chosen < 0 && empty >= 0)
      if ((thr->frame.mem[empty].ptr = video_thread_host_alloc(thr->frame.buffer_size)))
      {
         thr->frame.mem[empty].size = thr->frame.buffer_size;
         thr->frame.mem[empty].cached = true;
         chosen = empty;
      }
   if (chosen < 0)
   {
      thr->handoff.declined_ring++;
      return false;
   }
   if (slot == VIDEO_THREAD_LEND_SPARE)
   {
      thr->frame.spare_mem = chosen;
      thr->frame.spare = thr->frame.mem[chosen].ptr;
   }
   else
   {
      thr->frame.slot[slot].mem = chosen;
      thr->frame.slot[slot].buffer = thr->frame.mem[chosen].ptr;
   }
   if ((priv->mapping_mask & (1u << chosen))
         && priv->mapping[chosen].map.cache_exposed)
      retro_atomic_store_release_int(priv->mapping[chosen].map.cache_exposed, 1);
   thr->frame.lent = (int)slot;
   thr->frame.rep.mem = -1;
   thr->handoff.lent++;
   fb->data = thr->frame.mem[chosen].ptr;
   fb->pitch = tight;
   fb->format = format;
   fb->memory_flags = thr->frame.mem[chosen].cached ? RETRO_MEMORY_TYPE_CACHED : 0;
   return true;
}

static bool video_thread_frame_mapped(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (thr && !video_thread_is_self(thr))
      video_thread_mapping_refresh(thr);
   return video_thread_frame(data, frame, dims, count, pitch, msg, info);
}

/* Proc addresses are properties of the driver's API, not of a thread. */
static retro_proc_address_t thread_get_proc_address(void *data, const char *sym)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (thr && thr->poke && thr->poke->get_proc_address)
      return thr->poke->get_proc_address(thr->driver_data, sym);
   return NULL;
}

static void thread_set_texture_enable(void *data, bool state, bool full_screen)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      retro_atomic_store_release_int(&thr->texture.enable,
              (state       ? VIDEO_THREAD_TEXTURE_ENABLE      : 0)
            | (full_screen ? VIDEO_THREAD_TEXTURE_FULL_SCREEN : 0));
   }
}

static void thread_set_osd_msg(void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   thread_video_t *thr = (thread_video_t*)data;

   /* TODO : find a way to determine if the calling
    * thread is the driver thread or not. */
   if (thr && thr->driver_data && thr->poke && thr->poke->set_osd_msg)
      thr->poke->set_osd_msg(thr->driver_data, msg, msg_len, params, font);
}

static void thread_show_mouse(void *data, bool state)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type   = CMD_POKE_SHOW_MOUSE;
      pkt->data.b = state;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static void thread_grab_mouse_toggle(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      thread_packet_t fallback;
      int head, tail;
      thread_packet_t *pkt = video_thread_defer_begin(thr, &head, &tail);
      bool queued = pkt != NULL;

      if (!queued)
         pkt = &fallback;
      pkt->type = CMD_POKE_GRAB_MOUSE_TOGGLE;

      /* Nothing comes back from this, so it does not wait for the
       * video thread: queued, and run before the next frame. */
      if (queued)
         video_thread_defer_commit(thr, head, tail);
      else
         video_thread_send_and_wait_user_to_thread(thr, pkt);
   }
}

static uintptr_t thread_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   thread_video_t *thr = (thread_video_t*)video_data;

   if (thr && thr->driver_data && thr->poke && thr->poke->load_texture)
      return thr->poke->load_texture(thr->driver_data,
         data, threaded, filter_type);

   return 0;
}

static void thread_unload_texture(void *data,
      bool threaded, uintptr_t id)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data && thr->poke && thr->poke->unload_texture)
   {
      video_thread_tex_retire_t *node;

      /* Releasing a GPU texture while the video thread is mid-frame can
       * free something the in-flight frame still references -- the AI
       * service overlay is drawn straight from
       * dispgfx_widget_t::ai_service_overlay_texture after a plain
       * ai_service_overlay_state test, with no handshake. So the
       * texture waits for the frames that could name it: the next frame
       * handed over carries it, and the video thread frees it once it
       * has drawn that frame, by which time every earlier frame is
       * drawn too. Neither thread waits.
       *
       * On this thread only, and only while the worker runs: from the
       * worker, or with no wrapper running, the driver's own call is
       * already on the right thread. */
      if (     !threaded
            || !thr->thread
            || sthread_get_thread_id(thr->thread)
               == sthread_get_current_thread_id()
            || !(node = video_thread_retire_alloc(thr)))
      {
         if (thr->lend_used)
            video_thread_lend_forget(thr, id);
         thr->poke->unload_texture(thr->driver_data, threaded, id);
         return;
      }

      node->id = id;
      node->job = NULL;
#ifdef HAVE_VIDEO_FILTER
      node->filter     = NULL;
      node->filter_buf = NULL;
#endif
      mpsc_stack_push(&thr->tex_retire, &node->node);
   }
}

static void thread_apply_state_changes(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr)
   {
      retro_atomic_store_release_int(&thr->apply_state_changes, 1);
   }
}

/* Fields other than the parameters' values change only while the main
 * thread waits for set_shader, or in what it posted: a load's last step,
 * or no shader. Until such a one is through there is none to read, as it
 * frees the one there was. The values are atomic
 * (video_shader_param_get()/_set()), so the frontend reads the
 * driver's own. */
static struct video_shader *thread_get_current_shader(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && !video_thread_is_self(thr))
   {
      if (retro_atomic_load_acquire_int(&thr->shader_offs))
         return NULL;
      if (thr->shader_ending)
      {
         if (retro_atomic_load_acquire_int(&thr->shader_ending->busy))
            return NULL;
         thr->shader_ending = NULL;
      }
   }

   if (thr && thr->driver_data && thr->poke && thr->poke->get_current_shader)
      return thr->poke->get_current_shader(thr->driver_data);

   return NULL;
}

static uint32_t thread_get_flags(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data && thr->poke && thr->poke->get_flags)
      return thr->poke->get_flags(thr->driver_data);

   return 0;
}

static bool thread_supports_texture_format(void *video_data,
      enum texture_gpu_format fmt)
{
   thread_video_t *thr = (thread_video_t*)video_data;
   if (     thr
         && thr->driver_data
         && thr->poke
         && thr->poke->supports_texture_format)
      return thr->poke->supports_texture_format(thr->driver_data, fmt);
   return false;
}

/* The handles stand for the driver's life, which the main thread
 * starts and ends: read from here. */
bool video_thread_movie_supported(void)
{
   thread_video_t *thr = video_thread_thr_capture;
   return thr && retro_atomic_load_acquire_int(&thr->movie_capable)
      && video_thread_movie_ready(&thr->movie_state);
}

static enum video_texture_update thread_import_movie_frame(void *data,
      const video_frame_import_t *frame)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (!thr)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!frame && !video_thread_is_self(thr))
      return video_thread_movie_stage(&thr->movie_state, &thr->movie_next, NULL);
   if (!retro_atomic_load_acquire_int(&thr->movie_capable))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (video_thread_is_self(thr))
      return thr->driver_data && thr->poke && thr->poke->import_movie_frame
         ? thr->poke->import_movie_frame(thr->driver_data, frame)
         : VIDEO_TEXTURE_UPDATE_REFUSED;
   return video_thread_movie_stage(&thr->movie_state, &thr->movie_next, frame);
}

static bool thread_get_device(void *video_data, video_device_info_t *info)
{
   thread_video_t *thr = (thread_video_t*)video_data;
   if (thr && thr->driver_data && thr->poke && thr->poke->get_device)
      return thr->poke->get_device(thr->driver_data, info);
   return false;
}

/* Forward the compressed upload with 'threaded' passed through, exactly as
 * thread_load_texture does. The underlying driver decides whether to marshal
 * the GPU work onto the video thread; the descriptor stays alive because
 * video_thread_texture_handle is synchronous. */
static enum video_texture_update thread_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   thread_video_t *thr = (thread_video_t*)video_data;

   if (thr && thr->driver_data && thr->poke && thr->poke->update_texture)
      return thr->poke->update_texture(thr->driver_data, id, ti, threaded);
   return VIDEO_TEXTURE_UPDATE_REFUSED;
}

static uintptr_t thread_load_texture_compressed(void *video_data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
   thread_video_t *thr = (thread_video_t*)video_data;
   if (     thr
         && thr->driver_data
         && thr->poke
         && thr->poke->load_texture_compressed)
      return thr->poke->load_texture_compressed(thr->driver_data,
         tc, threaded, filter_type);
   return 0;
}

static float thread_get_refresh_rate(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (!thr)
      return 0.0f;
   return video_thread_bits_float(
         retro_atomic_load_acquire_int(&thr->refresh_rate_bits));
}

/* Asks the video thread to show the retained frame again as soon as it
 * is idle. Returns whether there is a retained frame to show; the
 * present itself happens on the video thread. */
static unsigned thread_present_last(void *data)
{
   unsigned ret = 0;
   thread_video_t *thr = (thread_video_t*)data;
   if (!thr)
      return 0;
   /* The group the video thread published with its last present, 0
    * while repeats are not armed */
   ret = (unsigned)retro_atomic_load_acquire_int(&thr->repeat_group);
   if (ret)
   {
      retro_atomic_store_release_int(&thr->repeat_request, 1);
      retro_eventcount_notify(&thr->work);
   }
   return ret;
}

/* Driver Pacing's three, straight to the driver on this thread: the
 * contract (gfx/video_driver.h) has the driver keep them safe beside
 * its own frame on the video thread, and the frame's identity and
 * interval ride in the slot's video_frame_info_t. */
static unsigned thread_driver_pacing_set(void *data, unsigned mode)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (thr && thr->driver_data && thr->poke && thr->poke->driver_pacing_set)
      return thr->poke->driver_pacing_set(thr->driver_data, mode);
   return VIDEO_DRIVER_PACING_REASON_DRIVER;
}

static bool thread_driver_pacing_wait(void *data, uint64_t frame_id,
      uint64_t next_id, unsigned max_wait_us)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (thr && thr->driver_data && thr->poke && thr->poke->driver_pacing_wait)
      return thr->poke->driver_pacing_wait(thr->driver_data, frame_id,
            next_id, max_wait_us);
   return false;
}

static void thread_driver_pacing_mark(void *data, uint64_t frame_id,
      unsigned marker)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (thr && thr->driver_data && thr->poke && thr->poke->driver_pacing_mark)
      thr->poke->driver_pacing_mark(thr->driver_data, frame_id, marker);
}

/* Fixed by the driver at init, so read here directly */
static unsigned thread_get_swap_interval_cap(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (     thr && thr->driver_data
         && thr->poke && thr->poke->get_swap_interval_cap)
      return thr->poke->get_swap_interval_cap(thr->driver_data);
   return 0;
}

typedef struct
{
   thread_video_t   *thr;
   video_readback_t *rb;
   bool              hdr;
} thread_readback_t;

static uintptr_t thread_readback_begin(void *data)
{
   thread_readback_t *cmd = (thread_readback_t*)data;
   thread_video_t *thr    = cmd->thr;
   return thr->driver_data
      && thr->poke->read_viewport_begin(thr->driver_data, cmd->rb,
            cmd->hdr);
}

/* A read that only the thread that began it may poll and release: the
 * video thread does, for the main thread that asks. */
typedef struct
{
   video_readback_t rb;
   retro_atomic_int_t ready;
   retro_atomic_int_t posted;
} thread_readback_poll_t;

static uintptr_t thread_readback_step(void *data)
{
   thread_readback_poll_t *read = (thread_readback_poll_t*)data;
   if (     !retro_atomic_load_relaxed_int(&read->ready)
         && read->rb.poll(read->rb.handle, false))
      retro_atomic_store_release_int(&read->ready, 1);
   retro_atomic_store_release_int(&read->posted, 0);
   return 0;
}

static uintptr_t thread_readback_step_block(void *data)
{
   thread_readback_poll_t *read = (thread_readback_poll_t*)data;
   if (     !retro_atomic_load_relaxed_int(&read->ready)
         && read->rb.poll(read->rb.handle, true))
      retro_atomic_store_release_int(&read->ready, 1);
   return 0;
}

static uintptr_t thread_readback_end(void *data)
{
   thread_readback_poll_t *read = (thread_readback_poll_t*)data;
   read->rb.release(read->rb.handle);
   free(read);
   return 0;
}

static bool thread_readback_poll(void *handle, bool block)
{
   thread_readback_poll_t *read = (thread_readback_poll_t*)handle;
   if (retro_atomic_load_acquire_int(&read->ready))
      return true;
   if (block)
      video_thread_run_blocking(thread_readback_step_block, read);
   else if (!retro_atomic_load_acquire_int(&read->posted))
   {
      retro_atomic_store_release_int(&read->posted, 1);
      if (!video_thread_run_queued(thread_readback_step, read))
         retro_atomic_store_release_int(&read->posted, 0);
   }
   return retro_atomic_load_acquire_int(&read->ready) != 0;
}

static const void *thread_readback_wait(void *handle, ptrdiff_t *pitch)
{
   thread_readback_poll_t *read = (thread_readback_poll_t*)handle;
   return read->rb.wait(read->rb.handle, pitch);
}

static bool thread_readback_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   thread_readback_poll_t *read = (thread_readback_poll_t*)handle;
   return read->rb.wait_hdr(read->rb.handle, rgb, meta);
}

static void thread_readback_release(void *handle)
{
   /* After a step that is posted yet, either way */
   if (!video_thread_run_queued(thread_readback_end, handle))
      video_thread_run_blocking(thread_readback_end, handle);
}

/* Waits for the video thread to draw the frame, not for the GPU */
static bool thread_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   thread_readback_t cmd;
   thread_readback_poll_t *read;
   thread_video_t *thr = (thread_video_t*)data;
   if (!thr || !thr->poke || !thr->poke->read_viewport_begin)
      return false;
   if (!(read = (thread_readback_poll_t*)malloc(sizeof(*read))))
      return false;
   cmd.thr = thr;
   cmd.rb  = rb;
   cmd.hdr = hdr;
   if (!video_thread_run_blocking(thread_readback_begin, &cmd))
   {
      free(read);
      return false;
   }
   if (!rb->poll)
      free(read);
   else
   {
      read->rb     = *rb;
      retro_atomic_int_init(&read->ready, 0);
      retro_atomic_int_init(&read->posted, 0);
      rb->handle   = read;
      rb->poll     = thread_readback_poll;
      rb->release  = thread_readback_release;
      if (rb->wait)
         rb->wait     = thread_readback_wait;
      if (rb->wait_hdr)
         rb->wait_hdr = thread_readback_wait_hdr;
   }
   return true;
}

/* The still batch has already dispatched to the video thread. */
static bool thread_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8)
{
   thread_video_t *thr = (thread_video_t*)data;
   return thr && thr->driver_data && thr->poke && thr->poke->load_menu_masks
      && thr->poke->load_menu_masks(thr->driver_data, images, count, filter, ids, r8);
}

static const video_poke_interface_t thread_poke = {
   thread_get_flags,
   thread_load_texture,
   thread_unload_texture,
   thread_set_video_mode,
   thread_get_refresh_rate,
   thread_set_filtering,
   thread_get_video_output_size,
   thread_get_video_output_prev,
   thread_get_video_output_next,
   video_thread_hw_get_current_framebuffer,
   thread_get_proc_address,
   thread_set_aspect_ratio,
   thread_apply_state_changes,
   thread_set_texture_frame,
   thread_set_texture_enable,
   thread_set_osd_msg,
   thread_show_mouse,
   thread_grab_mouse_toggle,
   thread_get_current_shader,
   thread_get_current_software_framebuffer,
   video_thread_get_hw_render_interface,
   thread_set_hdr_menu_nits,
   thread_set_hdr_paper_white_nits,
   thread_set_hdr_expand_gamut,
   thread_set_hdr_scanlines,
   thread_set_hdr_subpixel_layout,
   thread_supports_texture_format,
   thread_load_texture_compressed,
   thread_present_last,
   NULL, /* get_last_present_time: consumed on the video thread */
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   thread_update_texture,
   thread_get_swap_interval_cap,
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait: read on the video thread */
   thread_set_view_count,
   thread_hw_context_destroying,
   thread_get_headset_refresh,
   thread_set_frame_format,
   NULL, /* frame_mem_alloc: the video thread's */
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
   thread_get_device,
   NULL, /* import_texture: a node (VIDEO_THREAD_ASYNC_IMPORT) */
   NULL, /* get_last_present_sync: read on the video thread */
   NULL, /* record_read: read on the video thread */
   thread_import_movie_frame,
   NULL, /* get_menu_framebuffer */
   NULL, /* menu_mem_alloc */
   0,    /* menu_mem_pitch_align */
   false, /* texture_lend_per_write */
   thread_driver_pacing_set,
   thread_driver_pacing_wait,
   thread_driver_pacing_mark,
   NULL, /* prepare_import_texture */
   NULL, /* frame_mem_map */
   NULL, /* present_immediate: the driver's, read on the video thread */
   thread_hw_context_destroyed,
   NULL, /* get_last_present_frame: read on the video thread */
   thread_read_viewport_begin,
   thread_load_menu_masks,
   NULL, /* record_acquire: read on the video thread */
   thread_grow_view_count
};

/* Video thread, for video_thread_get_poke_interface(): installs the
 * wrapped driver's poke table on the thread that reads it every pass. */
typedef struct
{
   thread_video_t *thr;
   const video_poke_interface_t *poke;
} video_thread_set_poke_t;

static uintptr_t video_thread_set_poke(void *data)
{
   video_thread_set_poke_t *set = (video_thread_set_poke_t*)data;
   set->thr->poke               = set->poke;
   video_thread_hw_prepare_context(set->thr);
   retro_atomic_store_release_int(&set->thr->movie_capable,
         set->poke && set->poke->import_movie_frame ? 1 : 0);
   return 0;
}

static void video_thread_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data &&
         thr->driver && thr->driver->poke_interface)
   {
      /* The main thread asks for this while the video thread is
       * already running and reading thr->poke on every pass, so the
       * pointer is installed on that thread, through a blocking
       * command: the frame path then reads a field only it writes,
       * and this thread's own reads follow the reply. */
      video_thread_set_poke_t set;
      set.thr  = thr;
      set.poke = NULL;
      thr->driver->poke_interface(thr->driver_data, &set.poke);
      video_thread_run_blocking(video_thread_set_poke, &set);
      if (thr->frame.mem_poke && thr->frame.mem_poke->frame_mem_map)
      {
         video_thread_private_t *priv = (video_thread_private_t*)thr;
         if (!priv->mapping_poke_ready)
         {
            priv->mapping_poke = thread_poke;
            priv->mapping_poke.get_current_software_framebuffer = thread_get_mapped_framebuffer;
            priv->mapping_poke_ready = true;
         }
         *iface = &priv->mapping_poke;
      }
      else
         *iface = &thread_poke;
   }
   else
      *iface = NULL;
}

#ifdef HAVE_GFX_WIDGETS
static bool video_thread_wrapper_gfx_widgets_enabled(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (thr && thr->driver_data &&
         thr->driver && thr->driver->gfx_widgets_enabled)
      return thr->driver->gfx_widgets_enabled(thr->driver_data);

   return false;
}
#endif

#ifdef HAVE_OPENXR
typedef struct
{
   thread_video_t *thr;
   const video_vr_content_info_t *info;
} video_thread_vr_call_t;

static uintptr_t video_thread_set_vr_content_info_cb(void *data)
{
   video_thread_vr_call_t *call = (video_thread_vr_call_t*)data;
   return call->thr->driver->set_vr_content_info(call->thr->driver_data,
         call->info);
}

/* On the video thread: the stereo state it sets is the frame's. */
static bool video_thread_set_vr_content_info(void *data,
      const video_vr_content_info_t *info)
{
   video_thread_vr_call_t call;
   thread_video_t *thr = (thread_video_t*)data;

   if (     !thr || !thr->driver_data || !thr->driver
         || !thr->driver->set_vr_content_info)
      return false;
   call.thr   = thr;
   call.info  = info;
   return video_thread_run_blocking(video_thread_set_vr_content_info_cb,
         &call) != 0;
}

#endif

static const video_driver_t video_thread = {
   video_thread_init_never_call, /* Should never be called directly. */
   video_thread_frame,
   video_thread_set_nonblock_state,
   video_thread_alive,
   video_thread_focus,
   video_thread_suppress_screensaver,
   video_thread_has_windowed,
   video_thread_set_shader,
   video_thread_free,
   "Thread wrapper",
   video_thread_set_viewport,
   video_thread_set_rotation,
   video_thread_viewport_info,
   video_thread_read_viewport,
#ifdef HAVE_OVERLAY
   video_thread_get_overlay_interface,
#endif
   video_thread_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   video_thread_shader_load_begin,
   video_thread_shader_load_step,
#ifdef HAVE_GFX_WIDGETS
   video_thread_wrapper_gfx_widgets_enabled,
#endif
   /* Without this the runloop's invalidate stopped at the wrapper: the
    * driver kept the core's image across a reset, and the ring kept
    * handing it back across a close. */
   video_thread_invalidate_hw_render_cache,
   video_thread_read_viewport_hdr,
   NULL, /* font_backend: CMD_INIT/CMD_FREE read the driver's */
#ifdef HAVE_OPENXR
   video_thread_set_vr_content_info,
#endif
};

static void video_thread_set_callbacks(thread_video_t *thr,
      const video_driver_t *drv)
{
   thr->video_thread = video_thread;
   thr->driver       = drv;

   if (drv)
   {
      /* Disable optional features if not present. */
      if (!drv->read_viewport)
         thr->video_thread.read_viewport     = NULL;
      if (!drv->read_viewport_hdr)
         thr->video_thread.read_viewport_hdr = NULL;
      if (!drv->set_viewport)
         thr->video_thread.set_viewport      = NULL;
      if (!drv->set_rotation)
         thr->video_thread.set_rotation      = NULL;
      if (!drv->set_shader)
         thr->video_thread.set_shader        = NULL;
#ifdef HAVE_OVERLAY
      if (!drv->overlay_interface)
         thr->video_thread.overlay_interface = NULL;
#endif
      if (!drv->poke_interface)
         thr->video_thread.poke_interface    = NULL;
   }
}

/**
 * video_init_thread:
 * @out_driver                : Output video driver
 * @out_data                  : Output video data
 * @input                     : Input input driver
 * @input_data                : Input input data
 * @driver                    : Input Video driver
 * @info                      : Video info handle.
 *
 * Creates, initializes and starts a video driver in a new thread.
 * Access to video driver will be mediated through this driver.
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
bool video_init_thread(const video_driver_t **out_driver, void **out_data,
      const video_driver_t *drv, const video_info_t info)
{
   thread_video_t *thr = (thread_video_t*)calloc(1, sizeof(video_thread_private_t));
   if (!thr)
      return false;

#ifdef HAVE_GFX_WIDGETS
   /* calloc leaves buffer zero with the producer. */
   thr->frame.slot[0].status_text_idx = 1;
   thr->frame.slot[1].status_text_idx = 2;
#endif
   video_thread_set_callbacks(thr, drv);

   thr->driver = drv;
   *out_driver = &thr->video_thread;
   *out_data   = thr;

   /* Mark the wrapper active before running the underlying driver's
    * init(): that init() runs on the worker thread and may query
    * video_driver_get_ident() (e.g. via the context driver's get_flags
    * for shader-backend detection).  current_video already points at the
    * thread wrapper here, so without the flag set get_ident() would
    * resolve to "Thread wrapper" instead of the wrapped driver ("glcore"),
    * causing shader-backend detection to fail. */
   video_state_get_ptr()->thread_wrapper_active = true;
   if (!video_thread_init(thr, info))
   {
      /* video_thread is a member of thr, not a static vtable, so leaving
       * it published hands the caller freed memory once thr goes.
       * Restore drv and NULL the data, as the non-threaded failure path
       * does.  Free via video_thread_free(): init can fail after the
       * worker thread and the frame buffer already exist. */
      video_thread_free(thr);
      *out_driver = drv;
      *out_data   = NULL;
      return false;
   }

   if (thr->frame.mem_poke && thr->frame.mem_poke->frame_mem_map)
      thr->video_thread.frame = video_thread_frame_mapped;

   return true;
}

bool video_thread_font_init(const void **font_driver, void **font_handle,
      void *data, const char *font_path, float video_font_size,
      const font_renderer_t *backend, custom_font_command_method_t func,
      bool is_threaded)
{
   thread_packet_t pkt;
   /* The capture is set while the wrapper is active and cleared at
    * free, so a NULL here covers both "no wrapper" and the reinit
    * window in which callers' threaded flags may already reflect a
    * configuration the wrapper no longer matches. */
   thread_video_t       *thr = video_thread_thr_capture;

   if (!thr)
      return false;

   /* Already on the video thread - a font the worker rebuilds while
    * it initialises the driver, or a command handler that reloads
    * one. A command from the thread that answers commands would wait
    * on itself; the backend runs here, where the context is. */
   if (video_thread_is_self(thr))
      return func(font_driver, font_handle, data, font_path,
            video_font_size, backend, is_threaded);

   pkt.type                       = CMD_FONT_INIT;
   pkt.data.font_init.method      = func;
   pkt.data.font_init.font_driver = font_driver;
   pkt.data.font_init.font_handle = font_handle;
   pkt.data.font_init.video_data  = data;
   pkt.data.font_init.font_path   = font_path;
   pkt.data.font_init.font_size   = video_font_size;
   pkt.data.font_init.is_threaded = is_threaded;
   pkt.data.font_init.backend         = backend;

   video_thread_send_and_wait_user_to_thread(thr, &pkt);

   return pkt.data.font_init.return_value;
}

bool video_thread_run_queued(custom_command_method_t func, void *data)
{
   int head, tail;
   thread_packet_t *pkt;
   thread_video_t *thr = video_thread_thr_capture;

   if (!thr)
      return false;
   if (!(pkt = video_thread_defer_begin(thr, &head, &tail)))
      return false;
   pkt->type                       = CMD_CUSTOM_COMMAND;
   pkt->data.custom_command.method = func;
   pkt->data.custom_command.data   = data;
   video_thread_defer_commit(thr, head, tail);
   return true;
}

/* Runs func(data) on the video thread as a blocking round trip -
 * the caller is parked until the reply, so borrowed pointers in
 * data stay valid for the whole call and func executes inside the
 * same safe window every wrapper command gets. Falls back to
 * calling func directly when the wrapper is not active, when the
 * worker has already handled CMD_FREE, or when this is already the
 * video thread. */
uintptr_t video_thread_run_blocking(custom_command_method_t func, void *data)
{
   thread_packet_t pkt;
   /* The capture is set while the wrapper is active and cleared at
    * free, so a NULL covers both "no wrapper" and the reinit window
    * in which callers' threaded flags may already reflect a
    * configuration the wrapper no longer matches.  Fall back to
    * calling func directly (same contract as the "already on video
    * thread" branch below). */
   thread_video_t       *thr = video_thread_thr_capture;

   if (!thr)
      return func(data);

   /* if we're already on the video thread, just call the function, otherwise
    * we may deadlock with ourself waiting for the packet to be processed. */
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return func(data);

   pkt.type                       = CMD_CUSTOM_COMMAND;
   pkt.data.custom_command.method = func;
   pkt.data.custom_command.data   = data;

   /* The worker runs func() for as long as it takes commands - also
    * while its window is closing, when the context it holds is still
    * current to it and cannot be made current here. Only once it has
    * handled CMD_FREE does func() run on this thread; tested with the
    * poster slot held, which CMD_FREE is sent under too. */
   video_thread_user_acquire(thr);
   if (!video_thread_send_packet_if_running(thr, &pkt))
   {
      video_thread_user_release(thr);
      return func(data);
   }

   video_thread_wait_reply(thr, &pkt);
   video_thread_user_release(thr);

   return pkt.data.custom_command.return_value;
}

uintptr_t video_thread_texture_handle(void *data, custom_command_method_t func)
{
   return video_thread_run_blocking(func, data);
}

/* Waits until the video thread has finished processing any
 * pending frame and is idle, waiting on its command condition
 * variable.  After this returns, it is safe to free GPU-backed
 * resources (textures, fonts) owned by the menu driver — no
 * frame can be in-flight referencing them.
 *
 * Must be called from the main thread.  No-op if the video
 * thread is not running or if called from the video thread
 * itself (would deadlock). */
bool video_thread_presentable(void)
{
   thread_video_t *thr;
   video_driver_state_t *video_st = video_state_get_ptr();

   /* video_st->data is the thread_video_t only while the wrapper is
    * installed. It is taken raw here: video_driver_get_ptr() unwraps
    * the wrapper and hands back the concrete driver's private data,
    * which is not a thread_video_t and has no lock at that offset. */
   if (!video_st->thread_wrapper_active)
      return true;
   if (!(thr = (thread_video_t*)video_st->data) || !thr->thread)
      return true;

   /* The video thread publishes this value at the end of each frame;
    * it reads its own context directly. */
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return video_context_driver_presentable_direct();

   if (retro_atomic_load_acquire_int(&thr->win_flags)
         & VIDEO_THREAD_WIN_PRESENTABLE)
      return true;

   /* Not presentable as of the last frame. The runloop waits a frame on
    * that and asks again; the video thread is asked to look again in
    * the meantime, so the next answer is the context's own and not the
    * last frame's - a window that came back is seen whether or not a
    * frame comes. Asked, never waited on, and only on this path: a
    * presentable window costs the load above and nothing else. */
   video_thread_win_ask(thr, VIDEO_THREAD_POLL_PRESENTABLE);
   return false;
}

/* Presenter statistics for the overlay: repeats made this session, and
 * whether their cadence is phase-locked to the display. From the
 * published snapshot; false/0 without the wrapper. Returns whether
 * repeats are armed. */
bool video_thread_presenter_stats(uint64_t *repeats, bool *display_phase)
{
   static const unsigned char stat_slots[1] =
   {
      VIDEO_THREAD_STAT_REPEATS_LO
   };
   uint64_t stat_vals[1];
   int      stat_flags;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;
   *repeats       = 0;
   *display_phase = false;
   if (!video_st->thread_wrapper_active)
      return false;
   if (!(thr = (thread_video_t*)video_st->data) || !thr->thread)
      return false;
   stat_flags = video_thread_read_stats(thr, stat_slots, stat_vals, 1);
   *repeats       = stat_vals[0];
   *display_phase = (stat_flags & VIDEO_THREAD_STAT_F_PHASE_DISPLAY) != 0;
   return (stat_flags & VIDEO_THREAD_STAT_F_PRESENT_REPEAT) != 0;
}

bool video_thread_input_age_stats(retro_time_t *avg, retro_time_t *worst)
{
   static const unsigned char stat_slots[2] =
   {
      VIDEO_THREAD_STAT_INPUT_AVG_LO,
      VIDEO_THREAD_STAT_INPUT_MAX_LO
   };
   uint64_t stat_vals[2];
   thread_video_t *thr;
   video_driver_state_t *video_st = video_state_get_ptr();
   *avg = *worst = 0;
   if (!video_st->thread_wrapper_active)
      return false;
   if (!(thr = (thread_video_t*)video_st->data) || !thr->thread)
      return false;
   video_thread_read_stats(thr, stat_slots, stat_vals, 2);
   *avg   = (retro_time_t)stat_vals[0];
   *worst = (retro_time_t)stat_vals[1];
   return *avg > 0;
}

bool video_thread_latency_stats(retro_time_t *avg, retro_time_t *worst,
      bool *from_display)
{
   static const unsigned char stat_slots[2] =
   {
      VIDEO_THREAD_STAT_LAT_AVG_LO,
      VIDEO_THREAD_STAT_LAT_MAX_LO
   };
   uint64_t stat_vals[2];
   int      stat_flags;
   thread_video_t *thr;
   video_driver_state_t *video_st = video_state_get_ptr();
   *avg = *worst = 0;
   *from_display = false;
   if (!video_st->thread_wrapper_active)
      return false;
   if (!(thr = (thread_video_t*)video_st->data) || !thr->thread)
      return false;
   stat_flags = video_thread_read_stats(thr, stat_slots, stat_vals, 2);
   *avg          = (retro_time_t)stat_vals[0];
   *worst        = (retro_time_t)stat_vals[1];
   *from_display = (stat_flags & VIDEO_THREAD_STAT_F_LAT_DISPLAY) != 0;
   return *avg > 0;
}

bool video_thread_present_sync_stats(retro_time_t *fence_wait,
      retro_time_t *lock_wait)
{
   static const unsigned char stat_slots[2] =
   {
      VIDEO_THREAD_STAT_FENCE_LO,
      VIDEO_THREAD_STAT_LOCK_LO
   };
   uint64_t stat_vals[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;
   *fence_wait = 0;
   *lock_wait  = 0;
   if (!video_st->thread_wrapper_active)
      return false;
   if (     !(thr = (thread_video_t*)video_st->data) || !thr->thread
         || !thr->poke || !thr->poke->get_last_present_sync)
      return false;
   video_thread_read_stats(thr, stat_slots, stat_vals, 2);
   *fence_wait = (retro_time_t)stat_vals[0];
   *lock_wait  = (retro_time_t)stat_vals[1];
   return true;
}

bool video_thread_present_wait_stats(retro_time_t *wait)
{
   static const unsigned char stat_slots[1] =
   {
      VIDEO_THREAD_STAT_WAIT_LO
   };
   uint64_t stat_vals[1];
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;
   *wait = 0;
   if (!video_st->thread_wrapper_active)
      return false;
   if (     !(thr = (thread_video_t*)video_st->data) || !thr->thread
         || !thr->poke || !thr->poke->get_last_present_wait)
      return false;
   video_thread_read_stats(thr, stat_slots, stat_vals, 1);
   *wait = (retro_time_t)stat_vals[0];
   return true;
}

bool video_thread_pacing_stats(bool *display_pacing,
      retro_time_t *core_time, retro_time_t *render_time)
{
   static const unsigned char stat_slots[2] =
   {
      VIDEO_THREAD_STAT_CORE_LO,
      VIDEO_THREAD_STAT_RENDER_LO
   };
   uint64_t stat_vals[2];
   int      stat_flags;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;
   *display_pacing = false;
   *core_time      = 0;
   *render_time    = 0;
   if (!video_st->thread_wrapper_active)
      return false;
   if (!(thr = (thread_video_t*)video_st->data) || !thr->thread)
      return false;
   stat_flags = video_thread_read_stats(thr, stat_slots, stat_vals, 2);
   *display_pacing = (stat_flags & VIDEO_THREAD_STAT_F_DISPLAY_PACING) != 0;
   *core_time      = (retro_time_t)stat_vals[0];
   *render_time    = (retro_time_t)stat_vals[1];
   return true;
}

bool video_thread_get_handoff_stats(video_thread_handoff_stats_t *out)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   if (!video_st->thread_wrapper_active)
      return false;
   if (!(thr = (thread_video_t*)video_st->data))
      return false;
   *out        = thr->handoff.last;
   out->pushed = thr->hit_count;
   return true;
}

uint64_t video_thread_swap_count(void)
{
   static const unsigned char stat_slots[1] =
   {
      VIDEO_THREAD_STAT_SWAPS_LO
   };
   uint64_t stat_vals[1];
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;
   if (!video_st->thread_wrapper_active)
      return video_st->swap_count;
   if (!(thr = (thread_video_t*)video_st->data) || !thr->thread)
      return video_st->swap_count;
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return video_st->swap_count;
   video_thread_read_stats(thr, stat_slots, stat_vals, 1);
   return stat_vals[0];
}

#ifdef HAVE_GFX_WIDGETS
void video_thread_status_text(const char *s, size_t len)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;

   if (!video_st->thread_wrapper_active)
      return;
   if (!(thr = (thread_video_t*)video_st->data))
      return;
   thr->status_text_len = (uint16_t)gfx_widgets_copy_status(
         thr->status_text[thr->status_text_idx], s, len);
}
#endif

static uintptr_t video_thread_invalidate_hw_cb(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;
   if (thr->driver && thr->driver->invalidate_hw_render_cache)
      thr->driver->invalidate_hw_render_cache(thr->driver_data);
   return 0;
}

void video_thread_invalidate_hw_render_cache(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;

   if (!thr || !thr->thread)
      return;
   /* From the video thread the frame in progress is the caller's own. */
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return;
   if (!video_thread_hw_holds_frame(thr))
      return;

   /* In this order: nothing queued or being drawn, then the driver
    * waits out what it submitted and lets go of the image on the
    * thread that owns its state, then the ring stops offering it. */
   video_thread_ring_drain(thr);
   video_thread_run_blocking(video_thread_invalidate_hw_cb, thr);
   video_thread_hw_forget(thr);
}

void video_thread_wait_idle(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t       *thr;

   /* Only safe to interpret video_st->data as a thread_video_t*
    * when the threaded video wrapper is actually active.  With
    * non-threaded video, video_st->data points to the raw
    * driver's private state. */
   if (!video_st->thread_wrapper_active)
      return;

   thr = (thread_video_t*)video_st->data;

   if (!thr || !thr->thread)
      return;

   /* Avoid self-deadlock if called from the video thread. */
   if (sthread_get_thread_id(thr->thread) == sthread_get_current_thread_id())
      return;

   video_thread_ring_drain(thr);
}
