/* The frontend the pack's upload calls into, reduced to a driver that
 * keeps what it is given. A texture is a checksum of the pixels it
 * was made from, read in full at the upload - so a texture made from
 * freed memory is an ASan report, not a wrong picture nobody sees. */

#include <stdint.h>
#include <stdlib.h>
#include <boolean.h>

#include "../../../gfx/video_driver.h"
#include "../../../gfx/gfx_surface.h"
#include "../../../configuration.h"

#ifdef HAVE_THREADS
#include "../../../gfx/video_thread_wrapper.h"
#endif

#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#include "../../../tasks/tasks_internal.h"

#include "stubs_retroarch.h"

settings_t *config_get_ptr(void)
{
   return NULL;
}

struct stub_texture stub_tex[STUB_MAX_TEXTURES];
unsigned stub_tex_loads;
unsigned stub_tex_live;
bool     stub_tex_load_fails;
bool     stub_samples_bc1;

uint32_t stub_checksum(const struct texture_image *img)
{
   size_t i, n  = (size_t)img->width * img->height;
   uint32_t sum = 2166136261u;
   for (i = 0; i < n; i++)
      sum = (sum ^ img->pixels[i]) * 16777619u;
   return sum;
}

uint32_t stub_checksum_bytes(const void *data, size_t len)
{
   size_t i;
   const uint8_t *p = (const uint8_t*)data;
   uint32_t sum     = 2166136261u;
   for (i = 0; i < len; i++)
      sum = (sum ^ p[i]) * 16777619u;
   return sum;
}

void stub_reset(void)
{
   unsigned i;
   for (i = 0; i < STUB_MAX_TEXTURES; i++)
      stub_tex[i].live = false;
   stub_tex_loads      = 0;
   stub_tex_live       = 0;
   stub_tex_load_fails = false;
   stub_samples_bc1    = false;
}

const struct stub_texture *stub_texture_get(uintptr_t id)
{
   if (!id || id > STUB_MAX_TEXTURES || !stub_tex[id - 1].live)
      return NULL;
   return &stub_tex[id - 1];
}

bool video_driver_texture_load(void *data,
      enum texture_filter_type filter, uintptr_t *id)
{
   unsigned i;
   struct texture_image *img = (struct texture_image*)data;
   bool bcn;
   (void)filter;
   if (stub_tex_load_fails || !img)
      return false;
   /* As the frontend's: the payload as it is where the driver samples
    * it, else decoded into the image first */
   bcn = img->compressed
      && video_driver_supports_texture_format(img->compressed->format);
   if (     !bcn && !img->pixels
         && (!img->compressed || !image_texture_realize_rgba(img)))
      return false;
   for (i = 0; i < STUB_MAX_TEXTURES; i++)
   {
      if (stub_tex[i].live)
         continue;
      stub_tex[i].live     = true;
      stub_tex[i].source   = (uintptr_t)img->pixels;
      stub_tex[i].bcn      = bcn;
      stub_tex[i].checksum = bcn
         ? stub_checksum_bytes(img->compressed->mips[0].data,
               img->compressed->mips[0].size)
         : stub_checksum(img);
      stub_tex[i].width    = img->width;
      stub_tex[i].height   = img->height;
      stub_tex_loads++;
      stub_tex_live++;
      *id = (uintptr_t)(i + 1);
      return true;
   }
   return false;
}

bool video_driver_texture_unload(uintptr_t *id)
{
   if (*id && *id <= STUB_MAX_TEXTURES && stub_tex[*id - 1].live)
   {
      stub_tex[*id - 1].live = false;
      stub_tex_live--;
   }
   *id = 0;
   return true;
}

bool video_driver_texture_can_update(void) { return true; }

unsigned stub_drop_updates;

enum video_texture_update video_driver_texture_update(uintptr_t id,
      void *data)
{
   const struct texture_image *img = (const struct texture_image*)data;
   if (!id || id > STUB_MAX_TEXTURES || !stub_tex[id - 1].live)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (stub_drop_updates)
   {
      stub_drop_updates--;
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   }
   stub_tex[id - 1].checksum = stub_checksum(img);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

uint32_t video_driver_get_disp_flags(void) { return 0; }

bool video_driver_test_all_flags(enum display_flags testflag)
{
   (void)testflag;
   return false;
}

bool video_driver_supports_texture_format(enum texture_gpu_format fmt)
{
   return stub_samples_bc1 && fmt == TEXTURE_GPU_FORMAT_BC1;
}

/* As the frontend fits an image, from this stub's own answers */
bool video_driver_texture_fit(struct texture_image *ti)
{
   if (ti->pix10 && !video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGB10A2))
      image_texture_narrow_10bit(ti);
   return !ti->fp16
      || video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F);
}

enum texture_filter_type gfx_display_texture_filter(void)
{
   return TEXTURE_FILTER_LINEAR;
}

#ifdef HAVE_THREADS
/* The threaded wrapper, without the thread. A post queues the node
 * exactly as video_thread_async_post() does; the "video thread" is
 * stub_video_thread_run(), which the test calls at the point in the
 * sequence where it wants that thread to have got round to its queue;
 * and video_thread_async_poll() delivers what has completed, on the
 * caller, as the real one does. The race between the post and the
 * poll is therefore the test's to decide rather than the scheduler's,
 * and both outcomes are lanes. */
