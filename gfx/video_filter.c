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

#include <limits.h>
#include <stdlib.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <file/config_file_userdata.h>
#include <lists/dir_list.h>
#include <dynamic/dylib.h>
#include <features/features_cpu.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "../frontend/frontend_driver.h"
#include "../dynamic.h"
#include "../performance_counters.h"
#include "../verbosity.h"
#include "video_filter.h"
#include "video_filters/softfilter.h"

struct rarch_soft_plug
{
#ifdef HAVE_DYLIB
   dylib_t lib;
#endif
   const struct softfilter_implementation *impl;
};

struct rarch_softfilter
{
   config_file_t *conf;

   const struct softfilter_implementation *impl;
   void *impl_data;

   struct rarch_soft_plug *plugs;
   unsigned num_plugs;

   unsigned max_dims;
   enum retro_pixel_format pix_fmt, out_pix_fmt;

   struct softfilter_work_packet *packets;
   unsigned threads;
   bool reads_output;

#ifdef HAVE_THREADS
   /* Workers notify this once the last of them is done, so the join
    * below waits on one object rather than on each worker in turn and
    * a worker that finishes early is not held behind a slower one. */
   retro_eventcount_t join_ec;
   /* Packets handed out for this frame and not yet finished. Set to
    * the thread count before any worker is woken. */
   retro_atomic_int_t outstanding;
   struct filter_thread_data *thread_data;
#endif
};

#ifdef HAVE_THREADS

struct filter_thread_data
{
   retro_eventcount_t wake_ec;
   sthread_t *thread;
   const struct softfilter_work_packet *packet;
   void *userdata;
   struct rarch_softfilter *filt;
   /* A packet is waiting: published by the fan-out with a release
    * store, which carries the packet pointer above with it. */
   retro_atomic_int_t go;
   retro_atomic_int_t die;
};

static void filter_thread_loop(void *data)
{
   struct filter_thread_data *thr = (struct filter_thread_data*)data;
   struct rarch_softfilter *filt  = thr->filt;

   for (;;)
   {
      int key = retro_eventcount_prepare_wait(&thr->wake_ec);

      /* Tested inside the wait window, so a fan-out that publishes
       * between the test and the park still releases this worker. */
      if (     retro_atomic_load_acquire_int(&thr->go)
            || retro_atomic_load_acquire_int(&thr->die))
         retro_eventcount_cancel_wait(&thr->wake_ec);
      else
         retro_eventcount_commit_wait(&thr->wake_ec, key);

      if (retro_atomic_load_acquire_int(&thr->die))
         break;

      /* commit_wait may return early and spuriously */
      if (!retro_atomic_load_acquire_int(&thr->go))
         continue;

      if (thr->packet && thr->packet->work)
         thr->packet->work(thr->userdata, thr->packet->thread_data);

      retro_atomic_store_release_int(&thr->go, 0);

      /* Only the worker that takes the count to zero wakes the join,
       * so a frame costs one notify rather than one per thread. */
      if (retro_atomic_fetch_sub_int(&filt->outstanding, 1) == 1)
         retro_eventcount_notify(&filt->join_ec);
   }
}
#endif

static const struct softfilter_implementation *
softfilter_find_implementation(rarch_softfilter_t *filt, const char *ident)
{
   unsigned i;

   for (i = 0; i < filt->num_plugs; i++)
   {
      if (string_is_equal(filt->plugs[i].impl->short_ident, ident))
         return filt->plugs[i].impl;
   }

   return NULL;
}

static const struct softfilter_config softfilter_config = {
   config_userdata_get_float,
   config_userdata_get_int,
   config_userdata_get_hex,
   config_userdata_get_float_array,
   config_userdata_get_int_array,
   config_userdata_get_string,
   config_userdata_free,
};

/* RARCH_SOFTFILTER_THREADS_AUTO: how many workers a filter gets when
 * the user has not said.
 *
 * The old answer, one per logical CPU, is wrong twice over: the pool
 * competes with the emulation, video, audio and task threads for the
 * cores those need, and the light filters get slower as workers are
 * added (EPX at 256x224 was ~26% slower on eight workers than one).
 * A filter is on the frame's critical path - every worker has to
 * finish before the frame can present - so fewer, unhindered workers
 * beat many contended ones.
 *
 * Budget: physical cores the process may use, minus the reserved
 * frame-critical threads, minus one for the GPU driver and the OS
 * once there is room to spare, capped at RARCH_SOFTFILTER_AUTO_MAX
 * and never below one. Then a per-filter ceiling by workload: the
 * light filters run best alone, the medium ones stop gaining at four,
 * only the heavy ones (NTSC, NTSC/CRT, 2xBR) use the whole budget. A
 * plugin this table does not know counts as heavy. */
