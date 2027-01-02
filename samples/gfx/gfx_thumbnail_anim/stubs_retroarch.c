/* Link-level stubs for gfx_thumbnail_anim_test: the frontend surface
 * gfx_thumbnail.c calls into, all inert except the video driver's
 * texture load, which is the oracle - it CRCs each upload so the test
 * can count DISTINCT frames rather than trusting internal state.
 *
 * No RetroArch headers on purpose: several stubbed functions have
 * heavyweight real signatures, and C linkage does not check types
 * across translation units.  What matters is that every stub is
 * behaviourally inert. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <queues/task_queue.h>
#include <stdbool.h>

#include "../../../gfx/video_defines.h"
#include "../../../paths.h"
#include <formats/image.h>

extern int      gt_uploads;
extern unsigned gt_last_crc;

/* Lane 8: textures own their lent memory. Each load is a new texture,
 * a lend buffer belongs to the texture it was lent from, and unloading
 * a texture frees exactly its own buffers - so a producer writing lent
 * memory of a texture already unloaded writes freed memory, which
 * AddressSanitizer reports. gt_update_fail makes that many in-place
 * updates refuse, forcing a replacement. */
int gt_lend_owned;
/* Lane 9: the slot the driver will not lend (-1: none) */
int gt_lend_refuse = -1;
int gt_update_fail;
int gt_lend_freed;
static uintptr_t gt_tex_next = 2;
static void gt_lend_unload(uintptr_t id);

/* --- the oracle --- */
bool video_driver_texture_load(void *data, unsigned filter, uintptr_t *id)
{
   struct { void *px; unsigned w, h; } *img = data;
   (void)filter;
   if (img && img->px)
   {
      unsigned c = 0, n = img->w * img->h, i;
      const uint32_t *q = (const uint32_t*)img->px;
      for (i = 0; i < n; i += 97)
         c = c * 33 + q[i];
      if (c != gt_last_crc)
      {
         gt_uploads++;
         gt_last_crc = c;
      }
   }
   if (!gt_lend_owned)
      *id = 2;
   else if (!*id)
      *id = ++gt_tex_next; /* a load; an update passes its own id */
   return true;
}
bool video_driver_texture_unload(uintptr_t *id)
{
   if (gt_lend_owned && *id)
      gt_lend_unload(*id);
   *id = 0;
   return true;
}

/* In-place update: the same oracle, on the same handle. gt_can_update
 * decides whether the surface takes this path or loads a replacement
 * per frame, so both are exercised. */
int gt_can_update = 1;
int gt_updates;
static void gt_lend_uploaded(const void *px, unsigned w, unsigned h);
/* Returns enum video_texture_update's values: 0 refused, 1 done, 2
 * dropped. gt_drop_updates makes that many updates drop; gt_drop_retried
 * counts updates that then carried the dropped frame's pixels. */
int gt_drop_updates;
int gt_drop_retried;
static unsigned gt_drop_crc;
static int      gt_drop_armed;
static unsigned gt_crc(const void *px, unsigned w, unsigned h)
{
   unsigned c = 0, n = w * h, i;
   const uint32_t *q = (const uint32_t*)px;
   for (i = 0; q && i < n; i += 97)
      c = c * 33 + q[i];
   return c;
}
int video_driver_texture_update(uintptr_t id, void *data)
{
   uintptr_t same = id;
   struct { void *px; unsigned w, h; } *img = data;
   if (!id)
      return 0;
   if (gt_update_fail > 0)
   {
      gt_update_fail--;
      return 0;
   }
   if (gt_drop_updates > 0)
   {
      gt_drop_updates--;
      if (img)
      {
         gt_drop_crc   = gt_crc(img->px, img->w, img->h);
         gt_drop_armed = 1;
      }
      return 2;
   }
   if (gt_drop_armed && img)
   {
      gt_drop_armed = 0;
      if (gt_crc(img->px, img->w, img->h) == gt_drop_crc)
         gt_drop_retried++;
   }
   gt_updates++;
   video_driver_texture_load(data, 0, &same);
   if (img)
      gt_lend_uploaded(img->px, img->w, img->h);
   return 1;
}
bool video_driver_texture_can_update(void) { return gt_can_update != 0; }

/* --- the asynchronous path ---
 * gt_async_mode makes the wrapper look active. Posted nodes are parked
 * here and completed by gt_async_flush() in post order - the same
 * contract the real wrapper gives the main thread from
 * video_thread_frame(). */