bool stub_thread_active;
bool stub_thread_wins_race;

static video_thread_async_load_t *stub_in_head,  *stub_in_tail;
static video_thread_async_load_t *stub_out_head, *stub_out_tail;
/* The node's list link, which the wrapper keeps first in the node. */
#define STUB_NEXT(n) (*(video_thread_async_load_t**)&(n)->link.next)

bool video_driver_thread_wrapper_active(void) { return stub_thread_active; }

/* What the wrapper says of the pages its load_textures queued: taken
 * (1) unless a lane holds the page queued (-1) or refuses it (0). */
int stub_overlay_answer = 1;
int video_thread_overlay_answer(void)
{
   return stub_thread_active ? stub_overlay_answer : 1;
}

unsigned stub_video_thread_run(void)
{
   unsigned ran                 = 0;
   video_thread_async_load_t *n = stub_in_head;
   stub_in_head = stub_in_tail  = NULL;
   while (n)
   {
      video_thread_async_load_t *next = STUB_NEXT(n);
      /* This is where the video thread reads the poster's pixels. */
      if (n->kind == VIDEO_THREAD_ASYNC_LOAD)
      {
         uintptr_t id = 0;
         const struct texture_image *ti = (const struct texture_image*)n->img;
         /* As the wrapper's: a payload the driver does not sample
          * makes no texture, and is not decoded on this thread */
         if (     !ti->compressed || ti->pixels
               || video_driver_supports_texture_format(
                     ti->compressed->format))
            video_driver_texture_load(n->img, n->filter, &id);
         n->handle    = id;
      }
      else
      {
         enum video_texture_update r = video_driver_texture_update(
               n->handle, n->img);
         n->dropped   = (r == VIDEO_TEXTURE_UPDATE_DROPPED);
         if (r == VIDEO_TEXTURE_UPDATE_REFUSED)
            n->handle = 0;
      }
      STUB_NEXT(n) = NULL;
      if (stub_out_tail)
         STUB_NEXT(stub_out_tail) = n;
      else
         stub_out_head       = n;
      stub_out_tail          = n;
      n = next;
      ran++;
   }
   return ran;
}

bool task_is_on_main_thread(void) { return true; }

uintptr_t video_thread_run_blocking(uintptr_t (*func)(void*), void *data)
{
   return func(data);
}

bool video_thread_async_post(video_thread_async_load_t *n)
{
   if (!stub_thread_active || !n)
      return false;
   STUB_NEXT(n)    = NULL;
   if (stub_in_tail)
      STUB_NEXT(stub_in_tail) = n;
   else
      stub_in_head       = n;
   stub_in_tail          = n;
   if (stub_thread_wins_race)
      stub_video_thread_run();
   return true;
}

void video_thread_async_poll(void)
{
   video_thread_async_load_t *n = stub_out_head;
   stub_out_head = stub_out_tail = NULL;
   while (n)
   {
      video_thread_async_load_t *next = STUB_NEXT(n);
      if (n->done)
         n->done(n->user, n->handle);
      n = next;
   }
}
#endif

/* The pack's images come decoded or from a buffer; nothing here
 * opens a file. */
data_transfer_t *data_transfer_open_prefix(const char *path,
      size_t commit_cap)
{
   (void)path; (void)commit_cap;
   return NULL;
}
size_t data_transfer_iterate(data_transfer_t *dt, size_t max_bytes)
{
   (void)dt; (void)max_bytes;
   return 0;
}
const uint8_t *data_transfer_ptr(data_transfer_t *dt, size_t *len)
{
   (void)dt;
   if (len)
      *len = 0;
   return NULL;
}
bool data_transfer_complete(data_transfer_t *dt) { (void)dt; return true; }
void data_transfer_free(data_transfer_t *dt) { (void)dt; }
void data_transfer_pool_flush(void) { }

bool task_push_image_load(const char *fullpath, bool supports_rgba,
      unsigned upscale_threshold, unsigned downscale_cap,
      retro_task_callback_t cb, void *userdata)
{
   (void)fullpath; (void)supports_rgba; (void)upscale_threshold;
   (void)downscale_cap; (void)cb; (void)userdata;
   return false;
}

/* No driver lends upload memory here: every slot stays the surface's. */
void *video_driver_texture_lend(uintptr_t id, unsigned slot, size_t pitch, size_t *out_pitch)
{
   if (out_pitch)
      *out_pitch = pitch;
   (void)id; (void)slot; (void)pitch;
   return NULL;
}

/* No device to import into */
enum video_texture_update video_driver_texture_import(uintptr_t *id,
      const video_frame_import_t *frame, enum texture_filter_type filter)
{
   (void)id; (void)frame; (void)filter;
   return VIDEO_TEXTURE_UPDATE_REFUSED;
}

bool video_driver_texture_lend_ready(uintptr_t id, unsigned slot)
{
   (void)id; (void)slot;
   return true;
}

bool video_driver_texture_lend_needs_refresh(void) { return false; }
bool video_thread_lend_get(int idx, void **mem, size_t *pitch)
{
   (void)idx;
   (void)mem;
   (void)pitch;
   return false;
}

bool video_thread_lend_ready(int idx) { (void)idx; return true; }