static unsigned softfilter_auto_reserved = 1;

void rarch_softfilter_set_auto_reserved(unsigned reserved_cores)
{
   softfilter_auto_reserved = reserved_cores;
}

static unsigned softfilter_workload_cap(const char *short_ident)
{
   /* Measured on the repository benchmark: 4 vs 8 workers. */
   static const char *light[]  = { "epx", "lq2x", "crop_borders", "darken", NULL };
   static const char *medium[] = { "2xsai", "super2xsai", "supereagle", "phosphor2x", NULL };
   unsigned i;
   if (short_ident)
   {
      for (i = 0; light[i]; i++)
         if (string_is_equal(short_ident, light[i]))
            return 1;
      for (i = 0; medium[i]; i++)
         if (string_is_equal(short_ident, medium[i]))
            return 4;
   }
   return RARCH_SOFTFILTER_AUTO_MAX;
}

unsigned rarch_softfilter_auto_budget(unsigned cores, unsigned reserved,
      const char *short_ident)
{
   unsigned cap = softfilter_workload_cap(short_ident);
   unsigned budget;
   if (cores <= reserved)
      return 1;
   budget = cores - reserved;
   /* Headroom for the GPU driver and the OS, once there is any. */
   if (budget > 2)
      budget--;
   if (budget > RARCH_SOFTFILTER_AUTO_MAX)
      budget = RARCH_SOFTFILTER_AUTO_MAX;
   if (budget > cap)
      budget = cap;
   return budget < 1 ? 1 : budget;
}

unsigned rarch_softfilter_auto_threads(const char *short_ident)
{
   unsigned cores = 0;
#ifdef HAVE_THREADS
   unsigned fast  = 0, slow = 0;
   if (sthread_get_core_topology(&fast, &slow))
      cores = fast + slow;
#endif
   if (!cores)
      cores = cpu_features_get_core_amount_physical();
   return rarch_softfilter_auto_budget(cores, softfilter_auto_reserved,
         short_ident);
}

static bool create_softfilter_graph(rarch_softfilter_t *filt,
      enum retro_pixel_format in_pixel_format,
      unsigned max_dims,
      softfilter_simd_mask_t cpu_features,
      unsigned threads)
{
   unsigned input_fmts, input_fmt, output_fmts;
   struct config_file_userdata userdata;
   char key[64], name[64];
   name[0] = '\0';
   strlcpy_lit(key, "filter", sizeof(key));

   if (!config_get_array(filt->conf, key, name, sizeof(name)))
   {
      RARCH_ERR("[SoftFilter] Could not find \"filter\" array in config.\n");
      return false;
   }

   if (filt->num_plugs == 0)
   {
      RARCH_ERR("[SoftFilter] No filter plugs found. Exiting...\n");
      return false;
   }

   if (!(filt->impl = softfilter_find_implementation(filt, name)))
   {
      RARCH_ERR("[SoftFilter] Could not find implementation.\n");
      return false;
   }

   userdata.conf      = filt->conf;
   /* Index-specific configs take priority over ident-specific. */
   userdata.prefix[0] = key;
   userdata.prefix[1] = filt->impl->short_ident;

   /* Simple assumptions. */
   filt->pix_fmt      = in_pixel_format;
   input_fmts         = filt->impl->query_input_formats();

   switch (in_pixel_format)
   {
      case RETRO_PIXEL_FORMAT_XRGB8888:
         input_fmt = SOFTFILTER_FMT_XRGB8888;
         break;
      case RETRO_PIXEL_FORMAT_RGB565:
         input_fmt = SOFTFILTER_FMT_RGB565;
         break;
      default:
         return false;
   }

   if (!(input_fmt & input_fmts))
   {
      RARCH_ERR("[SoftFilter] Unsupported input format.\n");
      return false;
   }

   output_fmts = filt->impl->query_output_formats(input_fmt);
   /* If we have a match of input/output formats, use that. */
   if (output_fmts & input_fmt)
      filt->out_pix_fmt = in_pixel_format;
   else if (output_fmts & SOFTFILTER_FMT_XRGB8888)
      filt->out_pix_fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   else if (output_fmts & SOFTFILTER_FMT_RGB565)
      filt->out_pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
   else
   {
      RARCH_ERR("[SoftFilter] Did not find suitable output format.\n");
      return false;
   }

   filt->reads_output = !(output_fmts & SOFTFILTER_OUT_WRITE_ONLY);
   filt->max_dims     = max_dims;

   filt->impl_data = filt->impl->create(
         &softfilter_config, input_fmt, input_fmt,
         VIDEO_SCALE_W(max_dims), VIDEO_SCALE_H(max_dims),
         threads != RARCH_SOFTFILTER_THREADS_AUTO ? threads :
         rarch_softfilter_auto_threads(filt->impl->short_ident),
         cpu_features, &userdata);
   if (!filt->impl_data)
   {
      RARCH_ERR("[SoftFilter] Failed to create softfilter state.\n");
      return false;
   }

   threads = filt->impl->query_num_threads(filt->impl_data);
   if (!threads)
   {
      RARCH_ERR("[SoftFilter] Invalid number of threads.\n");
      return false;
   }

   filt->threads = threads;
   RARCH_LOG("[SoftFilter] Using %u threads for softfilter.\n", threads);

   filt->packets = (struct softfilter_work_packet*)
      calloc(threads, sizeof(*filt->packets));
   if (!filt->packets)
   {
      RARCH_ERR("[SoftFilter] Failed to allocate softfilter packets.\n");
      return false;
   }

#ifdef HAVE_THREADS
   if (filt->threads > 1)
   {
      unsigned i;
      if (!(filt->thread_data = (struct filter_thread_data*)
         calloc(threads, sizeof(*filt->thread_data))))
         return false;

      retro_atomic_store_release_int(&filt->outstanding, 0);

      if (!retro_eventcount_init(&filt->join_ec))
         return false;

      for (i = 0; i < threads; i++)
      {
         filt->thread_data[i].userdata = filt->impl_data;
         filt->thread_data[i].filt     = filt;
         retro_atomic_store_release_int(&filt->thread_data[i].go,  0);
         retro_atomic_store_release_int(&filt->thread_data[i].die, 0);

         if (!retro_eventcount_init(&filt->thread_data[i].wake_ec))
            return false;
         filt->thread_data[i].thread   = sthread_create(
               filter_thread_loop, &filt->thread_data[i]);
         if (!filt->thread_data[i].thread)
            return false;
      }
   }
#endif

   return true;
}