int gt_async_mode;
int gt_async_posted;
int gt_async_pending;

bool video_driver_thread_wrapper_active(void) { return gt_async_mode != 0; }
bool video_thread_texture_can_update(void)
{ return gt_async_mode != 0 && gt_can_update != 0; }

/* Caller-owned nodes (the surface's) are parked the same way and run
 * on flush by kind; they are never freed here. Layout of the node as
 * the wrapper declares it: next, img, user, done, release, handle,
 * filter, kind, dropped. */
typedef struct gt_post_node
{
   struct gt_post_node *next;
   void *img;
   void *user;
   void (*done)(void *user, uintptr_t handle);
   void (*release)(void *img);
   uintptr_t handle;
   int filter;
   uint8_t kind;
   uint8_t dropped;
} gt_post_node_t;
static gt_post_node_t *gt_post_head, *gt_post_tail;

/* The stub video thread lends nothing: no records to ask about */
bool video_thread_lend_ready(int idx) { (void)idx; return true; }

uintptr_t video_thread_run_blocking(uintptr_t (*func)(void*), void *data)
{
   return func(data);
}

bool video_thread_async_post(void *node)
{
   gt_post_node_t *n = (gt_post_node_t*)node;
   if (!gt_async_mode)
      return false;
   n->next         = NULL;
   if (gt_post_tail) gt_post_tail->next = n; else gt_post_head = n;
   gt_post_tail = n;
   gt_async_posted++;
   gt_async_pending++;
   return true;
}

void gt_async_flush(void)
{
   gt_post_node_t  *p = gt_post_head;
   gt_post_head  = gt_post_tail  = NULL;
   while (p)
   {
      gt_post_node_t *next = p->next;
      uintptr_t id = 0;
      if (p->kind == 1)
      {
         int r      = video_driver_texture_update(p->handle, p->img);
         id         = r ? p->handle : 0;
         p->dropped = (r == 2);
      }
      else
         video_driver_texture_load(p->img, 0, &id);
      gt_async_pending--;
      if (p->done)    p->done(p->user, id);
      p = next;
   }
}
unsigned video_driver_get_disp_flags(void) { return 0; }
/* Both answer bool in the frontend: a display of 1920x1080 and no
 * viewport. Declared void, the caller read a stale register for the
 * display's answer and the downscale cap came out 1920 or 0 by chance. */
bool video_driver_get_video_output_size(unsigned *dims,
      char *n, size_t l)
{ *dims = VIDEO_SCALE_PACK(1920, 1080); (void)n; (void)l; return true; }
bool video_driver_get_viewport_info(void *vp) { (void)vp; return false; }