#if defined(HAVE_FILTERS_BUILTIN)
extern const struct softfilter_implementation *blargg_ntsc_snes_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *lq2x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *phosphor2x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *twoxbr_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *epx_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *twoxsai_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *supereagle_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *supertwoxsai_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *twoxbr_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *darken_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *scale2x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *normal2x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *normal2x_width_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *normal2x_height_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *normal4x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *scanline2x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *grid2x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *grid3x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *gameboy3x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *gameboy4x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *dot_matrix_3x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *dot_matrix_4x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *upscale_1_5x_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *upscale_1_66x_fast_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *upscale_256x_320x240_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *picoscale_256x_320x240_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *upscale_240x160_320x240_get_implementation(softfilter_simd_mask_t simd);
extern const struct softfilter_implementation *upscale_mix_240x160_320x240_get_implementation(softfilter_simd_mask_t simd);

static const softfilter_get_implementation_t soft_plugs_builtin[] = {
   blargg_ntsc_snes_get_implementation,
   lq2x_get_implementation,
   phosphor2x_get_implementation,
   twoxbr_get_implementation,
   darken_get_implementation,
   twoxsai_get_implementation,
   supertwoxsai_get_implementation,
   supereagle_get_implementation,
   epx_get_implementation,
   scale2x_get_implementation,
   normal2x_get_implementation,
   normal2x_width_get_implementation,
   normal2x_height_get_implementation,
   normal4x_get_implementation,
   scanline2x_get_implementation,
   grid2x_get_implementation,
   grid3x_get_implementation,
   gameboy3x_get_implementation,
   gameboy4x_get_implementation,
   dot_matrix_3x_get_implementation,
   dot_matrix_4x_get_implementation,
   upscale_1_5x_get_implementation,
   upscale_1_66x_fast_get_implementation,
   upscale_256x_320x240_get_implementation,
   picoscale_256x_320x240_get_implementation,
   upscale_240x160_320x240_get_implementation,
   upscale_mix_240x160_320x240_get_implementation,
};

static bool append_softfilter_plugs(rarch_softfilter_t *filt,
      const char *filter_config)
{
   unsigned i;
   softfilter_simd_mask_t mask = (softfilter_simd_mask_t)cpu_features_get();

   (void)filter_config;
   if (!(filt->plugs = (struct rarch_soft_plug*)
      calloc(ARRAY_SIZE(soft_plugs_builtin), sizeof(*filt->plugs))))
      return false;

   filt->num_plugs = ARRAY_SIZE(soft_plugs_builtin);

   for (i = 0; i < ARRAY_SIZE(soft_plugs_builtin); i++)
   {
      filt->plugs[i].impl = soft_plugs_builtin[i](mask);
      if (!filt->plugs[i].impl)
         return false;
   }

   return true;
}
#elif defined(HAVE_DYLIB)
struct softfilter_search
{
   rarch_softfilter_t *filt;
   softfilter_simd_mask_t mask;
   size_t prefix, capacity;
   char path[PATH_MAX_LENGTH];
};