/* --- inert frontend surface --- */
typedef struct { char pad[65536]; } gt_blob_t;
static gt_blob_t gt_blob;
void *gt_settings;
void *config_get_ptr(void)        { return gt_settings ? gt_settings : &gt_blob; }
/* The turn lane points this at a display with a driver */
void *gt_disp;
void *disp_get_ptr(void)          { return gt_disp ? gt_disp : &gt_blob; }
void *menu_state_get_ptr(void)    { return &gt_blob; }
int menu_driver_media_startup_token(void) { return 0; }
void *runloop_state_get_ptr(void) { return &gt_blob; }
void *video_state_get_ptr(void)   { return &gt_blob; }
/* Lane 15 sets these: a content switch and a loaded content */
int  gt_content_switching;
int  gt_content_loaded;
bool runloop_is_content_switching(void) { return gt_content_switching != 0; }
bool runloop_content_loaded(void)       { return gt_content_loaded    != 0; }
void dir_set(enum rarch_dir_type t, const char *p) { (void)t; (void)p; }
/* The configured savestate folder the state preview starts from */
static char gt_dir_savestate[1];
char *dir_get_ptr(enum rarch_dir_type t) { (void)t; return gt_dir_savestate; }
void runloop_path_set_redirect(void *a, const char *b, const char *c)
{ (void)a; (void)b; (void)c; }
void runloop_save_sort_dir(void *a, char *s, size_t len, const char *c,
      const char *l, bool f, bool sub)
{ (void)a; (void)s; (void)len; (void)c; (void)l; (void)f; (void)sub; }
const char *msg_hash_to_str(unsigned id) { (void)id; return ""; }
/* Animation queue stubs live with the fade lifecycle test. */
float gfx_display_rotate_z(void *a, void *b) { (void)a; (void)b; return 0.0f; }
unsigned gfx_display_texture_filter(void) { return 0; }
void gfx_display_flush_batch(void *p_disp) { (void)p_disp; }
enum rarch_content_type path_is_media_type_ext(const char *path, const char *ext)
{
   return path && image_texture_get_type_ext(ext) == IMAGE_TYPE_WEBP
         ? RARCH_CONTENT_IMAGE : RARCH_CONTENT_NONE;
}
void *playlist_get_cached(void) { return NULL; }
const char *gt_playlist_path;
const char *playlist_get_conf_path(void *p) { (void)p; return gt_playlist_path; }
const char *playlist_get_db_name(void *p, size_t i)
{ (void)p; (void)i; return NULL; }
void *gt_playlist_entry;
void playlist_get_index(void *p, size_t i, void **e)
{ *e = i == 0 && p == gt_playlist_entry ? p : NULL; }
size_t playlist_get_size(void *p) { return p && p == gt_playlist_entry ? 1 : 0; }
unsigned playlist_get_thumbnail_mode(void *p, unsigned t)
{ (void)p; (void)t; return gt_playlist_path ? 1 : 0; }
bool task_image_detach_video_stream(void *t, void **s, int *ty,
      void **x, void **b, size_t *l)
{ (void)t; (void)s; (void)ty; (void)x; (void)b; (void)l; return false; }
/* No task, no verdict: the real accessor answers -1 (unknown) for
 * anything that is not a completed PNG image task, and unknown is
 * exactly what sends the open down its historical file probe. */
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
size_t task_image_source_size(retro_task_t *task) { (void)task; return 0; }
int task_image_png_probe(void *t) { (void)t; return -1; }

bool task_push_image_load(const char *a, bool b, unsigned c, unsigned d,
      void *e, void *f)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return false; }
/* Hold the middle pair across the failure of both neighbouring
 * single requests. The task borrows the paths through delivery. */
typedef void (*gt_set_cb_t)(struct texture_image*, int, void*);
gt_set_cb_t gt_set_cb;
const char *gt_set_paths[2];
void *gt_set_users[2];
bool gt_set_capture;

bool task_push_image_load_set(const char *const *paths,
      void *const *item_uds, unsigned n, unsigned load_flags,
      unsigned upscale_threshold, unsigned downscale_cap,
      gt_set_cb_t cb, uint64_t tag)
{
   unsigned i;
   (void)load_flags; (void)upscale_threshold; (void)downscale_cap; (void)tag;
   if (!gt_set_capture || gt_set_cb || n != 2)
      return false;
   gt_set_cb = cb;
   for (i = 0; i < n; i++)
   {
      gt_set_paths[i] = paths[i];
      gt_set_users[i] = item_uds[i];
   }
   return true;
}
bool task_image_set_tag(void *task, uint64_t *tag)
{ (void)task; (void)tag; return false; }

/* Lane 14 captures the still load's callback and user data, to run
 * the upload itself; without the capture there is no task queue. */
retro_task_callback_t gt_still_cb;
void *gt_still_ud;
const char *gt_still_path;
int   gt_still_capture;
unsigned gt_still_flags;
bool task_push_image_load_ex(const char *a, unsigned b, unsigned c,
      unsigned d, retro_task_callback_t e, void *f)
{
   (void)a; (void)b; (void)c; (void)d;
   if (!gt_still_capture)
      return false;
   gt_still_path = a;
   gt_still_flags = b;
   gt_still_cb = e;
   gt_still_ud = f;
   return true;
}

/* gfx_thumbnail_draw() reaches the display driver through this rather
 * than through one of the helpers, so it needs its own stub even
 * though nothing here draws.
 *
 * The two pointer parameters are void* rather than their real types.
 * This file declares its own view of the frontend and including
 * gfx_display.h to name them drags in a video_driver.h that conflicts
 * with those declarations; C linkage does not carry parameter types,
 * so the symbol matches what gfx_thumbnail.c calls either way. */
bool gfx_display_draw_media_shader(void *ctx,
      void *userdata, uintptr_t texture, unsigned source_dims,
      unsigned video_dims, unsigned pos, unsigned dims)
{
   (void)ctx; (void)userdata; (void)texture; (void)source_dims;
   (void)video_dims; (void)pos; (void)dims;
   return false;
}