static bool load_softfilter_plug(void *ctx, const char *name, int type)
{
   struct softfilter_search *search = (struct softfilter_search*)ctx;
   rarch_softfilter_t *filt = search->filt;
   const struct softfilter_implementation *impl;
   softfilter_get_implementation_t cb;
   dylib_t lib;
   size_t room = sizeof(search->path) - search->prefix;
   (void)type;

   if (strlcpy(search->path + search->prefix, name, room) >= room)
      return true;
   if (!(lib = dylib_load(search->path)))
      return true;
   cb = (softfilter_get_implementation_t)
      dylib_proc(lib, "softfilter_get_implementation");
   if (!cb || !(impl = cb(search->mask)) || impl->api_version != SOFTFILTER_API_VERSION)
   {
      dylib_close(lib);
      return true;
   }
   if (filt->num_plugs == search->capacity)
   {
      size_t capacity = search->capacity ? search->capacity * 2 : 4;
      struct rarch_soft_plug *plugs;
      if (capacity <= search->capacity || capacity > UINT_MAX ||
          capacity > SIZE_MAX / sizeof(*plugs) ||
          !(plugs = (struct rarch_soft_plug*)realloc(filt->plugs, capacity * sizeof(*plugs))))
      {
         dylib_close(lib);
         return false;
      }
      filt->plugs = plugs;
      search->capacity = capacity;
   }
   RARCH_LOG("[SoftFilter] Found plug: %s (%s).\n", impl->ident, impl->short_ident);
   filt->plugs[filt->num_plugs].lib  = lib;
   filt->plugs[filt->num_plugs].impl = impl;
   filt->num_plugs++;
   return true;
}

static bool append_softfilter_plugs(rarch_softfilter_t *filt,
      const char *filter_config)
{
   struct softfilter_search search;
   dir_list_iter_t *iter;
   char ext[16];
   int result;

   search.prefix = fill_pathname_basedir(search.path, filter_config, DIR_MAX_LENGTH);
   if (!frontend_driver_get_core_extension(ext, sizeof(ext)))
      return false;
   search.filt = filt;
   search.capacity = 0;
   search.mask = (softfilter_simd_mask_t)cpu_features_get();
   iter = dir_list_iter_new_sink(search.path, ext, false, false, false,
         load_softfilter_plug, &search);
   if (!iter)
      return false;
   if (search.prefix && search.path[search.prefix - 1] != '/' &&
         search.path[search.prefix - 1] != '\\')
      search.path[search.prefix++] = '/';
   result = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   return result > 0;
}
#else
static bool append_softfilter_plugs(rarch_softfilter_t *filt,
      const char *filter_config)
{
   (void)filt;
   (void)filter_config;

   return false;
}
#endif

rarch_softfilter_t *rarch_softfilter_new(const char *filter_config,
      unsigned threads,
      enum retro_pixel_format in_pixel_format,
      unsigned max_dims)
{
   softfilter_simd_mask_t cpu_features = (softfilter_simd_mask_t)cpu_features_get();
   rarch_softfilter_t *filt      = (rarch_softfilter_t*)
      calloc(1, sizeof(*filt));
   if (!filt)
      return NULL;

   if (!(filt->conf = config_file_new_from_path_to_string(filter_config)))
   {
      RARCH_ERR("[SoftFilter] Did not find config: \"%s\".\n", filter_config);
      goto error;
   }

   if (!append_softfilter_plugs(filt, filter_config))
   {
      RARCH_ERR("[SoftFilter] Failed to append softfilter plugins...\n");
      goto error;
   }

   if (!create_softfilter_graph(filt, in_pixel_format,
            max_dims, cpu_features, threads))
   {
      RARCH_ERR("[SoftFilter] Failed to create softfilter graph...\n");
      goto error;
   }

   return filt;

error:
   rarch_softfilter_free(filt);
   return NULL;
}