/* The turn lane reads each draw through this */
void (*gt_draw_hook)(void *dispctx, void *draw, void *data,
      unsigned video_dims);
void gfx_display_draw(void *dispctx, void *draw, void *data,
      unsigned video_dims)
{
   if (gt_draw_hook)
      gt_draw_hook(dispctx, draw, data, video_dims);
}

/* Blending goes through gfx_display now, on the same terms as the
 * draw above: void* for the same reason, and nothing to do here. */
void gfx_display_blend_begin(void *dispctx, void *data)
{ (void)dispctx; (void)data; }
void gfx_display_blend_end(void *dispctx, void *data)
{ (void)dispctx; (void)data; }

/* The surface layer asks the driver what it wants before a decode
 * (gfx_surface_query_requirements): here there is no driver, so the
 * answers are the software defaults - no 10-bit source, no compressed
 * sampling. */
bool video_driver_test_all_flags(int flags)
{ (void)flags; return false; }
bool video_driver_supports_texture_format(int fmt)
{ (void)fmt; return false; }

/* As the frontend fits an image, from this stub's own answers */
bool video_driver_texture_fit(struct texture_image *ti)
{
   if (ti->pix10 && !video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGB10A2))
      image_texture_narrow_10bit(ti);
   return !ti->fp16
      || video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F);
}

/* --- lending ---
 * gt_lend_mode makes the driver lend each slot its own buffer, and
 * after every upload from a lent slot keep that slot "on the GPU" for
 * GT_LEND_BUSY readiness polls: the buffer is filled with a sentinel,
 * and a producer writing before the slot is ready again shows up as a
 * disturbed sentinel when it is. */
#define GT_LEND_SLOTS 2
#define GT_LEND_BUSY  3
#define GT_LEND_BYTES (4096u * 1024u)
#define GT_SENTINEL   0x5EA1ED00u
int gt_lend_mode;
int gt_lends;
int gt_lend_violations;
int gt_lent_uploads;
int gt_lend_stale;  /* uploads from lent memory nobody wrote */
static uint32_t *gt_lend_buf[GT_LEND_SLOTS];
static int       gt_lend_busy[GT_LEND_SLOTS];
static size_t    gt_lend_words[GT_LEND_SLOTS];

#define GT_GRAVE 8
static uintptr_t gt_lend_owner[GT_LEND_SLOTS];
static uint32_t *gt_grave_buf[GT_GRAVE];
static uintptr_t gt_grave_owner[GT_GRAVE];

/* A texture's unload: its buffers - current or parked - are freed. */
static void gt_lend_unload(uintptr_t id)
{
   unsigned k;
   for (k = 0; k < GT_GRAVE; k++)
      if (gt_grave_buf[k] && gt_grave_owner[k] == id)
      {
         free(gt_grave_buf[k]);
         gt_grave_buf[k] = NULL;
         gt_lend_freed++;
      }
   for (k = 0; k < GT_LEND_SLOTS; k++)
      if (gt_lend_buf[k] && gt_lend_owner[k] == id)
      {
         free(gt_lend_buf[k]);
         gt_lend_buf[k]  = NULL;
         gt_lend_busy[k] = 0;
         gt_lend_freed++;
      }
}

void *video_driver_texture_lend(uintptr_t id, unsigned slot, size_t pitch, size_t *out_pitch)
{
   if (out_pitch)
      *out_pitch = pitch;
   if (!gt_lend_mode || slot >= GT_LEND_SLOTS || !pitch)
      return NULL;
   if ((int)slot == gt_lend_refuse)
      return NULL;
   /* Lent by another texture still alive: that one keeps it, parked
    * until it is unloaded, and this texture gets memory of its own */
   if (gt_lend_owned && gt_lend_buf[slot] && gt_lend_owner[slot] != id)
   {
      unsigned k;
      for (k = 0; k < GT_GRAVE; k++)
         if (!gt_grave_buf[k])
         {
            gt_grave_buf[k]   = gt_lend_buf[slot];
            gt_grave_owner[k] = gt_lend_owner[slot];
            break;
         }
      if (k == GT_GRAVE)
         free(gt_lend_buf[slot]);
      gt_lend_buf[slot] = NULL;
   }
   if (!gt_lend_buf[slot])
      gt_lend_buf[slot] = (uint32_t*)calloc(1, GT_LEND_BYTES);
   gt_lend_owner[slot] = id;
   gt_lend_busy[slot]  = 0;
   gt_lend_words[slot] = 0;
   gt_lends++;
   return gt_lend_buf[slot];
}

/* No device to import into: REFUSED */
int video_driver_texture_import(uintptr_t *id, const void *frame,
      int filter)
{
   (void)id; (void)frame; (void)filter;
   return 0;
}

bool video_driver_texture_lend_ready(uintptr_t id, unsigned slot)
{
   size_t i;
   (void)id;
   /* Lane 8: the GPU is never behind, so a job is handed its lent slot
    * the moment it asks - before the next submit, not after */
   if (gt_lend_owned)
      return true;
   if (!gt_lend_mode || slot >= GT_LEND_SLOTS || !gt_lend_busy[slot])
      return true;
   if (--gt_lend_busy[slot])
      return false;
   for (i = 0; i < gt_lend_words[slot]; i++)
      if (gt_lend_buf[slot][i] != GT_SENTINEL)
      {
         gt_lend_violations++;
         break;
      }
   return true;
}

/* Called by the update oracle: an upload from a lent slot puts it on
 * the GPU. */
static void gt_lend_uploaded(const void *px, unsigned w, unsigned h)
{
   unsigned k;
   size_t i;
   for (k = 0; k < GT_LEND_SLOTS; k++)
      if (gt_lend_buf[k] && px == gt_lend_buf[k])
      {
         gt_lent_uploads++;
         /* Lane 8's GPU is never behind: no busy model to keep */
         if (gt_lend_owned)
            continue;
         /* Still on the GPU: written and submitted without the slot
          * ever having been ready. */
         if (gt_lend_busy[k])
            gt_lend_violations++;
         if (gt_lend_words[k] && gt_lend_buf[k][0] == GT_SENTINEL
               && gt_lend_buf[k][gt_lend_words[k] - 1] == GT_SENTINEL)
            gt_lend_stale++;
         gt_lend_words[k] = (size_t)w * h;
         for (i = 0; i < gt_lend_words[k]; i++)
            gt_lend_buf[k][i] = GT_SENTINEL;
         gt_lend_busy[k] = GT_LEND_BUSY;
      }
}

void gt_lend_reset(void)
{
   unsigned k;
   for (k = 0; k < GT_LEND_SLOTS; k++)
   {
      free(gt_lend_buf[k]);
      gt_lend_buf[k]   = NULL;
      gt_lend_busy[k]  = 0;
      gt_lend_words[k] = 0;
      gt_lend_owner[k] = 0;
   }
   for (k = 0; k < GT_GRAVE; k++)
   {
      free(gt_grave_buf[k]);
      gt_grave_buf[k] = NULL;
   }
}

bool video_driver_texture_lend_needs_refresh(void) { return false; }
bool video_thread_lend_get(int idx, void **mem, size_t *pitch)
{
   (void)idx;
   (void)mem;
   (void)pitch;
   return false;
}

bool playlist_thumbnail_match_with_filename(void *playlist)
{ (void)playlist; return false; }

/* Only the poster fixture opens a document. The task queue and the
 * surface own the real lifetimes of the path and rendered pixels. */
#include <formats/rpdf.h>
struct rpdf { unsigned pages; };
rpdf_t *rpdf_open(const char *path)
{
   static rpdf_t doc = { 1 };
   return !strcmp(path, "poster.pdf") ? &doc : NULL;
}
void rpdf_close(rpdf_t *pdf) { (void)pdf; }
uint64_t rpdf_file_size(const rpdf_t *pdf) { (void)pdf; return 1234; }
unsigned rpdf_pages(const rpdf_t *pdf) { return pdf->pages; }
unsigned rpdf_chapter_step(const rpdf_t *pdf, unsigned page, int next)
{
   (void)pdf;
   (void)next;
   return page;
}
uint32_t *rpdf_render(const rpdf_t *pdf, unsigned page, int *w, int *h)
{
   (void)pdf;
   (void)page;
   *w = *h = 8;
   return (uint32_t*)calloc(64, sizeof(uint32_t));
}
uint32_t *rpdf_render_view(const rpdf_t *pdf, unsigned page, unsigned zoom,
      int *w, int *h)
{
   (void)zoom;
   return rpdf_render(pdf, page, w, h);
}