void rarch_softfilter_free(rarch_softfilter_t *filt)
{
   unsigned i = 0;
   (void)i;

   if (!filt)
      return;

#ifdef HAVE_THREADS
   /* The pool goes down first: workers call into the plugin's work
    * functions with impl_data and read the packet array, so both
    * must outlive the last worker. The old order freed the packets,
    * destroyed impl_data and closed the plugin dylibs before the
    * join - workers are idle whenever free is reached today (process
    * waits for every worker before returning, and create's error
    * path frees before any packet is dispatched), so the order was
    * latent rather than crashing, but it inverted the ownership it
    * relies on. thread_data can be NULL with threads still counted
    * when its allocation was what failed during create; that path
    * walked the NULL array. */
   if (filt->threads > 1 && filt->thread_data)
   {
      for (i = 0; i < filt->threads; i++)
      {
         if (filt->thread_data[i].thread)
         {
            retro_atomic_store_release_int(&filt->thread_data[i].die, 1);
            retro_eventcount_notify(&filt->thread_data[i].wake_ec);
            sthread_join(filt->thread_data[i].thread);
         }
         retro_eventcount_free(&filt->thread_data[i].wake_ec);
      }
      retro_eventcount_free(&filt->join_ec);
      free(filt->thread_data);
   }
#endif

   free(filt->packets);
   if (filt->impl && filt->impl_data)
      filt->impl->destroy(filt->impl_data);

#ifdef HAVE_DYLIB
   for (i = 0; i < filt->num_plugs; i++)
   {
      if (filt->plugs[i].lib)
         dylib_close(filt->plugs[i].lib);
   }
#endif
   /* Allocated by append_softfilter_plugs in the builtin build too;
    * freeing it only under HAVE_DYLIB leaked one plug table per
    * filter lifecycle on static builds. */
   free(filt->plugs);

   if (filt->conf)
      config_file_free(filt->conf);

   free(filt);
}

void rarch_softfilter_get_max_output_size(rarch_softfilter_t *filt,
      unsigned *out_dims)
{
   rarch_softfilter_get_output_size(filt, out_dims, filt->max_dims);
}

/* The plugin ABI hands the axes back through two pointers and leaves
 * them alone when a filter offers no query_output_size, so *out_dims
 * seeds them and takes the answer. */
void rarch_softfilter_get_output_size(rarch_softfilter_t *filt,
      unsigned *out_dims, unsigned in_dims)
{
   unsigned out_width  = VIDEO_SCALE_W(*out_dims);
   unsigned out_height = VIDEO_SCALE_H(*out_dims);

   if (filt && filt->impl && filt->impl->query_output_size)
      filt->impl->query_output_size(filt->impl_data, &out_width,
            &out_height, VIDEO_SCALE_W(in_dims), VIDEO_SCALE_H(in_dims));

   *out_dims = VIDEO_SCALE_PACK(out_width, out_height);
}

enum retro_pixel_format rarch_softfilter_get_output_format(
      rarch_softfilter_t *filt)
{
   return filt->out_pix_fmt;
}

bool rarch_softfilter_reads_output(rarch_softfilter_t *filt)
{
   return filt->reads_output;
}

void rarch_softfilter_process(rarch_softfilter_t *filt,
      void *output, size_t output_stride,
      const void *input, unsigned in_dims, size_t input_stride)
{
   unsigned i;

   if (!filt)
      return;

   if (filt->impl && filt->impl->get_work_packets)
      filt->impl->get_work_packets(filt->impl_data, filt->packets,
            output, output_stride, input,
            VIDEO_SCALE_W(in_dims), VIDEO_SCALE_H(in_dims), input_stride);

#ifdef HAVE_THREADS
   if (filt->threads > 1)
   {
      /* The count is armed before any worker is woken, so a worker
       * that finishes while the rest are still being handed their
       * packets decrements a count that already covers all of them. */
      retro_atomic_store_release_int(&filt->outstanding,
            (int)filt->threads);

      /* Fire off workers */
      for (i = 0; i < filt->threads; i++)
      {
         filt->thread_data[i].packet = &filt->packets[i];
         retro_atomic_store_release_int(&filt->thread_data[i].go, 1);
         retro_eventcount_notify(&filt->thread_data[i].wake_ec);
      }

      /* Wait for workers, in whatever order they finish */
      while (retro_atomic_load_acquire_int(&filt->outstanding) > 0)
      {
         int key = retro_eventcount_prepare_wait(&filt->join_ec);

         if (retro_atomic_load_acquire_int(&filt->outstanding) > 0)
            retro_eventcount_commit_wait(&filt->join_ec, key);
         else
            retro_eventcount_cancel_wait(&filt->join_ec);
      }
      return;
   }
#endif

   for (i = 0; i < filt->threads; i++)
      filt->packets[i].work(filt->impl_data, filt->packets[i].thread_data);
}
